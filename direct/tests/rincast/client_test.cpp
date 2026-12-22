// The RinCast backend's parts that need neither a socket nor a GPU: the
// client's state machine, frame pacing, tracking, the plan of a frame and the
// action system.

#include "check.h"
#include "hle/xr/rincast/actions.h"
#include "hle/xr/rincast/client.h"
#include "hle/xr/rincast/frame_plan.h"
#include "hle/xr/rincast/pacing.h"
#include "hle/xr/rincast/tracking.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

using namespace axrb::hle::rincast;
using namespace std::chrono_literals;
namespace xrlayers = axrb::hle::xrlayers;

namespace {

bool near(float a, float b, float by = 1e-3f) { return std::fabs(a - b) <= by; }
bool near(const XrVector3f& a, const XrVector3f& b, float by = 1e-3f) { return near(a.x, b.x, by) && near(a.y, b.y, by) && near(a.z, b.z, by); }
bool near(const XrQuaternionf& a, const XrQuaternionf& b, float by = 1e-3f) { return std::fabs(std::fabs(dot(a, b)) - 1) <= by; }
XrQuaternionf yaw(float angle) { return {0, std::sin(angle / 2), 0, std::cos(angle / 2)}; }

// --- the state machine -------------------------------------------------------------------

struct Sent {
    uint16_t type;
    std::vector<uint8_t> payload;
    template <class T>
    T as() const {
        T out{};
        std::memcpy(&out, payload.data(), std::min(sizeof out, payload.size()));
        return out;
    }
};

// A client whose server is this test.
struct Bench {
    std::vector<Sent> sent;
    std::vector<uint32_t> ports;  // swapchain ids whose ports were sent
    bool ports_work = true;
    int configured = 0, tracked = 0;
    std::vector<std::string> warnings;
    Client client;

    explicit Bench(bool with_ports = false)
        : client(
              [&] {
                  Outside o;
                  o.send = [this](uint16_t type, const void* payload, uint32_t size) {
                      const auto* p = static_cast<const uint8_t*>(payload);
                      sent.push_back({type, std::vector<uint8_t>(p, p + size)});
                  };
                  if (with_ports)
                      o.send_ports = [this](const Surfaces& s, const std::string& service, const RcaxSurfaceTag& tag) {
                          CHECK(service == "org.rincast.test" && tag.magic == RCAX_MAGIC && tag.session_token == 77 && s.images.size() == 3);
                          ports.push_back(tag.swapchain_id);
                          return ports_work;
                      };
                  o.configured = [this](const RcaxConfig&) { ++configured; };
                  o.tracked = [this](const RcaxTrackingState&) { ++tracked; };
                  o.log = [this](Level level, const std::string& text) {
                      if (level <= Level::Warn) warnings.push_back(text);
                  };
                  return o;
              }(),
              [] {
                  RcaxHello h{};
                  h.protocol_version = 1;
                  std::strcpy(h.client_name, "AXRB");
                  return h;
              }()) {}

