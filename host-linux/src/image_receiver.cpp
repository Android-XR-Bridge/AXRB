#include "image_receiver.h"

#include "gpu_frame_packet.h"
#include "perf_stats.h"
#include "windows_gpu_frame.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>

namespace axrb::linux_host {

using namespace axrb::protocol;

void apply_layer_colors(const ImageFrameHeader& header, const ImageProjection& projection, std::vector<uint8_t>& pixels)
{
    const size_t eyeBytes = static_cast<size_t>(header.width) * header.height * 4;
    for (uint32_t eye = 0; eye < header.layers && eye < 2; ++eye) {
        const auto& color = projection.colors[eye];
        if (color.identity()) continue;
        for (size_t at = eye * eyeBytes; at < (eye + 1) * eyeBytes && at + 3 < pixels.size(); at += 4) {
            float value[4];
            for (int c = 0; c < 4; ++c) value[c] = pixels[at + c] / 255.f;
            apply_layer_color(value, color, image_layer_flags(projection, eye));
            for (int c = 0; c < 4; ++c)
                pixels[at + c] = static_cast<uint8_t>(std::max(0.f, std::min(1.f, value[c])) * 255.f + 0.5f);
        }
    }
}

namespace {

bool same_color(const LayerColor& a, const LayerColor& b)
{
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}

// XR_KHR_composition_layer_color_scale_bias carries one color per layer.
// A projection whose eyes differ, or legacy frames, use the CPU instead.
bool runtime_can_color(const ImageProjection& projection)
{
    if (projection.is_equirect() || projection.quad_count()) return true;
    return projection.view_count == 2 && same_color(projection.colors[0], projection.colors[1]);
}

// Header checks identical to protocol::TcpImageServer (image_transport.cpp).
struct HeaderInfo {
    bool valid = false, empty = false, gpu = false, projected = false, quads = false, batch = false, mixed = false;
    uint64_t expectedPayload = 0;
};

HeaderInfo inspect(const ImageFrameHeader& header)
{
    HeaderInfo info;
    info.empty = header.version == kEmptyImageFrameVersion;
    info.batch = header.version == kGpuBatchFrameVersion;
    info.mixed = mixed_gpu_version(header.version);
    info.quads = header.version == kQuadImageFrameVersion || header.version == kQuadGpuFrameVersion ||
        header.version == kMixedQuadGpuFrameVersion;
    info.gpu = info.empty || info.batch || header.version == kWindowsGpuFrameVersion ||
        header.version == kQuadGpuFrameVersion || equirect_gpu_version(header.version) || info.mixed;
    info.projected = !info.empty && (header.version == kProjectionImageFrameVersion || info.gpu || info.quads ||
        equirect_version(header.version));
    const uint32_t expectedHeaderSize = sizeof(ImageFrameHeader) + (info.projected ? sizeof(ImageProjection) : 0);
    const bool reservedOk = info.batch ? (header.reserved >= 2 && header.reserved <= kMaxWireCompositionLayers)
        : info.mixed ? valid_mixed_part(header.version, header.reserved)
        : (header.reserved == 0 || valid_pixel_part(header.version, header.reserved));
    if (!reservedOk || header.magic != kImageFrameMagic ||
        (header.version != kImageFrameVersion && !info.empty && !info.projected) ||
        header.type != (info.gpu ? kWindowsGpuFrameType : kImageFrameTypeRgba8) ||
        (header.header_size != expectedHeaderSize &&
            (!info.projected || header.header_size != sizeof(ImageFrameHeader) + kLegacyProjectionBytes)) ||
        header.format != kImageFrameFormatRgba8 || header.bytes_per_pixel != 4 ||
        (info.empty ? (header.width || header.height || header.layers || header.sequence == UINT64_MAX)
                    : (!valid_render_extent(header.width, header.height) || !header.layers || header.layers > 4)) ||
        (info.projected && header.layers != 2)) {
        return info;
    }
    info.expectedPayload = info.empty ? 0
        : info.batch ? uint64_t{header.reserved} * sizeof(GpuBatchPart)
        : info.gpu ? sizeof(WindowsGpuFrame)
        : static_cast<uint64_t>(header.width) * header.height * header.layers * header.bytes_per_pixel;
    if ((header.payload_size != info.expectedPayload &&
            (!info.batch || header.payload_size != uint64_t{header.reserved} * kLegacyGpuBatchPartBytes)) ||
        header.payload_size > 128ull * 1024ull * 1024ull) {
        return info;
    }
    info.valid = true;
    return info;
}

bool valid_metadata(const ImageFrameHeader& header, const HeaderInfo& info, const ImageProjection& projection)
{
    const bool shapeOk = info.batch
        ? (valid_projection(projection) || valid_quads(projection) || valid_equirect(projection))
        : equirect_version(header.version) ? valid_equirect(projection)
        : info.quads ? valid_quads(projection) : valid_projection(projection);
    return shapeOk && !((info.mixed || (!info.batch && header.reserved)) && info.quads && projection.quad_count() != 1);
}

} // namespace

bool ImageReceiver::listen(const std::string& address, uint16_t port, std::string* error)
{
    return listener_.open(address, port, error);
}

void ImageReceiver::start(bool runtimeColor)
{
    runtimeColor_ = runtimeColor;
    acceptThread_ = std::thread([this] { accept_loop(); });
}

void ImageReceiver::stop()
{
    if (acceptThread_.joinable()) acceptThread_.join();
    listener_.close();
    {
        std::lock_guard lock(clientMutex_);
        if (clientFd_ >= 0) shutdown(clientFd_, SHUT_RDWR);
    }
    if (clientThread_.joinable()) clientThread_.join();
}

void ImageReceiver::accept_loop()
{
    while (!stop_requested().load()) {
        const int fd = listener_.accept_client();
        if (fd < 0) continue;
        // The newest connection wins: a restarted game must not wait for the
        // previous (possibly half-open) stream to time out.
        {
            std::lock_guard lock(clientMutex_);
            if (clientFd_ >= 0) {
                std::fprintf(stderr, "AXRB Image TCP: new client replaces the previous stream\n");
                shutdown(clientFd_, SHUT_RDWR);
            }
        }
        if (clientThread_.joinable()) clientThread_.join();
        int receiveBufferSize = 4 * 1024 * 1024;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &receiveBufferSize, sizeof(receiveBufferSize));
        {
            std::lock_guard lock(clientMutex_);
            clientFd_ = fd;
        }
        std::fprintf(stderr, "AXRB Image TCP: client connected\n");
        store_.new_stream();
        clientThread_ = std::thread([this, fd] {
            serve(fd);
            std::lock_guard lock(clientMutex_);
            if (clientFd_ == fd) clientFd_ = -1;
            close_fd(fd);
        });
    }
}

