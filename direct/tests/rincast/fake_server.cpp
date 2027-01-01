#include "fake_server.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#else
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {

constexpr uint32_t kTracked = RCAX_POSE_ORIENTATION_VALID | RCAX_POSE_POSITION_VALID | RCAX_POSE_ORIENTATION_TRACKED | RCAX_POSE_POSITION_TRACKED |
                              RCAX_POSE_LINEAR_VELOCITY_VALID | RCAX_POSE_ANGULAR_VELOCITY_VALID;

#if defined(_WIN32)
void close_socket(uintptr_t s) { closesocket(s); }
void shut(uintptr_t s) { shutdown(s, SD_BOTH); }
#else
void close_socket(int s) { ::close(s); }
void shut(int s) { shutdown(s, SHUT_RDWR); }
#endif

RcaxPose pose(float yaw, float x, float y, float z) { return {{0, std::sin(yaw / 2), 0, std::cos(yaw / 2)}, {x, y, z}}; }

}  // namespace

int64_t FakeServer::now_ns() {
#if defined(_WIN32)
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart / f.QuadPart * 1'000'000'000 + c.QuadPart % f.QuadPart * 1'000'000'000 / f.QuadPart;
#elif defined(__APPLE__)
    return static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
#else
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1'000'000'000LL + t.tv_nsec;
#endif
}

// The numbers of nullxr's headset, so that what an app draws there looks the
// same here.
RcaxConfig FakeOptions::default_config() {
    RcaxConfig c{};
    c.protocol_version = RCAX_VERSION;
    c.flags = RCAX_CONFIG_HEADSET_CONNECTED;
    c.headset_model = RCAX_HEADSET_QUEST_3;
    c.eye_width = 2064;
    c.eye_height = 2208;
    c.max_eye_width = c.max_eye_height = 4096;
    c.preferred_format = RCAX_FORMAT_BGRA8_UNORM;
    c.formats = 1u << RCAX_FORMAT_BGRA8_UNORM | 1u << RCAX_FORMAT_RGBA16_FLOAT;
    c.image_count = 3;
    c.refresh_rate = 90;
    c.ipd = 0.064f;
    c.fov[0] = {-0.94f, 0.75f, 0.84f, -0.94f};
    c.fov[1] = {-0.75f, 0.94f, 0.84f, -0.94f};
    c.eye_in_head[0] = pose(0, -0.032f, 0, 0);
    c.eye_in_head[1] = pose(0, 0.032f, 0, 0);
    c.session_token = 0x1122334455667788;
    std::strcpy(c.headset_name, "Fake Quest");
    return c;
}

FakeServer::FakeServer(FakeOptions options) : options_(std::move(options)) {}
FakeServer::~FakeServer() { stop(); }

