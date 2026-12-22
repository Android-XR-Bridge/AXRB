// axrb-host: the AXRB host bridge for Linux. See docs/linux_waydroid.md.
//
//   axrb-host --serve-openxr [port] [frames] [title] [--bind ADDRESS]
//             [--no-xr] [--exit-on-stdin-eof]
//
// Serves poses/input on TCP <port> (38490) and receives frames on TCP 38491,
// both on ADDRESS (default 0.0.0.0). "frames" limits the frame loop (0: run
// until the runtime ends the session or SIGINT/SIGTERM).
#include "image_receiver.h"
#include "net.h"
#include "pose_server.h"
#include "xr_host.h"

#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace axrb::linux_host;

constexpr uint16_t kImagePort = 38491;

void handle_signal(int)
{
    stop_requested().store(true);
}

void install_signal_handlers()
{
    struct sigaction action{};
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGHUP, &action, nullptr);
    signal(SIGPIPE, SIG_IGN);
}

template <typename T>
bool parse_number(std::string_view text, T* value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), *value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

void print_usage()
{
    std::fprintf(stderr,
        "Usage:\n"
        "  axrb-host --serve-openxr [port] [frames] [title] [--bind ADDRESS] [--no-xr] [--exit-on-stdin-eof]\n"
        "  axrb-host --smoke\n"
        "\n"
        "  port      pose/input TCP port (default 38490); frames are received on 38491\n"
        "  frames    stop after this many frame-loop iterations (0 = unlimited)\n"
        "  title     game name shown by the OpenXR runtime\n"
        "  --bind    IPv4 address to listen on (default 0.0.0.0; Waydroid: its gateway)\n"
        "  --no-xr   protocol test mode: synthetic poses, frames are received and counted only\n"
        "  --exit-on-stdin-eof  also stop when standard input is closed\n");
}

// Stops the bridge when the launcher closes our standard input (opt-in).
void watch_stdin()
{
    std::thread([] {
        char buffer[256];
        for (;;) {
            pollfd descriptor{STDIN_FILENO, POLLIN, 0};
            const int ready = poll(&descriptor, 1, 250);
            if (stop_requested().load()) return;
            if (ready <= 0) continue;
            const ssize_t n = read(STDIN_FILENO, buffer, sizeof(buffer));
            if (n <= 0) {
                std::fprintf(stderr, "AXRB host: standard input closed; stopping\n");
                stop_requested().store(true);
                return;
            }
        }
    }).detach();
}