void ImageReceiver::serve(int fd)
{
    // Ordered pixel layer parts, assembled exactly as the Windows host does:
    // part i of n arrives with consecutive sequences and the stack is
    // published once the last part has arrived.
    std::shared_ptr<Composition> pending;
    uint32_t pendingCount = 0, pendingIndex = 0;
    uint64_t pendingSequence = 0;
    auto drop_pending = [&] { pending.reset(); pendingCount = pendingIndex = 0; };
    bool reportedGpu = false, reportedStack = false;

    while (!stop_requested().load()) {
        ImageFrameHeader header{};
        if (!recv_exact(fd, &header, sizeof(header))) {
            if (!stop_requested().load()) std::fprintf(stderr, "AXRB Image TCP: client disconnected\n");
            return;
        }
        const HeaderInfo info = inspect(header);
        if (!info.valid) {
            std::fprintf(stderr, "AXRB Image TCP: invalid image header (version=%u type=%u %ux%u layers=%u payload=%llu)\n",
                header.version, header.type, header.width, header.height, header.layers,
                static_cast<unsigned long long>(header.payload_size));
            return;
        }
        ImageProjection projection{};
        if (info.projected) {
            if (!recv_exact(fd, &projection, header.header_size - sizeof(ImageFrameHeader))) {
                std::fprintf(stderr, "AXRB Image TCP: client disconnected during metadata\n");
                return;
            }
            if (!valid_metadata(header, info, projection)) {
                std::fprintf(stderr, "AXRB Image TCP: invalid projection metadata\n");
                return;
            }
        }

        if (info.gpu) {
            // Windows shared textures cannot exist on Linux. Keep the stream in
            // sync, accept explicit empty frames, refuse everything else.
            if (!discard_exact(fd, header.payload_size)) {
                std::fprintf(stderr, "AXRB Image TCP: client disconnected during payload\n");
                return;
            }
            uint64_t acknowledgment = UINT64_MAX;
            if (info.empty) {
                drop_pending();
                auto composition = std::make_shared<Composition>();
                composition->sequence = header.sequence;
                composition->empty = true;
                composition->receivedAt = std::chrono::steady_clock::now();
                store_.store(std::move(composition));
                acknowledgment = header.sequence;
            } else {
                drop_pending();
                rejectedGpuFrames_.fetch_add(1);
                if (!reportedGpu) {
                    std::fprintf(stderr, "AXRB Image TCP: refusing GPU-shared frame version %u; the Linux host accepts "
                        "pixel frames only (leave debug.axrb.gpu_share unset in the guest)\n", header.version);
                    reportedGpu = true;
                }
            }
            if (!send_exact(fd, &acknowledgment, sizeof(acknowledgment))) return;
            receivedFrames_.fetch_add(1);
            continue;
        }

        auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(header.payload_size));
        if (!pixels->empty() && !recv_exact(fd, pixels->data(), pixels->size())) {
            std::fprintf(stderr, "AXRB Image TCP: client disconnected during payload\n");
            return;
        }
        const uint64_t received = receivedFrames_.fetch_add(1) + 1;
        if (received == 1 || received % 90 == 0) {
            std::fprintf(stderr, "AXRB Image TCP: frame seq=%llu version=%u %ux%u layers=%u bytes=%llu%s\n",
                static_cast<unsigned long long>(header.sequence), header.version, header.width, header.height,
                header.layers, static_cast<unsigned long long>(header.payload_size),
                header.reserved ? " (layer part)" : "");
        }

        ReceivedLayer layer;
        layer.header = header;
        layer.projection = projection;
        layer.id = nextLayerId_.fetch_add(1);
        const bool colored = !projection.colors[0].identity() || !projection.colors[1].identity();
        layer.runtimeColor = colored && runtimeColor_ && runtime_can_color(projection);
        if (colored && !layer.runtimeColor) {
            static axrb::protocol::PerfStats stats("host-cpu-layer-color");
            axrb::protocol::PerfScope scope(stats);
            apply_layer_colors(header, projection, *pixels);
        }
        layer.pixels = std::move(pixels);

        if (header.reserved) {
            const uint32_t count = header.reserved >> 16, index = header.reserved & 0xffff;
            if (index == 0) {
                pending = std::make_shared<Composition>();
                pending->layers.reserve(count);
                pendingCount = count;
                pendingIndex = 0;
                pendingSequence = header.sequence;
            }
            if (!pending || count != pendingCount || index != pendingIndex || header.sequence != pendingSequence) {
                drop_pending();
                continue;
            }
            pending->layers.push_back(std::move(layer));
            ++pendingIndex;
            ++pendingSequence;
            if (pendingIndex == count) {
                pending->sequence = header.sequence;
                pending->receivedAt = std::chrono::steady_clock::now();
                store_.store(std::move(pending));
                drop_pending();
                if (!reportedStack) {
                    std::fprintf(stderr, "AXRB OpenXR: %u-layer frames arrive as pixels; composing them as layers\n", count);
                    reportedStack = true;
                }
            }
            continue;
        }

        drop_pending();
        auto composition = std::make_shared<Composition>();
        composition->sequence = header.sequence;
        composition->receivedAt = std::chrono::steady_clock::now();
        composition->layers.push_back(std::move(layer));
        static axrb::protocol::FrameIntervals arrival("host-image-arrival");
        arrival.record();
        store_.store(std::move(composition));
    }
}

} // namespace axrb::linux_host
