// The real transport (rincast/link.h) against the fake server: a Unix domain
// socket, connecting, losing and finding the server again.

#include "check.h"
#include "fake_server.h"
#include "hle/xr/rincast/clock.h"
#include "hle/xr/rincast/framing.h"
#include "hle/xr/rincast/link.h"
#include "hle/xr/rincast/tracking.h"
#include "log_capture.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>

using namespace axrb::hle::rincast;
using namespace std::chrono_literals;

namespace {

std::string temporary(const char* name) {
    return (std::filesystem::temp_directory_path() / ("axrb-rincast-" + std::to_string(now_ns() % 1'000'000'000) + name)).string();
}

// The backend without OpenXR: a link, a client and its tracking.
struct Backend {
    Tracking tracking;
    Link link;
    Client client;

    explicit Backend(const std::string& path)
        : link(path, log()), client(
                                 [this] {
                                     Outside o;
                                     o.send = [this](uint16_t type, const void* payload, uint32_t size) { link.send(type, payload, size); };
                                     o.configured = [this](const RcaxConfig& c) { tracking.use_file(c.flags & RCAX_CONFIG_TRACKING_SHM ? c.tracking_path : ""); };
                                     o.tracked = [this](const RcaxTrackingState& s) { tracking.add(s, now_ns()); };
                                     o.log = log();
                                     return o;
                                 }(),
                                 [] {
                                     RcaxHello h{};
                                     h.protocol_version = 1;
                                     std::strcpy(h.client_name, "AXRB");
                                     std::strcpy(h.application_name, "link test");
                                     return h;
                                 }()) {
        link.start(client);
    }
    ~Backend() { link.stop(); }  // before the client goes
    static Log log() {
        return [](Level level, const std::string& text) { std::printf("  %d %s\n", static_cast<int>(level), text.c_str()); };
    }
    bool wait(Registration state, uint32_t id) {
        for (int i = 0; i < 2000 && client.registration(id) != state; ++i) std::this_thread::sleep_for(1ms);
        return client.registration(id) == state;
    }
    // One frame with one image, without a GPU.
    uint64_t frame(uint32_t id, uint32_t image) {
        client.take({id, image});
        RcaxFrameSubmit f{};
        f.submit_time_ns = now_ns();
        for (int eye = 0; eye < 2; ++eye) f.eye[eye] = {id, image, eye * 100, 0, 100, 100, {{0, 0, 0, 1}, {0, 0, 0}}, {-1, 1, 1, -1}};
        return client.submit(f);
    }
};
Surfaces surfaces() { return {RCAX_FORMAT_BGRA8_UNORM, 200, 100, {{1, nullptr}, {2, nullptr}, {3, nullptr}}}; }

void a_session(const std::string& path, bool shm) {
    FakeOptions o;
    o.path = path;
    o.config = FakeOptions::default_config();
    if (shm) o.shm = temporary(".shm");
    // The client is there first and finds the server when it comes.
    Backend b(path);
    CHECK(!b.client.wait_for_headset(300ms));
    FakeServer server(o);
    if (!server.start()) {
        CHECK(!"the fake server listens");
        return;
    }
    CHECK(b.client.wait_for_headset(5s));
    const uint32_t id = b.client.add_swapchain(surfaces());
    CHECK(b.wait(Registration::Registered, id));
    b.client.running(true);

    // Frames as fast as the images come back.
    bool all = true;
    for (uint32_t i = 0; i < 120; ++i) {
        all &= b.client.wait_free({id, i % 3}, 2s);
        all &= b.frame(id, i % 3) != 0;
    }
    CHECK(all);
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.frames.size() == 120; }));
    b.client.haptic({RCAX_RIGHT, 0.5f, 0, 0, 1000});
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.haptics.size() == 1 && s.sessions.size() == 1 && s.sessions[0] == 1; }));

    // Tracking, by the way CONFIG names.
    const int64_t end = now_ns() + 2'000'000'000;
    RcaxTrackingState first{}, last{};
    while (!b.tracking.newest(&first, nullptr, now_ns()) && now_ns() < end) std::this_thread::sleep_for(1ms);
    std::this_thread::sleep_for(100ms);
    CHECK(b.tracking.newest(&last, nullptr, now_ns()) && last.sample_id > first.sample_id + 5);
    CHECK(now_ns() - last.sample_time_ns < 100'000'000 && now_ns() >= last.sample_time_ns);  // one clock
    const Motion head = b.tracking.at(Device::Head, now_ns(), now_ns());
    CHECK((head.flags & RCAX_POSE_POSITION_TRACKED) && std::fabs(head.pose.position.y - 1.6f) < 0.01f);

    // CONFIG again.
    RcaxConfig c = o.config;
    c.flags &= ~static_cast<uint32_t>(RCAX_CONFIG_HEADSET_CONNECTED);
    server.configure(c);
    for (int i = 0; i < 2000 && b.client.headset(); ++i) std::this_thread::sleep_for(1ms);
    CHECK(!b.client.headset() && b.client.phase() == Phase::Running);
    server.configure(o.config);
    CHECK(b.client.wait_for_headset(5s));

    // The connection breaks with frames on their way.
    server.hold_frames(true);
    for (uint32_t i = 0; i < 3; ++i) CHECK(b.client.wait_free({id, i}, 2s) && b.frame(id, i) != 0);
    CHECK(!b.client.wait_free({id, 0}, 20ms));
    server.close_connection();
    CHECK(b.client.wait_free({id, 0}, 5s) && b.client.wait_free({id, 2}, 5s));
    server.hold_frames(false);
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.hellos.size() == 2 && s.registered.size() == 2 && s.sessions.size() == 2; }));
    CHECK(b.wait(Registration::Registered, id));
    CHECK(b.frame(id, 1) == 1);  // counted anew
    CHECK(b.client.wait_free({id, 1}, 5s));
    b.link.stop();
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.byes == 1 && s.lost == 1; }));
    const FakeServer::Seen s = server.look();
    CHECK(s.problems.empty() && s.errors.empty() && std::string(s.hellos[0].application_name) == "link test");
}