    static RcaxConfig config() {
        RcaxConfig c{};
        c.protocol_version = 1;
        c.flags = RCAX_CONFIG_HEADSET_CONNECTED;
        c.eye_width = 1000;
        c.eye_height = 1100;
        c.formats = 1u << RCAX_FORMAT_BGRA8_UNORM | 1u << RCAX_FORMAT_RGBA16_FLOAT;
        c.preferred_format = RCAX_FORMAT_BGRA8_UNORM;
        c.image_count = 3;
        c.refresh_rate = 72;
        c.session_token = 77;
        return c;
    }
    template <class T>
    bool give(uint16_t type, const T& message) {
        return client.handle(type, reinterpret_cast<const uint8_t*>(&message), sizeof message);
    }
    void connect(const RcaxConfig& c = config()) {
        client.connected();
        CHECK(give(RCAX_MSG_CONFIG, c));
    }
    bool status(uint32_t id, uint32_t result) { return give(RCAX_MSG_SWAPCHAIN_STATUS, RcaxSwapchainStatus{id, result}); }
    bool release(uint64_t frame, uint32_t result = RCAX_FRAME_ENCODED) { return give(RCAX_MSG_FRAME_RELEASE, RcaxFrameRelease{frame, 1, result, 0}); }
    std::vector<Sent> take() { return std::exchange(sent, std::vector<Sent>()); }
};

Surfaces three() { return {RCAX_FORMAT_BGRA8_UNORM, 2000, 1100, {{11, nullptr}, {12, nullptr}, {13, nullptr}}}; }
RcaxFrameSubmit frame_of(uint32_t left, uint32_t left_image, uint32_t right, uint32_t right_image) {
    RcaxFrameSubmit f{};
    f.eye[0].swapchain_id = left;
    f.eye[0].image_index = left_image;
    f.eye[1].swapchain_id = right;
    f.eye[1].image_index = right_image;
    return f;
}

void a_connection() {
    Bench b;
    CHECK(b.client.phase() == Phase::Disconnected && !b.client.headset());
    RcaxConfig c;
    CHECK(!b.client.config(&c));
    // A swapchain that is there before the server is.
    const uint32_t early = b.client.add_swapchain(three());
    CHECK(early != 0 && b.sent.empty() && b.client.registration(early) == Registration::Waiting);
    b.client.running(true);
    CHECK(b.sent.empty());

    b.client.connected();
    CHECK(b.client.phase() == Phase::Greeting);
    auto sent = b.take();
    CHECK(sent.size() == 1 && sent[0].type == RCAX_MSG_HELLO && std::string(sent[0].as<RcaxHello>().client_name) == "AXRB");
    CHECK(b.give(RCAX_MSG_CONFIG, Bench::config()));
    CHECK(b.client.phase() == Phase::Running && b.client.headset() && b.configured == 1 && b.client.connections() == 1);
    CHECK(b.client.config(&c) && c.eye_width == 1000 && c.refresh_rate == 72);
    sent = b.take();
    CHECK(sent.size() == 2 && sent[0].type == RCAX_MSG_SWAPCHAIN_REGISTER && sent[1].type == RCAX_MSG_SESSION_STATE);
    if (sent.size() == 2) {
        const auto r = sent[0].as<RcaxSwapchainRegister>();
        CHECK(r.swapchain_id == early && r.transfer == RCAX_TRANSFER_SURFACE_ID && r.format == RCAX_FORMAT_BGRA8_UNORM && r.width == 2000 && r.height == 1100);
        CHECK(r.image_count == 3 && r.surface_id[0] == 11 && r.surface_id[2] == 13 && r.surface_id[3] == 0);
        CHECK(sent[1].as<RcaxSessionState>().running == 1);
    }
    CHECK(b.client.registration(early) == Registration::Waiting);
    CHECK(b.status(early, RCAX_SWAPCHAIN_REGISTERED) && b.client.registration(early) == Registration::Registered);

    // One that comes later.
    const uint32_t late = b.client.add_swapchain(three());
    CHECK(late != early && b.take().size() == 1);
    // CONFIG again: registered swapchains stay valid, nothing is sent twice.
    RcaxConfig other = Bench::config();
    other.flags = 0;
    other.refresh_rate = 90;
    CHECK(b.give(RCAX_MSG_CONFIG, other));
    CHECK(b.sent.empty() && b.client.phase() == Phase::Running && !b.client.headset() && b.client.connections() == 1);
    CHECK(b.client.config(&c) && c.refresh_rate == 90 && b.client.registration(early) == Registration::Registered);
    CHECK(!b.client.wait_for_headset(1ms));
    CHECK(b.give(RCAX_MSG_CONFIG, Bench::config()) && b.client.wait_for_headset(1ms));

    b.client.remove_swapchain(late);
    sent = b.take();
    CHECK(sent.size() == 1 && sent[0].type == RCAX_MSG_SWAPCHAIN_UNREGISTER && sent[0].as<RcaxSwapchainUnregister>().swapchain_id == late);
    CHECK(b.status(late, RCAX_SWAPCHAIN_UNREGISTERED));

    b.client.haptic({RCAX_LEFT, 1, 0, 0, 5});
    b.client.running(false);
    b.client.running(false);
    b.client.bye();
    sent = b.take();
    CHECK(sent.size() == 3 && sent[0].type == RCAX_MSG_HAPTIC_EVENT && sent[1].type == RCAX_MSG_SESSION_STATE && sent[2].type == RCAX_MSG_BYE);
    CHECK(b.warnings.empty());
}

void frames_and_images() {
    Bench b;
    b.connect();
    const uint32_t a = b.client.add_swapchain(three()), c = b.client.add_swapchain(three());
    b.take();
    // Not before the server has the surfaces.
    b.client.take({a, 0});
    CHECK(b.client.submit(frame_of(a, 0, a, 0)) == 0 && b.sent.empty() && !b.client.taken({a, 0}));
    b.status(a, RCAX_SWAPCHAIN_REGISTERED);
    b.status(c, RCAX_SWAPCHAIN_REGISTERED);

    // Both eyes in one image.
    b.client.take({a, 0});
    CHECK(b.client.taken({a, 0}) && !b.client.taken({a, 1}) && !b.client.taken({c, 0}));
    CHECK(b.client.submit(frame_of(a, 0, a, 0)) == 1);
    // One image per eye.
    b.client.take({a, 1});
    b.client.take({c, 1});
    CHECK(b.client.submit(frame_of(a, 1, c, 1)) == 2);
    auto sent = b.take();
    CHECK(sent.size() == 2 && sent[0].type == RCAX_MSG_FRAME_SUBMIT && sent[0].as<RcaxFrameSubmit>().frame_id == 1 && sent[1].as<RcaxFrameSubmit>().frame_id == 2);
    CHECK(b.client.frames_out() == 2);

    // The images stay with the server until it says so, in any order.
    CHECK(b.release(2, RCAX_FRAME_DROPPED));
    CHECK(b.client.taken({a, 0}) && !b.client.taken({a, 1}) && !b.client.taken({c, 1}));
    CHECK(!b.client.wait_free({a, 0}, 5ms));
    std::thread later([&] {
        std::this_thread::sleep_for(20ms);
        b.release(1);
    });
    CHECK(b.client.wait_free({a, 0}, 5s));
    later.join();
    CHECK(b.client.frames_out() == 0);
    // A release too many is not one.
    CHECK(b.release(1) && b.warnings.size() == 1);
    b.client.take({a, 0});
    CHECK(b.release(1) && b.client.taken({a, 0}));
    b.client.give_back({a, 0});
    CHECK(!b.client.taken({a, 0}));

    // The same image in two frames is free after both.
    b.client.take({a, 0});
    CHECK(b.client.submit(frame_of(a, 0, a, 0)) == 3);
    b.client.take({a, 0});
    CHECK(b.client.submit(frame_of(a, 0, a, 0)) == 4);
    b.release(3);
    CHECK(b.client.taken({a, 0}));
    b.release(4, RCAX_FRAME_INVALID);
    CHECK(!b.client.taken({a, 0}));
    const Client::Counts n = b.client.counts();
    CHECK(n.submitted == 4 && n.encoded == 2 && n.dropped == 1 && n.invalid == 1);
}

void a_lost_connection() {
    Bench b;
    b.connect();
    b.client.running(true);
    const uint32_t a = b.client.add_swapchain(three());
    b.status(a, RCAX_SWAPCHAIN_REGISTERED);
    b.client.take({a, 0});
    CHECK(b.client.submit(frame_of(a, 0, a, 0)) == 1);
    b.client.take({a, 1});  // a frame that the GPU still draws
    std::atomic<bool> woken{false};
    std::thread waiter([&] { woken = b.client.wait_free({a, 0}, 5s); });
    std::this_thread::sleep_for(5ms);
    b.client.disconnected();
    waiter.join();
    CHECK(woken);
    // "When the connection closes every image is the client's again."
    CHECK(!b.client.taken({a, 0}) && b.client.taken({a, 1}) && b.client.frames_out() == 0);
    CHECK(b.client.phase() == Phase::Disconnected && !b.client.headset() && b.client.registration(a) == Registration::Waiting);
    CHECK(b.client.submit(frame_of(a, 1, a, 1)) == 0 && !b.client.taken({a, 1}));
    b.take();
    b.client.haptic({});
    b.client.bye();
    CHECK(b.sent.empty());
    RcaxConfig c;
    CHECK(b.client.config(&c) && c.eye_width == 1000);  // frames go on with the last one

    // The next server gets everything again, and frames counted from 1.
    b.connect();
    const auto sent = b.take();
    CHECK(sent.size() == 3 && sent[0].type == RCAX_MSG_HELLO && sent[1].type == RCAX_MSG_SWAPCHAIN_REGISTER && sent[2].type == RCAX_MSG_SESSION_STATE);
    CHECK(sent.size() == 3 && sent[1].as<RcaxSwapchainRegister>().swapchain_id == a);
    b.status(a, RCAX_SWAPCHAIN_REGISTERED);
    b.client.take({a, 0});
    CHECK(b.client.submit(frame_of(a, 0, a, 0)) == 1 && b.client.connections() == 2);
}

void surfaces_by_port() {
    RcaxConfig c = Bench::config();
    std::strcpy(c.mach_service, "org.rincast.test");
    {
        Bench b(true);
        const uint32_t a = b.client.add_swapchain(three());
        b.connect(c);
        auto sent = b.take();
        CHECK(b.ports.size() == 1 && b.ports[0] == a);
        CHECK(sent.size() == 2 && sent[1].as<RcaxSwapchainRegister>().transfer == RCAX_TRANSFER_MACH_PORT && sent[1].as<RcaxSwapchainRegister>().surface_id[1] == 12);
        // The other way, once.
        b.status(a, RCAX_SWAPCHAIN_BAD_SURFACE);
        sent = b.take();
        CHECK(sent.size() == 1 && sent[0].as<RcaxSwapchainRegister>().transfer == RCAX_TRANSFER_SURFACE_ID && b.client.registration(a) == Registration::Waiting);
        b.status(a, RCAX_SWAPCHAIN_BAD_SURFACE);
        CHECK(b.sent.empty() && b.client.registration(a) == Registration::Refused && b.ports.size() == 1);
        // Another connection, another chance.
        b.client.disconnected();
        b.connect(c);
        CHECK(b.ports.size() == 2 && b.client.registration(a) == Registration::Waiting);
    }
    {
        Bench b(true);
        b.ports_work = false;
        b.connect(c);
        b.take();
        b.client.add_swapchain(three());
        CHECK(b.ports.size() == 1 && b.sent.size() == 1 && b.sent[0].as<RcaxSwapchainRegister>().transfer == RCAX_TRANSFER_SURFACE_ID);
    }
    {
        Bench b(true);  // a server without a service
        b.connect();
        b.take();
        const uint32_t a = b.client.add_swapchain(three());
        CHECK(b.ports.empty() && b.sent.size() == 1 && b.sent[0].as<RcaxSwapchainRegister>().transfer == RCAX_TRANSFER_SURFACE_ID);
        b.status(a, RCAX_SWAPCHAIN_BAD_FORMAT);
        CHECK(b.sent.size() == 1 && b.client.registration(a) == Registration::Refused);
    }
}

void protocol_errors() {
    const auto ends = [](Bench& b, uint32_t code) {
        const auto sent = b.take();
        CHECK(!sent.empty() && sent.back().type == RCAX_MSG_ERROR && sent.back().as<RcaxError>().code == code);
    };
    {
        Bench b;
        b.client.connected();
        CHECK(!b.release(1));
        ends(b, RCAX_ERROR_STATE);
    }
    {
        Bench b;
        b.client.connected();
        RcaxConfig c = Bench::config();
        c.protocol_version = 2;
        CHECK(!b.give(RCAX_MSG_CONFIG, c));
        ends(b, RCAX_ERROR_VERSION);
        CHECK(b.client.phase() == Phase::Greeting);
    }
    {
        Bench b;
        b.connect();
        CHECK(!b.give(RCAX_MSG_HAPTIC_EVENT, RcaxHapticEvent{}));
        ends(b, RCAX_ERROR_BAD_MESSAGE);
    }
    {
        Bench b;
        b.client.connected();
        RcaxError e{RCAX_ERROR_BUSY, 0, {}};
        std::memset(e.message, 'x', sizeof e.message);  // without an end
        CHECK(!b.give(RCAX_MSG_ERROR, e));
        CHECK(b.client.refused_with() == RCAX_ERROR_BUSY && b.warnings.size() == 1);
        b.client.disconnected();
        b.connect();
        CHECK(b.client.refused_with() == 0);
        CHECK(!b.client.handle(RCAX_MSG_BYE, nullptr, 0));
    }
}

void a_sparse_config() {
    RcaxConfig c{};
    c.protocol_version = 1;
    c = sensible(c);
    CHECK(c.eye_width && c.eye_height && c.refresh_rate == 90 && c.image_count == 3 && c.preferred_format == RCAX_FORMAT_BGRA8_UNORM);
    CHECK(c.fov[0].left < 0 && c.fov[0].right > 0 && c.fov[0].up > 0 && c.fov[0].down < 0 && near(c.fov[0].left, -c.fov[1].right));
    CHECK(c.eye_in_head[0].orientation[3] == 1 && near(c.eye_in_head[1].position[0] - c.eye_in_head[0].position[0], c.ipd));
    c.eye_width = 5000;
    c.max_eye_width = 3000;
    c.image_count = 99;
    c.preferred_format = RCAX_FORMAT_RGBA8_UNORM;  // which it does not list
    c.refresh_rate = NAN;
    c = sensible(c);
    CHECK(c.eye_width == 3000 && c.image_count == RCAX_MAX_SWAPCHAIN_IMAGES && c.preferred_format == RCAX_FORMAT_BGRA8_UNORM && c.refresh_rate == 90);
}

// Several threads at once: what the lock is for.
void many_threads() {
    Bench b;
    std::mutex lock;
    std::vector<uint64_t> out;
    std::atomic<bool> stop{false};
    b.connect();
    const uint32_t a = b.client.add_swapchain(three());
    b.status(a, RCAX_SWAPCHAIN_REGISTERED);
    std::thread server([&] {
        while (!stop) {
            uint64_t id = 0;
            {
                std::lock_guard<std::mutex> held(lock);
                if (!out.empty()) id = out.front(), out.erase(out.begin());
            }
            if (id) b.release(id);
            else std::this_thread::yield();
        }
    });
    bool alone = true;
    for (uint32_t i = 0; i < 3000; ++i) {
        const Client::ImageName image{a, i % 3};
        alone &= b.client.wait_free(image, 5s);
        b.client.take(image);
        const uint64_t id = b.client.submit(frame_of(a, i % 3, a, i % 3));
        alone &= id == i + 1;
        std::lock_guard<std::mutex> held(lock);
        out.push_back(id);
    }
    CHECK(alone);
    while (b.client.frames_out()) std::this_thread::yield();
    stop = true;
    server.join();
    CHECK(b.client.counts().encoded == 3000);
}

// --- pacing ------------------------------------------------------------------------------

void pacing() {
    constexpr int64_t kPeriod = 10'000'000;
    {
        // Without a server's rhythm: every period, whatever the application needs of it.
        Pacer p;
        int64_t now = 1'000'000'000, last_due = 0, last_display = 0;
        for (int i = 0; i < 50; ++i) {
            const Pacer::Frame f = p.next(now, kPeriod, 0, 0);
            if (last_due) CHECK(f.due == last_due + kPeriod && f.display == last_display + kPeriod);
            CHECK(f.display > f.due && f.period == kPeriod);
            last_due = f.due;
            last_display = f.display;
            now = std::max(now, f.due) + (i % 3 + 1) * 3'000'000;
        }
        // Late by a lot: from now on, not after the lost frames.
        now += 100'000'000;
        const Pacer::Frame f = p.next(now, kPeriod, 0, 0);
        CHECK(f.due >= now && f.due <= now + kPeriod);
        CHECK(p.next(f.due, kPeriod, 0, 0).due == f.due + kPeriod);
    }
    {
        // On the server's grid, one slot per frame, though its answer jumps.
        Pacer p;
        constexpr int64_t kPhase = 3'300'000;
        int64_t now = 1'000'000'000, last = 0;
        bool grid = true, steady = true, ahead = true;
        for (int i = 0; i < 200; ++i) {
            const int64_t server = (now + 25'000'000 - kPhase + kPeriod - 1) / kPeriod * kPeriod + kPhase;  // in 25 ms at the earliest
            const Pacer::Frame f = p.next(now, kPeriod, server, now);
            grid &= (f.display - kPhase) % kPeriod == 0;
            if (i > 20) steady &= f.display == last + kPeriod;
            ahead &= f.display > f.due + 20'000'000 && f.display < f.due + 60'000'000;
            last = f.display;
            now = f.due + (i % 7) * 1'000'000;
        }
        CHECK(grid && steady && ahead);
    }
    {
        // Frames begin where the headset moves the grid to, one per slot.
        Pacer p;
        int64_t now = 1'000'000'000, phase = 0, last = 0;
        bool follows = true, one_each = true;
        for (int i = 0; i < 400; ++i) {
            if (i % 45 == 44) phase += (i % 2 ? 1 : -1) * (i / 45) * kPeriod / 20;
            const int64_t server = (now + 30'000'000) / kPeriod * kPeriod + phase;
            const Pacer::Frame f = p.next(now, kPeriod, server, now);
            follows &= (f.due - phase) % kPeriod == 0;
            if (last) one_each &= f.due > last + kPeriod / 2 && f.due <= last + kPeriod * 3 / 2;
            last = f.due;
            now = f.due + 2'000'000;
        }
        CHECK(follows && one_each);
    }
    {
        // The period changes with the headset.
        Pacer p;
        Pacer::Frame f = p.next(1'000'000'000, kPeriod, 0, 0);
        f = p.next(f.due, 2 * kPeriod, 0, 0);
        const int64_t due = f.due;
        f = p.next(f.due, 2 * kPeriod, 0, 0);
        CHECK(f.due == due + 2 * kPeriod && f.period == 2 * kPeriod);
    }
}

// --- tracking ----------------------------------------------------------------------------

constexpr uint32_t kAll = RCAX_POSE_ORIENTATION_VALID | RCAX_POSE_POSITION_VALID | RCAX_POSE_ORIENTATION_TRACKED | RCAX_POSE_POSITION_TRACKED |
                          RCAX_POSE_LINEAR_VELOCITY_VALID | RCAX_POSE_ANGULAR_VELOCITY_VALID;

// A head that goes right at 1 m/s and turns left at 1 rad/s.
RcaxTrackingState sample_at(uint64_t id, int64_t time) {
    RcaxTrackingState s{};
    const float t = static_cast<float>(static_cast<double>(time) * 1e-9);
    s.sample_id = id;
    s.sample_time_ns = time;
    s.hmd = {to_rcax({yaw(t), {t, 1.6f, 0}}), {1, 0, 0}, {0, 1, 0}, kAll};
    return s;
}

void tracking() {
    Tracking t;
    RcaxTrackingState newest;
    CHECK(!t.newest(&newest, nullptr, 0) && t.at(Device::Head, 1, 0).flags == 0);
    constexpr int64_t ms = 1'000'000;
    for (int i = 1; i <= 100; ++i) t.add(sample_at(static_cast<uint64_t>(i), i * 4 * ms), i * 4 * ms);
    const int64_t now = 400 * ms;
    CHECK(t.newest(&newest, nullptr, now) && newest.sample_id == 100);
    // Ahead of the last sample, between two, and before the ones that are kept.
    Motion m = t.at(Device::Head, 450 * ms, now);
    CHECK(near(m.pose.position, {0.45f, 1.6f, 0}) && near(m.pose.orientation, yaw(0.45f)) && m.flags == kAll);
    m = t.at(Device::Head, 302 * ms, now);
    CHECK(near(m.pose.position, {0.302f, 1.6f, 0}) && near(m.pose.orientation, yaw(0.302f)));
    m = t.at(Device::Head, 300 * ms, now);
    CHECK(near(m.pose.position, {0.3f, 1.6f, 0}));
    m = t.at(Device::Head, 100 * ms, now);
    CHECK(near(m.pose.position, {0.1f, 1.6f, 0}, 0.05f));
    // Not further than it can be known.
    m = t.at(Device::Head, 5000 * ms, now);
    CHECK(near(m.pose.position.x, 0.4f + 0.12f));
    CHECK(t.at(Device::LeftGrip, 400 * ms, now).flags == 0);
    // Old news: still there, no longer tracked.
    m = t.at(Device::Head, 1400 * ms, 1400 * ms);
    CHECK((m.flags & RCAX_POSE_POSITION_VALID) && !(m.flags & (RCAX_POSE_POSITION_TRACKED | RCAX_POSE_ORIENTATION_TRACKED)));
    // Recentered: nothing between the spaces.
    RcaxTrackingState s = sample_at(101, 404 * ms);
    s.recenter_epoch = 1;
    s.hmd.pose = to_rcax({{0, 0, 0, 1}, {0, 1.6f, 0}});
    s.controller[1].flags = RCAX_CONTROLLER_ACTIVE;
    s.controller[1].aim = {to_rcax({{0, 0, 0, 1}, {0.2f, 1, -0.3f}}), {0, 0, 0}, {0, 0, 0}, kAll};
    t.add(s, 404 * ms);
    CHECK(near(t.at(Device::Head, 402 * ms, 404 * ms).pose.position.x, 0, 0.01f));
    CHECK(near(t.at(Device::RightAim, 404 * ms, 404 * ms).pose.position, {0.2f, 1, -0.3f}) && t.at(Device::LeftAim, 404 * ms, 404 * ms).flags == 0);
}

// Things that hang on others.
void motions() {
    Motion head;
    head.pose = {yaw(xrlayers::kPi / 2), {1, 2, 3}};  // looks to -x
    head.angular = {0, 1, 0};
    head.flags = kAll;
    const Motion eye = attached(head, {{0, 0, 0, 1}, {0, 0, -1}});
    CHECK(near(eye.pose.position, {0, 2, 3}));
    CHECK(near(eye.linear, {0, 0, 1}));  // around the head, to its left
    const Motion back = relative(head, eye);
    CHECK(near(back.pose.position, {0, 0, -1}) && near(back.linear, {0, 0, 0}) && near(back.angular, {0, 0, 0}) && near(back.pose.orientation, {0, 0, 0, 1}));
    const XrPosef p{yaw(0.7f), {1, 2, 3}};
    const XrPosef one = compose(p, inverse(p));
    CHECK(near(one.position, {0, 0, 0}) && near(one.orientation, {0, 0, 0, 1}));
    CHECK(near(turned({0, 2, 0}, 0.5f), yaw(1.0f)));
}

// --- the plan of a frame ---------------------------------------------------------------------

constexpr uint32_t kW = 1000, kH = 1100;
const XrFovf kFov[2] = {{-0.94f, 0.75f, 0.84f, -0.94f}, {-0.75f, 0.94f, 0.84f, -0.94f}};

XrSwapchain chain_handle(int i) { return reinterpret_cast<XrSwapchain>(static_cast<uintptr_t>(i)); }
XrSpace space_handle(int i) { return reinterpret_cast<XrSpace>(static_cast<uintptr_t>(i)); }

// The spaces of the tests: the stage, one 1 m up, the head's.
enum { kStage = 1, kRaised, kView, kNowhere };

struct Scene {
    std::vector<ChainView> chains = std::vector<ChainView>(8);
    FrameInput in;
    std::vector<const XrCompositionLayerBaseHeader*> layers;
    XrPosef head{yaw(0.3f), {0.5f, 1.6f, 0.2f}};

    Scene() {
        in.config = Bench::config();
        in.eye_in_head[0].position.x = -0.032f;
        in.eye_in_head[1].position.x = 0.032f;
        for (int eye = 0; eye < 2; ++eye) {
            in.predicted[eye].pose = compose(head, in.eye_in_head[eye]);
            in.predicted[eye].fov = kFov[eye];
        }
        in.chain = [this](XrSwapchain c) -> const ChainView* {
            const auto i = reinterpret_cast<uintptr_t>(c);
            return i && i < chains.size() && chains[i].width ? &chains[i] : nullptr;
        };
        in.space = [this](XrSpace s, const XrPosef* given, XrPosef* out) {
            switch (reinterpret_cast<uintptr_t>(s)) {
            case kStage: *out = kIdentity; return true;
            case kRaised: *out = {{0, 0, 0, 1}, {0, 1, 0}}; return true;
            case kView: *out = given ? *given : head; return true;
            default: return false;
            }
        };
    }
    ChainView& chain(int i, uint32_t width, uint32_t height, uint32_t layer_count = 1, uint32_t bits = RCAX_FORMAT_BGRA8_UNORM, ChainView::Shared shared = ChainView::Shared::Yes) {
        return chains[static_cast<size_t>(i)] = {width, height, layer_count, 1, true, true, bits, shared};
    }
    Plan plan() {
        in.layers = layers.data();
        in.count = static_cast<uint32_t>(layers.size());
        return plan_frame(in);
    }
};

struct Projection {
    XrCompositionLayerProjectionView views[2]{};
    XrCompositionLayerProjection layer{};
    const XrCompositionLayerBaseHeader* base() { return reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer); }

    // Seen from the scene's head; each eye's rectangle is `width` wide, the
    // right one beside the left, or in the next array layer, or in the next chain.
    enum Where { Beside, Layers, Chains };
    Projection(const Scene& scene, int chain, Where where, uint32_t width = kW, uint32_t height = kH, int space = kStage) {
        layer.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
        layer.space = space_handle(space);
        layer.viewCount = 2;
        layer.views = views;
        for (int eye = 0; eye < 2; ++eye) {
            views[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            views[eye].pose = compose(scene.head, scene.in.eye_in_head[eye]);
            views[eye].fov = kFov[eye];
            views[eye].subImage.swapchain = chain_handle(chain + (where == Chains ? eye : 0));
            views[eye].subImage.imageRect = {{where == Beside ? eye * static_cast<int32_t>(width) : 0, 0}, {static_cast<int32_t>(width), static_cast<int32_t>(height)}};
            views[eye].subImage.imageArrayIndex = where == Layers ? static_cast<uint32_t>(eye) : 0;
        }
    }
};
XrCompositionLayerQuad quad_of(int chain, int space, XrVector3f at) {
    XrCompositionLayerQuad q{};
    q.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
    q.space = space_handle(space);
    q.subImage.swapchain = chain_handle(chain);
    q.subImage.imageRect = {{0, 0}, {64, 64}};
    q.pose = {{0, 0, 0, 1}, at};
    q.size = {1, 1};
    return q;
}
const XrCompositionLayerBaseHeader* base(const XrCompositionLayerQuad& q) { return reinterpret_cast<const XrCompositionLayerBaseHeader*>(&q); }

void plans() {
    using Shared = ChainView::Shared;
    {
        // The application's own images.
        for (const auto where : {Projection::Beside, Projection::Chains}) {
            Scene s;
            s.chain(1, 2 * kW, kH);
            s.chain(2, kW, kH);
            Projection p(s, 1, where);
            s.layers = {p.base()};
            const Plan plan = s.plan();
            CHECK(plan.kind == Plan::Kind::Direct && plan.notes.empty());
            CHECK(plan.eyes[0].chain == &s.chains[1] && plan.eyes[1].chain == &s.chains[where == Projection::Chains ? 2 : 1]);
            CHECK(plan.eyes[1].rect.offset.x == (where == Projection::Beside ? int(kW) : 0) && plan.eyes[1].rect.extent.width == int(kW));
            CHECK(near(plan.head.position, s.head.position) && near(plan.head.orientation, s.head.orientation));
            CHECK(near(plan.eyes[0].pose.position, compose(s.head, s.in.eye_in_head[0]).position) && plan.eyes[0].fov.angleLeft == kFov[0].angleLeft);
        }
    }
    {
        // Poses come out in the stage, whatever space the layer is in.
        Scene s;
        s.chain(1, 2 * kW, kH);
        Projection p(s, 1, Projection::Beside, kW, kH, kRaised);
        s.layers = {p.base()};
        CHECK(near(s.plan().head.position, add(s.head.position, {0, 1, 0})));
    }
    {
        // An array texture is copied; so are images the server cannot have now.
        Scene s;
        s.chain(1, kW, kH, 2, RCAX_FORMAT_BGRA8_UNORM, Shared::No);
        Projection p(s, 1, Projection::Layers);
        s.layers = {p.base()};
        Plan plan = s.plan();
        CHECK(plan.kind == Plan::Kind::Compose && plan.copy && plan.width == kW && plan.height == kH && plan.eyes[1].layer == 1 && plan.draws.empty());
        // A format the server does not take is drawn, in the same place.
        s.chains[1].bits = RCAX_FORMAT_RGBA8_UNORM;
        plan = s.plan();
        CHECK(plan.kind == Plan::Kind::Compose && !plan.copy && plan.draws.size() == 2 && plan.draws[1].eye == 1);
        const xrlayers::ShaderLayer& d = plan.draws[1].shader;
        CHECK(near(d.rotation, {0, 0, 0, 1}) && near(d.shape[0], d.tangents[0]) && near(d.shape[3], d.tangents[3]) && d.info[1] == 1 && d.rect[2] == 1);
        s.in.config.formats |= 1u << RCAX_FORMAT_RGBA8_UNORM;
        CHECK(s.plan().copy);
    }
    {
        // Until the server has answered, nothing: it is a matter of milliseconds.
        Scene s;
        s.chain(1, 2 * kW, kH, 1, RCAX_FORMAT_BGRA8_UNORM, Shared::Waiting);
        Projection p(s, 1, Projection::Beside);
        s.layers = {p.base()};
        CHECK(s.plan().kind == Plan::Kind::Nothing);
    }
    {
        // Blending: premultiplied colours are the colours, straight ones are not.
        Scene s;
        s.chain(1, 2 * kW, kH);
        Projection p(s, 1, Projection::Beside);
        s.layers = {p.base()};
        p.layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        CHECK(s.plan().kind == Plan::Kind::Direct);
        p.layer.layerFlags |= XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        CHECK(s.plan().draws.size() == 2);
        p.layer.layerFlags = 0;
        XrCompositionLayerColorScaleBiasKHR tint{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR, nullptr, {0.5f, 1, 1, 1}, {}};
        p.layer.next = &tint;
        CHECK(s.plan().draws.size() == 2);
        p.layer.next = nullptr;
        for (auto& v : p.views) std::swap(v.fov.angleUp, v.fov.angleDown);  // upside down
        const Plan plan = s.plan();
        CHECK(plan.draws.size() == 2 && plan.eyes[0].fov.angleUp > 0 && plan.draws[0].shader.shape[2] < 0 && plan.draws[0].shader.tangents[2] > 0);
    }
    {
        // Two projections and a quad: the poses of the larger one; the other one turned.
        Scene s;
        s.chain(1, 2 * kW, kH);
        s.chain(3, kW, kH / 2);
        s.chain(4, 64, 64);
        Projection large(s, 1, Projection::Beside), small(s, 3, Projection::Beside, kW / 2, kH / 2);
        for (int eye = 0; eye < 2; ++eye) small.views[eye].pose.orientation = multiply(yaw(0.1f), small.views[eye].pose.orientation);
        small.layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        XrCompositionLayerQuad quad = quad_of(4, kView, {0, 0, -2});
        quad.eyeVisibility = XR_EYE_VISIBILITY_RIGHT;
        s.layers = {small.base(), large.base(), base(quad)};
        const Plan plan = s.plan();
        CHECK(plan.kind == Plan::Kind::Compose && !plan.copy && plan.width == kW && plan.draws.size() == 5 && plan.notes.empty());
        CHECK(near(plan.head.orientation, s.head.orientation));
        if (plan.draws.size() == 5) {
            CHECK(plan.draws[0].chain == &s.chains[3] && near(plan.draws[0].shader.rotation, yaw(-0.1f)));
            CHECK(plan.draws[2].chain == &s.chains[1] && near(plan.draws[2].shader.rotation, {0, 0, 0, 1}));
            // Fixed to the head, 2 m away from it: the right eye is right of its middle.
            CHECK(plan.draws[4].eye == 1 && near(plan.draws[4].shader.origin[0], 0.032f) && near(plan.draws[4].shader.origin[2], 2));
        }
    }
    {
        // Only a quad, or only a backdrop behind it: the predicted eyes, or the
        // backdrop's, at the recommended size.
        Scene s;
        s.chain(4, 64, 64);
        s.chain(1, 32, 16);
        const XrCompositionLayerQuad quad = quad_of(4, kStage, {0, 1.6f, -2});
        s.layers = {base(quad)};
        Plan plan = s.plan();
        CHECK(plan.kind == Plan::Kind::Compose && plan.draws.size() == 2 && plan.width == kW && near(plan.head.position, s.head.position));
        Projection backdrop(s, 1, Projection::Beside, 16, 16);
        s.layers = {backdrop.base(), base(quad)};
        plan = s.plan();
        CHECK(plan.draws.size() == 4 && plan.width == kW && plan.height == kH);
        s.layers.clear();
        plan = s.plan();
        CHECK(plan.kind == Plan::Kind::Compose && plan.draws.empty() && plan.width == kW);  // black
    }
    {
        // More than the server takes is made smaller.
        Scene s;
        s.chain(1, 2 * kW, kH);
        s.in.config.max_eye_width = 800;
        Projection p(s, 1, Projection::Beside);
        s.layers = {p.base()};
        const Plan plan = s.plan();
        CHECK(plan.kind == Plan::Kind::Compose && !plan.copy && plan.width == 800 && plan.height == kH && plan.draws.size() == 2);
    }
    {
        // What makes no sense is left out and noted; the rest is shown.
        Scene s;
        s.chain(1, 2 * kW, kH);
        s.chain(4, 64, 64).drawable = false;
        s.chain(5, 64, 64);
        Projection p(s, 1, Projection::Beside), outside(s, 1, Projection::Beside, kW, kH + 1), missing(s, 7, Projection::Beside);
        const XrCompositionLayerQuad unreleased = quad_of(4, kStage, {}), nowhere = quad_of(5, kNowhere, {});
        s.layers = {nullptr, outside.base(), missing.base(), p.base(), base(unreleased), base(nowhere)};
        s.head.position.y = 1.6f;
        const Plan plan = s.plan();
        CHECK(plan.notes.size() == 5 && plan.draws.size() == 2);
    }
}

// --- input ----------------------------------------------------------------------------------------

struct Input {
    Paths paths;
    Actions actions{paths};
    std::vector<std::shared_ptr<ActionSet>> sets;

    std::shared_ptr<ActionSet> set(uint32_t priority = 0) {
        sets.push_back(std::make_shared<ActionSet>());
        sets.back()->priority = priority;
        return sets.back();
    }
    std::shared_ptr<Action> action(const std::shared_ptr<ActionSet>& set, XrActionType type, bool hands = true) {
        auto a = std::make_shared<Action>();
        a->type = type;
        a->set = set.get();
        if (hands) a->subaction_paths = {paths.of("/user/hand/left"), paths.of("/user/hand/right")};
        set->actions.push_back(a);
        return a;
    }
    XrResult suggest(const char* profile, std::vector<std::pair<std::shared_ptr<Action>, const char*>> bindings) {
        std::vector<XrActionSuggestedBinding> all;
        for (const auto& [action, path] : bindings) all.push_back({reinterpret_cast<XrAction>(action.get()), paths.of(path)});
        return actions.suggest(paths.of(profile), all.data(), static_cast<uint32_t>(all.size()));
    }
    bool sync(const RcaxTrackingState* state, XrTime time = 1) {
        std::vector<XrActiveActionSet> active;
        for (const auto& s : sets) active.push_back({reinterpret_cast<XrActionSet>(s.get()), XR_NULL_PATH});
        return actions.sync(active.data(), static_cast<uint32_t>(active.size()), state, time);
    }
    Action::State get(const std::shared_ptr<Action>& a, const char* hand = nullptr) {
        Action::State s;
        CHECK(actions.state(*a, a->type, hand ? paths.of(hand) : XR_NULL_PATH, &s) == XR_SUCCESS);
        return s;
    }
    std::string profile() {
        XrPath p = XR_NULL_PATH;
        CHECK(actions.current_profile(paths.of("/user/hand/left"), &p) == XR_SUCCESS);
        const std::string* text = paths.text(p);
        return text ? *text : "";
    }
};
constexpr const char *kTouch = "/interaction_profiles/oculus/touch_controller", *kSimple = "/interaction_profiles/khr/simple_controller",
                     *kPico4 = "/interaction_profiles/bytedance/pico4_controller", *kNeo3 = "/interaction_profiles/bytedance/pico_neo3_controller";

void input() {
    Paths paths;
    XrPath p;
    CHECK(paths.from_string("/user/hand/left", &p) == XR_SUCCESS && *paths.text(p) == "/user/hand/left" && paths.of("/user/hand/left") == p);
    for (const char* bad : {"", "user", "/", "/user/", "/User", "/user//x"}) CHECK(paths.from_string(bad, &p) == XR_ERROR_PATH_FORMAT_INVALID);
    CHECK(!paths.text(XR_NULL_PATH) && !paths.text(999));

    Input in;
    const auto set = in.set();
    const auto grab = in.action(set, XR_ACTION_TYPE_BOOLEAN_INPUT), fire = in.action(set, XR_ACTION_TYPE_FLOAT_INPUT), move = in.action(set, XR_ACTION_TYPE_VECTOR2F_INPUT),
               aim = in.action(set, XR_ACTION_TYPE_POSE_INPUT), buzz = in.action(set, XR_ACTION_TYPE_VIBRATION_OUTPUT), any = in.action(set, XR_ACTION_TYPE_BOOLEAN_INPUT, false),
               idle = in.action(set, XR_ACTION_TYPE_BOOLEAN_INPUT);
    CHECK(in.suggest("/not/a/profile", {{grab, "/user/hand/left/input/squeeze/value"}}) == XR_ERROR_PATH_UNSUPPORTED);
    CHECK(in.suggest(kSimple, {{grab, "/user/hand/left/input/select/click"}}) == XR_SUCCESS);
    CHECK(in.suggest(kTouch, {{grab, "/user/hand/left/input/squeeze/value"},
                              {grab, "/user/hand/right/input/squeeze/value"},
                              {fire, "/user/hand/left/input/trigger/value"},
                              {fire, "/user/hand/right/input/trigger"},
                              {move, "/user/hand/left/input/thumbstick"},
                              {aim, "/user/hand/right/input/aim/pose"},
                              {buzz, "/user/hand/left/output/haptic"},
                              {buzz, "/user/hand/right/output/haptic"},
                              {any, "/user/hand/left/input/x/click"},
                              {any, "/user/hand/right/input/b/touch"},
                              {any, "/user/head/input/system/click"}}) == XR_SUCCESS);
    Action::State state;
    CHECK(in.actions.state(*grab, XR_ACTION_TYPE_BOOLEAN_INPUT, XR_NULL_PATH, &state) == XR_ERROR_ACTIONSET_NOT_ATTACHED);
    CHECK(in.actions.attach(in.sets, RCAX_HEADSET_QUEST_3) == XR_SUCCESS && in.actions.attach(in.sets, 0) == XR_ERROR_ACTIONSETS_ALREADY_ATTACHED);
    CHECK(in.suggest(kTouch, {{grab, "/user/hand/left/input/squeeze/value"}}) == XR_ERROR_ACTIONSETS_ALREADY_ATTACHED);

    RcaxTrackingState t{};
    t.controller[0].flags = t.controller[1].flags = RCAX_CONTROLLER_ACTIVE;
    CHECK(in.sync(&t, 1) && !in.sync(&t, 2));  // the profile is new once
    CHECK(in.profile() == kTouch);
    CHECK(in.get(grab).active && !in.get(idle).active && !in.get(grab).changed && in.get(grab).value.x == 0);
    CHECK(in.actions.state(*grab, XR_ACTION_TYPE_FLOAT_INPUT, XR_NULL_PATH, &state) == XR_ERROR_ACTION_TYPE_MISMATCH);
    CHECK(in.actions.state(*any, XR_ACTION_TYPE_BOOLEAN_INPUT, in.paths.of("/user/hand/left"), &state) == XR_ERROR_PATH_UNSUPPORTED);

    t.controller[1].squeeze = 0.6f;
    t.controller[0].trigger = 0.25f;
    t.controller[1].trigger = 0.75f;
    t.controller[0].thumbstick[0] = -0.5f;
    t.controller[0].thumbstick[1] = 2;  // nonsense
    t.controller[1].touches = RCAX_BUTTON_SECONDARY;
    in.sync(&t, 10);
    CHECK(in.get(grab).value.x == 1 && in.get(grab).changed && in.get(grab).since == 10 && in.get(grab, "/user/hand/right").value.x == 1 && in.get(grab, "/user/hand/left").value.x == 0);
    CHECK(in.get(fire).value.x == 0.75f && in.get(fire, "/user/hand/left").value.x == 0.25f);  // the one moved most
    CHECK(in.get(move, "/user/hand/left").value.x == -0.5f && in.get(move).value.y == 1 && !in.get(move, "/user/hand/right").active);
    CHECK(in.get(any).value.x == 1);
    // A value around the threshold does not flicker.
    t.controller[1].squeeze = 0.5f;
    in.sync(&t, 11);
    CHECK(in.get(grab).value.x == 1 && !in.get(grab).changed && in.get(grab).since == 10);
    t.controller[1].squeeze = 0.4f;
    in.sync(&t, 12);
    CHECK(in.get(grab).value.x == 0 && in.get(grab).changed && in.get(grab).since == 12);

    PoseSource source;
    CHECK(in.actions.pose_source(*aim, XR_NULL_PATH, &source) == XR_SUCCESS && source.hand == 1 && source.aim);
    CHECK(in.actions.pose_source(*aim, in.paths.of("/user/hand/left"), &source) == XR_SUCCESS && source.hand == -1);
    uint32_t hands = 0;
    CHECK(in.actions.haptic_hands(*buzz, XR_NULL_PATH, &hands) == XR_SUCCESS && hands == 3);
    CHECK(in.actions.haptic_hands(*buzz, in.paths.of("/user/hand/right"), &hands) == XR_SUCCESS && hands == 2);
    CHECK(in.actions.bound_sources(*grab).size() == 2 && in.actions.bound_sources(*idle).empty());
    CHECK(in.actions.localized_name(in.paths.of("/user/hand/right/input/b/touch"), 7) == "Right Hand Touch Controller B");

    // One controller put away, then all of them.
    t.controller[1].flags = 0;
    CHECK(in.sync(&t, 13) && !in.get(aim).active && in.get(fire).value.x == 0.25f && !in.get(fire, "/user/hand/right").active);
    CHECK(in.sync(nullptr, 14) && !in.get(fire).active && in.profile().empty());
    in.actions.detach();
    CHECK(!in.actions.attached() && !set->attached);

    // Which profile it is.
    const auto chosen = [](uint32_t model, std::vector<const char*> profiles) {
        Input i;
        const auto a = i.action(i.set(), XR_ACTION_TYPE_BOOLEAN_INPUT);
        for (const char* profile : profiles) CHECK(i.suggest(profile, {{a, "/user/hand/left/input/trigger/click"}}) == XR_SUCCESS);
        i.actions.attach(i.sets, model);
        RcaxTrackingState s{};
        s.controller[0].flags = RCAX_CONTROLLER_ACTIVE;
        s.controller[0].buttons = RCAX_BUTTON_TRIGGER;
        i.sync(&s);
        CHECK(i.get(a).value.x == 1);
        return i.profile();
    };
    CHECK(chosen(RCAX_HEADSET_PICO_4, {kSimple, kTouch, kPico4}) == kPico4);
    CHECK(chosen(RCAX_HEADSET_PICO_4, {kSimple, kTouch}) == kTouch);
    CHECK(chosen(RCAX_HEADSET_PICO_NEO3, {kPico4, kNeo3}) == kNeo3);
    CHECK(chosen(RCAX_HEADSET_QUEST_2, {kSimple, kPico4}) == kPico4);
    CHECK(chosen(RCAX_HEADSET_UNKNOWN, {kSimple}) == kSimple);
    CHECK(chosen(RCAX_HEADSET_QUEST_3, {"/interaction_profiles/valve/index_controller"}) == "/interaction_profiles/valve/index_controller");

    // A menu in front of the game takes the trigger, and only that.
    Input two;
    const auto game = two.set(0), menu = two.set(5);
    const auto shoot = two.action(game, XR_ACTION_TYPE_FLOAT_INPUT), jump = two.action(game, XR_ACTION_TYPE_BOOLEAN_INPUT), pick = two.action(menu, XR_ACTION_TYPE_BOOLEAN_INPUT);
    two.suggest(kTouch, {{shoot, "/user/hand/right/input/trigger/value"}, {jump, "/user/hand/right/input/a/click"}, {pick, "/user/hand/right/input/trigger/value"}});
    two.actions.attach(two.sets, 0);
    t.controller[1].flags = RCAX_CONTROLLER_ACTIVE;
    t.controller[1].trigger = 1;
    t.controller[1].buttons = RCAX_BUTTON_PRIMARY;
    two.sync(&t);
    CHECK(!two.get(shoot).active && two.get(jump).value.x == 1 && two.get(pick).value.x == 1);
    const XrActiveActionSet only{reinterpret_cast<XrActionSet>(game.get()), XR_NULL_PATH};
    two.actions.sync(&only, 1, &t, 2);
    CHECK(two.get(shoot).value.x == 1 && !two.get(pick).active);
}

}  // namespace

int main() {
    a_connection();
    frames_and_images();
    a_lost_connection();
    surfaces_by_port();
    protocol_errors();
    a_sparse_config();
    many_threads();
    pacing();
    tracking();
    motions();
    plans();
    input();
    return checks_done("rincast-bridge-client");
}