bool FakeServer::start() {
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    DeleteFileA(options_.path.c_str());
#else
    unlink(options_.path.c_str());
#endif
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (options_.path.size() >= sizeof address.sun_path) return false;
    std::memcpy(address.sun_path, options_.path.c_str(), options_.path.size() + 1);
    listener_ = static_cast<Socket>(socket(AF_UNIX, SOCK_STREAM, 0));
    if (listener_ == kNone) return false;
    if (bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 || listen(listener_, 4) != 0) {
        std::printf("fake server: cannot listen on %s\n", options_.path.c_str());
        close_socket(listener_);
        listener_ = kNone;
        return false;
    }
    if (!options_.shm.empty()) {
        options_.config.flags |= RCAX_CONFIG_TRACKING_SHM;
        std::snprintf(options_.config.tracking_path, sizeof options_.config.tracking_path, "%s", options_.shm.c_str());
#if defined(_WIN32)
        HANDLE file = CreateFileA(options_.shm.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        shm_mapping_ = CreateFileMappingA(file, nullptr, PAGE_READWRITE, 0, sizeof(RcaxTrackingShm), nullptr);
        CloseHandle(file);
        shm_ = shm_mapping_ ? static_cast<RcaxTrackingShm*>(MapViewOfFile(shm_mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RcaxTrackingShm))) : nullptr;
#else
        const int file = open(options_.shm.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        if (file < 0 || ftruncate(file, sizeof(RcaxTrackingShm)) != 0) return false;
        void* at = mmap(nullptr, sizeof(RcaxTrackingShm), PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
        ::close(file);
        shm_ = at == MAP_FAILED ? nullptr : static_cast<RcaxTrackingShm*>(at);
#endif
        if (!shm_) return false;
        shm_->magic = RCAX_MAGIC;
        shm_->version = RCAX_VERSION;
        shm_->size = sizeof(RcaxTrackingShm);
    }
    stop_ = false;
    server_ = std::thread([this] { serve(); });
    player_ = std::thread([this] { play(); });
    return true;
}

void FakeServer::stop() {
    if (listener_ == kNone) return;
    stop_ = true;
    close_connection();
    // accept() wakes up for a last client, on every platform.
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, options_.path.c_str(), options_.path.size() + 1);
    const auto last = static_cast<Socket>(socket(AF_UNIX, SOCK_STREAM, 0));
    (void)connect(last, reinterpret_cast<const sockaddr*>(&address), sizeof address);
    server_.join();
    player_.join();
    close_socket(last);
    close_socket(listener_);
    listener_ = kNone;
#if defined(_WIN32)
    if (shm_) UnmapViewOfFile(shm_);
    if (shm_mapping_) CloseHandle(shm_mapping_);
    DeleteFileA(options_.path.c_str());
#else
    if (shm_) munmap(shm_, sizeof *shm_);
    unlink(options_.path.c_str());
#endif
    if (!options_.shm.empty()) std::remove(options_.shm.c_str());
    shm_ = nullptr;
    shm_mapping_ = nullptr;
}

void FakeServer::problem(const std::string& what) {
    seen_.problems.push_back(what);
    std::printf("fake server: PROBLEM %s\n", what.c_str());
    std::fflush(stdout);
}

bool FakeServer::wait_for(const std::function<bool(const Seen&)>& what, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> held(lock_);
    return changed_.wait_for(held, timeout, [&] { return what(seen_); });
}
FakeServer::Seen FakeServer::look() {
    std::lock_guard<std::mutex> held(lock_);
    return seen_;
}
void FakeServer::clear() {
    std::lock_guard<std::mutex> held(lock_);
    seen_.frames.clear();
    seen_.frame_times.clear();
    seen_.haptics.clear();
    seen_.sessions.clear();
}

void FakeServer::send_bytes(const void* bytes, size_t size) {
    std::lock_guard<std::mutex> held(send_lock_);
    put(bytes, size);
}
void FakeServer::put(const void* bytes, size_t size) {
    const char* at = static_cast<const char*>(bytes);
#if defined(__linux__)
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (size && client_ != kNone) {
        const auto n = ::send(client_, at, static_cast<int>(size), flags);
        if (n <= 0) return;
        at += n;
        size -= static_cast<size_t>(n);
    }
}
void FakeServer::send(uint16_t type, const void* payload, uint32_t size) {
    std::lock_guard<std::mutex> held(send_lock_);
    std::vector<uint8_t> bytes(sizeof(RcaxHeader) + size);
    const RcaxHeader header = rcax_header(type, size, sequence_++);
    std::memcpy(bytes.data(), &header, sizeof header);
    if (size) std::memcpy(bytes.data() + sizeof header, payload, size);
    put(bytes.data(), bytes.size());
}
void FakeServer::configure(const RcaxConfig& config) {
    {
        std::lock_guard<std::mutex> held(lock_);
        const RcaxConfig old = options_.config;
        options_.config = config;
        // The tracking's way stays as it was set up.
        options_.config.flags = (config.flags & ~static_cast<uint32_t>(RCAX_CONFIG_TRACKING_SHM)) | (old.flags & RCAX_CONFIG_TRACKING_SHM);
        std::memcpy(options_.config.tracking_path, old.tracking_path, sizeof old.tracking_path);
        if (!greeted_) return;
    }
    send(RCAX_MSG_CONFIG, &options_.config, sizeof options_.config);
}
void FakeServer::close_connection() {
    std::lock_guard<std::mutex> held(send_lock_);
    if (client_ != kNone) shut(client_);
}
void FakeServer::change_tracking(std::function<void(RcaxTrackingState*)> change) {
    std::lock_guard<std::mutex> held(lock_);
    change_ = std::move(change);
}
void FakeServer::hold_frames(bool hold) {
    std::lock_guard<std::mutex> held(lock_);
    hold_ = hold;
}

// --- a client ------------------------------------------------------------------------

void FakeServer::serve() {
    while (!stop_) {
        const auto s = static_cast<Socket>(accept(listener_, nullptr, nullptr));
        if (s == kNone || stop_) {
            if (s != kNone) close_socket(s);
            continue;
        }
#if defined(__APPLE__)
        const int on = 1;
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
        {
            std::lock_guard<std::mutex> held(send_lock_);
            client_ = s;
            sequence_ = 0;
        }
        const auto read = [&](void* to, size_t size) {
            auto* at = static_cast<char*>(to);
            while (size) {
                const auto n = recv(s, at, static_cast<int>(size), 0);
                if (n <= 0) return false;
                at += n;
                size -= static_cast<size_t>(n);
            }
            return true;
        };
        RcaxHeader header;
        std::vector<uint8_t> payload;
        uint32_t expected = 0;
        bool bye = false;
        while (read(&header, sizeof header)) {
            const RcaxHeaderCheck check = rcax_check_header(&header);
            if (check != RCAX_HEADER_OK) {
                std::lock_guard<std::mutex> held(lock_);
                problem("a bad header (" + std::to_string(check) + ")");
                break;
            }
            payload.resize(header.length);
            if (header.length && !read(payload.data(), payload.size())) break;
            if (header.sequence != expected++) {
                std::lock_guard<std::mutex> held(lock_);
                problem("message " + std::to_string(header.sequence) + " instead of " + std::to_string(expected - 1));
            }
            if (header.type == RCAX_MSG_BYE) {
                bye = true;
                break;
            }
            if (!take(header, payload)) break;
        }
        {
            std::lock_guard<std::mutex> held(send_lock_);
            close_socket(s);
            client_ = kNone;
        }
        std::lock_guard<std::mutex> held(lock_);
        ++(bye ? seen_.byes : seen_.lost);
        greeted_ = false;
        held_.clear();
        swapchains_.clear();
        last_frame_ = 0;
        if (options_.verbose) std::printf("fake server: %s after %llu frames\n", bye ? "BYE" : "connection lost", static_cast<unsigned long long>(total_)), std::fflush(stdout);
        changed_.notify_all();
    }
}

bool FakeServer::take(const RcaxHeader& header, const std::vector<uint8_t>& payload) {
    const auto as = [&]<class T>(T out) {
        std::memcpy(&out, payload.data(), sizeof out);
        return out;
    };
    if (header.type == RCAX_MSG_HELLO) {
        RcaxConfig config;
        {
            std::lock_guard<std::mutex> held(lock_);
            const auto hello = as(RcaxHello{});
            seen_.hellos.push_back(hello);
            if (greeted_) problem("HELLO twice");
            greeted_ = true;
            config = options_.config;
            if (options_.verbose) std::printf("fake server: HELLO from %s %s for %s\n", hello.client_name, hello.client_version, hello.application_name), std::fflush(stdout);
        }
        send(RCAX_MSG_CONFIG, &config, sizeof config);
        changed_.notify_all();
        return true;
    }
    bool goes_on = true;
    RcaxSwapchainStatus status{};
    {
        std::lock_guard<std::mutex> held(lock_);
        if (!greeted_) problem("message " + std::to_string(header.type) + " before HELLO");
        switch (header.type) {
        case RCAX_MSG_SWAPCHAIN_REGISTER: {
            const auto r = as(RcaxSwapchainRegister{});
            seen_.registered.push_back(r);
            if (!r.swapchain_id || swapchains_.count(r.swapchain_id)) problem("swapchain id " + std::to_string(r.swapchain_id) + " is 0 or taken");
            if (r.image_count < 1 || r.image_count > RCAX_MAX_SWAPCHAIN_IMAGES || !r.width || !r.height) problem("a swapchain of no size");
            for (uint32_t i = 0; i < r.image_count && i < RCAX_MAX_SWAPCHAIN_IMAGES; ++i)
                if (!r.surface_id[i]) problem("no surface id");
            if (!(options_.config.formats & 1u << r.format)) problem("format " + std::to_string(r.format) + " was not offered");
            status = {r.swapchain_id, options_.refuse};
            if (!options_.refuse) swapchains_[r.swapchain_id] = r;
            if (options_.verbose)
                std::printf("fake server: swapchain %u: %ux%u format %u, %u images, transfer %u\n", r.swapchain_id, r.width, r.height, r.format, r.image_count, r.transfer),
                    std::fflush(stdout);
            break;
        }
        case RCAX_MSG_SWAPCHAIN_UNREGISTER: {
            const uint32_t id = as(RcaxSwapchainUnregister{}).swapchain_id;
            seen_.unregistered.push_back(id);
            if (!swapchains_.erase(id) && !options_.refuse) problem("unregisters swapchain " + std::to_string(id) + ", which is not registered");
            status = {id, RCAX_SWAPCHAIN_UNREGISTERED};
            break;
        }
        case RCAX_MSG_FRAME_SUBMIT: submit(as(RcaxFrameSubmit{})); break;
        case RCAX_MSG_HAPTIC_EVENT: seen_.haptics.push_back(as(RcaxHapticEvent{})); break;
        case RCAX_MSG_SESSION_STATE: seen_.sessions.push_back(as(RcaxSessionState{}).running); break;
        case RCAX_MSG_ERROR:
            seen_.errors.push_back(as(RcaxError{}));
            goes_on = false;
            break;
        default: problem("a server's message, " + std::to_string(header.type));
        }
    }
    if (status.swapchain_id) send(RCAX_MSG_SWAPCHAIN_STATUS, &status, sizeof status);
    changed_.notify_all();
    return goes_on;
}

void FakeServer::submit(const RcaxFrameSubmit& frame) {
    const int64_t now = now_ns();
    seen_.frames.push_back(frame);
    seen_.frame_times.push_back(now);
    ++total_;
    if (frame.frame_id != last_frame_ + 1) problem("frame " + std::to_string(frame.frame_id) + " after " + std::to_string(last_frame_));
    last_frame_ = frame.frame_id;
    if (frame.submit_time_ns > now || now - frame.submit_time_ns > 1'000'000'000) problem("a submit time that is not now");
    if (frame.flags || frame.reserved) problem("bits of the frame that are none");
    Held h{frame.frame_id, now + static_cast<int64_t>(options_.release_ms * 1e6), {}};
    for (const RcaxFrameEye& e : frame.eye) {
        const auto it = swapchains_.find(e.swapchain_id);
        if (it == swapchains_.end()) {
            problem("frame of swapchain " + std::to_string(e.swapchain_id) + ", which is not registered");
            continue;
        }
        const RcaxSwapchainRegister& s = it->second;
        if (e.image_index >= s.image_count) problem("an image that does not exist");
        if (e.x < 0 || e.y < 0 || !e.width || !e.height || e.x + e.width > s.width || e.y + e.height > s.height) problem("a rectangle outside of its image");
        float length = 0;
        for (const float v : e.pose.orientation) length += v * v;
        if (std::fabs(length - 1) > 0.01f || !(e.fov.left < e.fov.right) || !(e.fov.down < e.fov.up)) problem("an eye that looks nowhere");
        const std::pair<uint32_t, uint32_t> image{e.swapchain_id, e.image_index};
        for (const Held& other : held_)
            if (std::find(other.images.begin(), other.images.end(), image) != other.images.end())
                problem("frame " + std::to_string(frame.frame_id) + " with image " + std::to_string(e.image_index) + " of swapchain " + std::to_string(e.swapchain_id) + ", which frame " +
                        std::to_string(other.frame) + " has");
        if (std::find(h.images.begin(), h.images.end(), image) == h.images.end()) h.images.push_back(image);
    }
    held_.push_back(std::move(h));
}

// --- tracking and releases ------------------------------------------------------------

RcaxTrackingState FakeServer::sample(int64_t now) {  // lock_ held
    RcaxTrackingState s{};
    const float t = options_.still ? 0 : static_cast<float>(static_cast<double>(now % 1'000'000'000'000) * 1e-9);
    const float move = options_.still ? 0.0f : 1.0f;
    s.sample_id = ++sample_id_;
    s.sample_time_ns = now;
    const auto period = static_cast<int64_t>(1e9 / options_.config.refresh_rate);
    // A frame that comes now is encoded, sent and shown in 25 ms at the earliest.
    s.predicted_display_time_ns = (now + 25'000'000 + period - 1) / period * period;
    s.display_period_ns = period;
    s.flags = options_.present ? RCAX_TRACKING_USER_PRESENT : 0;
    s.ipd = options_.config.ipd;
    s.battery = 0.8f;
    // The head looks around and sways.
    const float yaw = move * 0.4f * std::sin(t), x = move * 0.1f * std::sin(2 * t);
    s.hmd = {pose(yaw, x, 1.6f, 0), {move * 0.2f * std::cos(2 * t), 0, 0}, {0, move * 0.4f * std::cos(t), 0}, kTracked};
    for (int hand = 0; hand < 2; ++hand) {
        const float side = hand ? 0.2f : -0.2f;
        RcaxController& c = s.controller[hand];
        c.flags = RCAX_CONTROLLER_ACTIVE;
        c.battery = -1;
        c.grip = {pose(0, side, 1.3f + move * 0.05f * std::sin(t), -0.4f), {0, move * 0.05f * std::cos(t), 0}, {0, 0, 0}, kTracked};
        c.aim = c.grip;
        c.aim.pose.position[2] -= 0.05f;
        if (!options_.still) {
            // The trigger is pulled every second; the stick goes round.
            c.trigger = std::max(0.0f, std::sin(6.2831853f * t));
            if (c.trigger > 0.8f) c.buttons |= RCAX_BUTTON_TRIGGER;
            if (c.trigger > 0) c.touches |= RCAX_BUTTON_TRIGGER;
            c.thumbstick[0] = std::cos(t);
            c.thumbstick[1] = std::sin(t);
        }
        if (options_.config.flags & RCAX_CONFIG_HAND_TRACKING) {
            s.hand[hand].flags = RCAX_HAND_ACTIVE;
            for (uint32_t j = 0; j < RCAX_HAND_JOINTS; ++j) s.hand[hand].joints[j] = {pose(0, side + 0.001f * static_cast<float>(j), 1.3f, -0.4f), 0.008f};
        }
    }
    for (RcaxMotion* m : {&s.hmd, &s.controller[0].grip, &s.controller[0].aim, &s.controller[1].grip, &s.controller[1].aim}) {
        m->pose.position[0] += options_.x;
        m->pose.position[2] += options_.z;
    }
    if (change_) change_(&s);
    return s;
}

void FakeServer::play() {
    const auto step = std::chrono::nanoseconds(static_cast<int64_t>(1e9 / options_.tracking_hz));
    int64_t next = now_ns(), said = next;
    uint64_t said_total = 0;
    while (!stop_) {
        const int64_t now = now_ns();
        RcaxTrackingState s;
        std::vector<RcaxFrameRelease> releases;
        bool talk = false;
        {
            std::lock_guard<std::mutex> held(lock_);
            talk = greeted_;
            if (now >= next) s = sample(now);
            for (auto it = held_.begin(); !hold_ && it != held_.end();) {
                if (it->due > now) {
                    ++it;
                    continue;
                }
                const bool drop = options_.drop_every && it->frame % static_cast<uint64_t>(options_.drop_every) == 0;
                releases.push_back({it->frame, now, drop ? uint32_t{RCAX_FRAME_DROPPED} : uint32_t{RCAX_FRAME_ENCODED}, 0});
                it = held_.erase(it);
            }
            if (options_.verbose && now - said >= 1'000'000'000) {
                if (total_ != said_total) std::printf("fake server: %llu frames\n", static_cast<unsigned long long>(total_)), std::fflush(stdout);
                said = now;
                said_total = total_;
            }
        }
        if (now >= next) {
            next = std::max(next + step.count(), now - step.count());
            if (shm_) rcax_tracking_write(shm_, &s);
            else if (talk) send(RCAX_MSG_TRACKING_STATE, &s, sizeof s);
        }
        if (talk)
            for (const RcaxFrameRelease& r : releases) send(RCAX_MSG_FRAME_RELEASE, &r, sizeof r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