// --no-xr: a fixed standing pose at 90 Hz and a consumer that takes the
// newest composition at the same rate, so the TCP paths can be exercised
// without an OpenXR runtime.
int run_without_xr(PoseHub& poses, FrameStore& frames, uint64_t maxFrames)
{
    uint32_t width = 1024, height = 1024;
    if (const char* extent = std::getenv("AXRB_NO_XR_EXTENT")) {
        unsigned w = 0, h = 0;
        if (std::sscanf(extent, "%ux%u", &w, &h) == 2 && axrb::protocol::valid_render_extent(w, h)) {
            width = w;
            height = h;
        }
    }
    std::fprintf(stderr, "AXRB host: running without OpenXR (render extent %ux%u)\n", width, height);
    axrb::protocol::PoseFrame frame{};
    frame.render_width = width;
    frame.render_height = height;
    frame.display_period_ns = 11'111'111;
    frame.view_fov[0] = {-0.9f, 0.8f, 0.85f, -0.9f};
    frame.view_fov[1] = {-0.8f, 0.9f, 0.85f, -0.9f};
    frame.view_fov_valid = 1;
    frame.hmd.y = 1.6f;
    frame.hmd_flags = 0xF;
    frame.local_origin_flags = 0xF;
    axrb::host::detail::FrameDeliveryCounter consumed;
    auto next = std::chrono::steady_clock::now();
    uint64_t sequence = 0;
    while (!stop_requested().load()) {
        frame.sequence = sequence;
        frame.monotonic_time_ns = monotonic_time_ns();
        const float t = static_cast<float>(sequence) / 90.0f;
        frame.hmd.x = std::sin(t) * 0.02f;
        frame.display_lead_ns = 11'111'111;
        poses.publish(frame);
        if (auto composition = frames.snapshot(); composition && !composition->empty) {
            if (consumed.record(composition->sequence) && (consumed.unique == 1 || consumed.unique % 90 == 0)) {
                const auto& first = composition->layers.front();
                std::fprintf(stderr, "AXRB NoXR: consumed unique=%llu total=%llu sequence=%llu layers=%zu first=%ux%u version=%u\n",
                    static_cast<unsigned long long>(consumed.unique), static_cast<unsigned long long>(consumed.total),
                    static_cast<unsigned long long>(composition->sequence), composition->layers.size(),
                    first.header.width, first.header.height, first.header.version);
            }
        }
        ++sequence;
        if (maxFrames && sequence >= maxFrames) break;
        next += std::chrono::nanoseconds(11'111'111);
        std::this_thread::sleep_until(next);
    }
    std::fprintf(stderr, "AXRB NoXR: loop ended after %llu iterations (unique compositions=%llu)\n",
        static_cast<unsigned long long>(sequence), static_cast<unsigned long long>(consumed.unique));
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string_view> positional;
    std::string bindAddress = "0.0.0.0";
    bool noXr = false, exitOnStdinEof = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--bind") {
            if (i + 1 >= argc) { print_usage(); return 2; }
            bindAddress = argv[++i];
        } else if (arg.rfind("--bind=", 0) == 0) {
            bindAddress = std::string(arg.substr(7));
        } else if (arg == "--no-xr") {
            noXr = true;
        } else if (arg == "--exit-on-stdin-eof") {
            exitOnStdinEof = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else {
            positional.push_back(arg);
        }
    }
    if (positional.empty() || positional[0] == "--smoke") {
        std::fprintf(stderr, "AXRB host bridge smoke OK\n");
        return 0;
    }
    if (positional[0] != "--serve-openxr") {
        print_usage();
        return 2;
    }
    uint16_t port = 38490;
    uint64_t frames = 0;
    if (positional.size() >= 2 && !parse_number(positional[1], &port)) {
        std::fprintf(stderr, "Invalid port: %.*s\n", int(positional[1].size()), positional[1].data());
        return 2;
    }
    if (positional.size() >= 3 && !parse_number(positional[2], &frames)) {
        std::fprintf(stderr, "Invalid frame count: %.*s\n", int(positional[2].size()), positional[2].data());
        return 2;
    }
    if (port == kImagePort) {
        std::fprintf(stderr, "The pose port cannot be %u (the frame port)\n", kImagePort);
        return 2;
    }
    const std::string gameName = positional.size() >= 4 ? std::string(positional[3]) : "Android game";

    install_signal_handlers();
    if (exitOnStdinEof) watch_stdin();
    // Line-buffer stdout: launch scripts wait for the listening line.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    FrameStore frameStore;
    PoseHub poses;
    std::unique_ptr<XrHost> host;
    if (!noXr) {
        host = std::make_unique<XrHost>(frameStore, poses);
        if (!host->initialize(gameName)) {
            std::fprintf(stderr, "AXRB host: OpenXR initialization failed\n");
            return 1;
        }
    }

    // Bind both ports before announcing: once the pose line appears, the
    // frame port accepts connections too.
    ImageReceiver images(frameStore);
    PoseServer poseServer(poses);
    std::string error;
    if (!images.listen(bindAddress, kImagePort, &error)) {
        std::fprintf(stderr, "AXRB Image TCP: %s\n", error.c_str());
        return 1;
    }
    std::fprintf(stderr, "AXRB Image TCP: listening on %s:%u\n", bindAddress.c_str(), kImagePort);
    if (!poseServer.listen(bindAddress, port, &error)) {
        std::fprintf(stderr, "AXRB TCP: %s\n", error.c_str());
        return 1;
    }
    images.start(host && host->runtime_color_bias());
    poseServer.start();
    // The Windows host prints this on stderr; scripts may read either stream.
    std::fprintf(stderr, "AXRB TCP: listening on %s:%u\n", bindAddress.c_str(), port);
    std::fprintf(stdout, "AXRB TCP: listening on %s:%u\n", bindAddress.c_str(), port);
    std::fflush(stdout);

    const int status = host ? host->run(frames) : run_without_xr(poses, frameStore, frames);

    stop_requested().store(true);
    poseServer.stop();
    images.stop();
    std::fprintf(stderr, "AXRB host: stopped (frames received=%llu, GPU frames refused=%llu)\n",
        static_cast<unsigned long long>(images.received_frames()),
        static_cast<unsigned long long>(images.rejected_gpu_frames()));
    host.reset();
    return status;
}