// Bytes of a server that is broken.
void bad_servers(const std::string& path) {
    FakeOptions o;
    o.path = path;
    o.config = FakeOptions::default_config();
    FakeServer server(o);
    CHECK(server.start());
    Backend b(path);
    CHECK(b.client.wait_for_headset(5s));
    // A message of a later version in pieces, which is skipped.
    std::vector<uint8_t> bytes(sizeof(RcaxHeader) + 3000, 7);
    const RcaxHeader later = rcax_header(0x0777, 3000, 0);
    std::memcpy(bytes.data(), &later, sizeof later);
    b.link.stop();
    Backend c(path);
    CHECK(c.client.wait_for_headset(5s));
    server.send_bytes(bytes.data(), bytes.size());
    std::this_thread::sleep_for(50ms);
    CHECK(c.client.phase() == Phase::Running);
    // Garbage: told, closed, and tried again.
    server.send_bytes("this is not the protocol", 24);
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.errors.size() == 1 && s.errors[0].code == RCAX_ERROR_BAD_MESSAGE; }));
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.hellos.size() == 3; }, 10s));
}

// Two processes' worth of threads write at once: messages stay whole.
void many_writers(const std::string& path) {
    FakeOptions o;
    o.path = path;
    o.config = FakeOptions::default_config();
    FakeServer server(o);
    CHECK(server.start());
    Backend b(path);
    CHECK(b.client.wait_for_headset(5s));
    std::vector<std::thread> threads;
    int64_t longest[4]{};
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 2000; ++i) {
                const int64_t before = now_ns();
                b.client.haptic({static_cast<uint32_t>(t & 1), static_cast<float>(t), 0, 0, i});
                longest[t] = std::max(longest[t], now_ns() - before);
            }
        });
    for (auto& t : threads) t.join();
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.haptics.size() == 8000; }, 20s));
    const FakeServer::Seen s = server.look();
    CHECK(s.problems.empty());
    int64_t next[4]{};
    bool ordered = true;
    for (const RcaxHapticEvent& e : s.haptics) ordered &= e.duration_ns == next[static_cast<int>(e.amplitude)]++;
    CHECK(ordered);
    for (const int64_t ns : longest) CHECK(ns < 250'000'000);  // nobody waited for the server
}

}  // namespace

int main() {
    const std::string path = temporary(".sock");
    a_session(path, false);
    a_session(path, true);
    bad_servers(path);
    many_writers(path);
    return checks_done("rincast-bridge-socket");
}
