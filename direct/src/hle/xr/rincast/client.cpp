#include "client.h"

#include "framing.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace axrb::hle::rincast {

namespace {

std::string text(const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    return buffer;
}

// Of a message whose payload the reader found long enough.
template <class T>
T read(const uint8_t* payload) {
    T out;
    std::memcpy(&out, payload, sizeof out);
    return out;
}

// A name from the other process: with an end, whatever it sent.
template <size_t N>
void terminate(char (&name)[N]) {
    name[N - 1] = 0;
}

}  // namespace

RcaxConfig sensible(RcaxConfig c) {
    terminate(c.headset_name);
    terminate(c.mach_service);
    terminate(c.tracking_path);
    if (!c.eye_width || !c.eye_height) c.eye_width = 2064, c.eye_height = 2208;
    if (c.max_eye_width) c.eye_width = std::min(c.eye_width, c.max_eye_width);
    if (c.max_eye_height) c.eye_height = std::min(c.eye_height, c.max_eye_height);
    c.formats |= 1u << RCAX_FORMAT_BGRA8_UNORM | 1u << RCAX_FORMAT_RGBA16_FLOAT;  // "every server takes the first two"
    if (c.preferred_format > RCAX_FORMAT_RGBA8_UNORM || !(c.formats & 1u << c.preferred_format)) c.preferred_format = RCAX_FORMAT_BGRA8_UNORM;
    if (!c.preferred_format) c.preferred_format = RCAX_FORMAT_BGRA8_UNORM;
    c.image_count = c.image_count ? std::clamp(c.image_count, 2u, RCAX_MAX_SWAPCHAIN_IMAGES) : 3;
    if (!std::isfinite(c.refresh_rate) || c.refresh_rate < 10 || c.refresh_rate > 1000) c.refresh_rate = 90;
    if (!std::isfinite(c.ipd) || c.ipd <= 0 || c.ipd > 0.2f) c.ipd = 0.064f;
    for (int eye = 0; eye < 2; ++eye) {
        RcaxFov& f = c.fov[eye];
        const auto angle = [](float v) { return std::isfinite(v) && std::fabs(v) < 1.55f; };
        if (!angle(f.left) || !angle(f.right) || !angle(f.up) || !angle(f.down) || f.right <= f.left || f.up <= f.down) {
            const float outer = 0.94f, inner = 0.75f;
            f = {eye ? -inner : -outer, eye ? outer : inner, 0.84f, -0.94f};
        }
        RcaxPose& p = c.eye_in_head[eye];
        float length = 0;
        for (float v : p.orientation) length += v * v;
        if (!(std::fabs(length - 1) < 0.01f)) p = {{0, 0, 0, 1}, {eye ? c.ipd / 2 : -c.ipd / 2, 0, 0}};
    }
    return c;
}

Client::Client(Outside outside, const RcaxHello& hello) : outside_(std::move(outside)), hello_(hello) {}

void Client::log(Level level, const std::string& what) const {
    if (outside_.log) outside_.log(level, what);
}

// --- the connection ------------------------------------------------------------------

void Client::connected() {
    std::lock_guard<std::mutex> held(lock_);
    ++connection_;
    phase_ = Phase::Greeting;
    error_ = 0;
    next_frame_ = 1;
    outside_.send(RCAX_MSG_HELLO, &hello_, sizeof hello_);
}

void Client::complain(uint32_t code, const std::string& what) {
    log(Level::Error, "the server sent " + what + ": closing the connection");
    RcaxError e{};
    e.code = code;
    std::snprintf(e.message, sizeof e.message, "%s", what.c_str());
    std::lock_guard<std::mutex> held(lock_);
    if (phase_ != Phase::Disconnected) outside_.send(RCAX_MSG_ERROR, &e, sizeof e);
}

bool Client::handle(uint16_t type, const uint8_t* payload, uint32_t) {
    switch (type) {
    case RCAX_MSG_CONFIG: {
        const auto config = read<RcaxConfig>(payload);
        if (config.protocol_version != RCAX_VERSION) {
            complain(RCAX_ERROR_VERSION, text("CONFIG for protocol version %u", config.protocol_version));
            return false;
        }
        configure(config);
        return true;
    }
    case RCAX_MSG_ERROR: {
        auto e = read<RcaxError>(payload);
        terminate(e.message);
        log(Level::Error, text("the RinCast server reports error %u: %s", e.code, e.message));
        std::lock_guard<std::mutex> held(lock_);
        error_ = e.code ? e.code : uint32_t{RCAX_ERROR_INTERNAL};
        return false;
    }
    case RCAX_MSG_BYE: log(Level::Info, "the RinCast server says goodbye"); return false;
    default: break;
    }
    if (phase() != Phase::Running) {
        complain(RCAX_ERROR_STATE, text("%s before CONFIG", message_name(type)));
        return false;
    }
    switch (type) {
    case RCAX_MSG_SWAPCHAIN_STATUS: status(read<RcaxSwapchainStatus>(payload)); return true;
    case RCAX_MSG_FRAME_RELEASE: release(read<RcaxFrameRelease>(payload)); return true;
    case RCAX_MSG_TRACKING_STATE:
        if (outside_.tracked) outside_.tracked(read<RcaxTrackingState>(payload));
        return true;
    default:
        // One of the client's own messages: this is no RinCast server.
        complain(RCAX_ERROR_BAD_MESSAGE, message_name(type));
        return false;
    }
}

void Client::disconnected() {
    std::lock_guard<std::mutex> held(lock_);
    if (phase_ == Phase::Disconnected) return;
    phase_ = Phase::Disconnected;
    // Every image is the client's again. The holds of frames that are still
    // being made stay: submit() ends them.
    for (auto& [id, frame] : frames_)
        for (uint32_t i = 0; i < frame.count; ++i) drop(frame.images[i]);
    frames_.clear();
    for (auto& [id, s] : swapchains_) {
        s.state = Registration::Waiting;
        s.sent = false;
        s.transfer = s.tried = 0;
    }
    changed_.notify_all();
}

void Client::configure(const RcaxConfig& given) {
    const RcaxConfig config = sensible(given);
    bool first;
    {
        std::lock_guard<std::mutex> held(lock_);
        first = phase_ == Phase::Greeting;
        phase_ = Phase::Running;
        config_ = config;
        has_config_ = true;
        if (first) ++configured_;
    }
    log(Level::Info, text("%s: %s, %ux%u per eye at %.1f Hz, formats 0x%x (prefers %u), %u images, surfaces by %s, tracking %s%s",
                          first ? "connected to RinCast" : "RinCast's configuration changed",
                          config.flags & RCAX_CONFIG_HEADSET_CONNECTED ? (config.headset_name[0] ? config.headset_name : "a headset") : "no headset",
                          config.eye_width, config.eye_height, static_cast<double>(config.refresh_rate), config.formats, config.preferred_format, config.image_count,
                          config.mach_service[0] ? config.mach_service : "id", config.flags & RCAX_CONFIG_TRACKING_SHM ? "in shared memory" : "on the socket",
                          config.flags & RCAX_CONFIG_HAND_TRACKING ? ", hands" : ""));
    // The tracking source first: who waits for the headset asks for poses next.
    if (outside_.configured) outside_.configured(config);
    register_all();
    std::lock_guard<std::mutex> held(lock_);
    if (first && running_ && phase_ == Phase::Running) {
        const RcaxSessionState state{1, 0};
        outside_.send(RCAX_MSG_SESSION_STATE, &state, sizeof state);
    }
    changed_.notify_all();
}

// --- state ---------------------------------------------------------------------------

Phase Client::phase() const {
    std::lock_guard<std::mutex> held(lock_);
    return phase_;
}
bool Client::headset() const {
    std::lock_guard<std::mutex> held(lock_);
    return phase_ == Phase::Running && (config_.flags & RCAX_CONFIG_HEADSET_CONNECTED);
}
bool Client::config(RcaxConfig* out) const {
    std::lock_guard<std::mutex> held(lock_);
    if (has_config_) *out = config_;
    return has_config_;
}
uint64_t Client::connections() const {
    std::lock_guard<std::mutex> held(lock_);
    return configured_;
}
uint32_t Client::refused_with() const {
    std::lock_guard<std::mutex> held(lock_);
    return error_;
}
bool Client::wait_for_headset(std::chrono::nanoseconds timeout) const {
    std::unique_lock<std::mutex> held(lock_);
    return changed_.wait_for(held, timeout, [&] { return phase_ == Phase::Running && (config_.flags & RCAX_CONFIG_HEADSET_CONNECTED); });
}

// --- swapchains ----------------------------------------------------------------------

uint32_t Client::add_swapchain(Surfaces surfaces) {
    uint32_t id;
    {
        std::lock_guard<std::mutex> held(lock_);
        id = next_swapchain_++;
        if (!next_swapchain_) next_swapchain_ = 1;  // 0 is no id
        swapchains_[id].surfaces = std::move(surfaces);
    }
    register_all();
    return id;
}

void Client::remove_swapchain(uint32_t id) {
    std::lock_guard<std::mutex> held(lock_);
    const auto it = swapchains_.find(id);
    if (it == swapchains_.end()) return;
    if (it->second.sent && phase_ == Phase::Running) {
        const RcaxSwapchainUnregister message{id, 0};
        outside_.send(RCAX_MSG_SWAPCHAIN_UNREGISTER, &message, sizeof message);
    }
    swapchains_.erase(it);
    changed_.notify_all();
}

Registration Client::registration(uint32_t id) const {
    std::lock_guard<std::mutex> held(lock_);
    const auto it = swapchains_.find(id);
    return it == swapchains_.end() || phase_ != Phase::Running ? Registration::Waiting : it->second.state;
}

// Registers what the server does not know yet. The ports go first and without
// the lock (sending them may wait for the server), so another thread can lose
// the connection or the swapchain meanwhile.
void Client::register_all() {
    std::unique_lock<std::mutex> held(lock_);
    for (;;) {
        if (phase_ != Phase::Running) return;
        const auto it = std::find_if(swapchains_.begin(), swapchains_.end(),
                                     [](const auto& s) { return !s.second.sent && !s.second.handing && s.second.state == Registration::Waiting; });
        if (it == swapchains_.end()) return;
        const uint32_t id = it->first;
        const uint64_t connection = connection_;
        const Surfaces surfaces = it->second.surfaces;
        uint32_t tried = it->second.tried, transfer = RCAX_TRANSFER_SURFACE_ID;
        const bool ports = outside_.send_ports && config_.mach_service[0] && !(tried & RCAX_TRANSFER_MACH_PORT);
        if (ports) {
            const std::string service = config_.mach_service;
            const RcaxSurfaceTag tag{RCAX_MAGIC, RCAX_VERSION, config_.session_token, id, 0};
            it->second.handing = true;
            held.unlock();
            const bool ok = outside_.send_ports(surfaces, service, tag);
            held.lock();
            tried |= RCAX_TRANSFER_MACH_PORT;
            if (ok) transfer = RCAX_TRANSFER_MACH_PORT;
        }
        const auto now = swapchains_.find(id);
        if (now == swapchains_.end()) continue;  // destroyed meanwhile
        now->second.handing = false;
        if (connection != connection_ || phase_ != Phase::Running) continue;  // the ports went to a server that is gone
        Swapchain& s = now->second;
        if (transfer == RCAX_TRANSFER_SURFACE_ID && (tried & RCAX_TRANSFER_SURFACE_ID)) {
            s.state = Registration::Refused;
            log(Level::Error, text("swapchain %u: the server found its surfaces in no way", id));
            continue;
        }
        s.tried = tried | transfer;
        s.transfer = transfer;
        s.sent = true;
        RcaxSwapchainRegister message{};
        message.swapchain_id = id;
        message.transfer = transfer;
        message.format = surfaces.format;
        message.width = surfaces.width;
        message.height = surfaces.height;
        message.image_count = static_cast<uint32_t>(std::min<size_t>(surfaces.images.size(), RCAX_MAX_SWAPCHAIN_IMAGES));
        for (uint32_t i = 0; i < message.image_count; ++i) message.surface_id[i] = surfaces.images[i].id;
        outside_.send(RCAX_MSG_SWAPCHAIN_REGISTER, &message, sizeof message);
    }
}

void Client::status(const RcaxSwapchainStatus& status) {
    bool again = false;
    {
        std::lock_guard<std::mutex> held(lock_);
        const auto it = swapchains_.find(status.swapchain_id);
        if (it == swapchains_.end() || !it->second.sent) return;  // unregistered meanwhile
        Swapchain& s = it->second;
        switch (status.result) {
        case RCAX_SWAPCHAIN_REGISTERED: s.state = Registration::Registered; break;
        case RCAX_SWAPCHAIN_UNREGISTERED: break;
        case RCAX_SWAPCHAIN_BAD_SURFACE:
            // "Register again with the other transfer", if there is one left.
            again = s.transfer == RCAX_TRANSFER_MACH_PORT ? !(s.tried & RCAX_TRANSFER_SURFACE_ID)
                                                          : outside_.send_ports && config_.mach_service[0] && !(s.tried & RCAX_TRANSFER_MACH_PORT);
            s.sent = false;
            s.state = again ? Registration::Waiting : Registration::Refused;
            log(Level::Warn, text("swapchain %u: the server does not find its surfaces by %s%s", status.swapchain_id,
                                  s.transfer == RCAX_TRANSFER_MACH_PORT ? "Mach port" : "id", again ? ", trying the other way" : ""));
            break;
        default:
            s.sent = false;
            s.state = Registration::Refused;
            log(Level::Warn, text("swapchain %u (format %u, %ux%u): refused with %u", status.swapchain_id, s.surfaces.format, s.surfaces.width,
                                  s.surfaces.height, status.result));
        }
        changed_.notify_all();
    }
    if (again) register_all();
}

// --- images and frames ---------------------------------------------------------------

void Client::take(ImageName image) {
    std::lock_guard<std::mutex> held(lock_);
    ++holds_[{image.swapchain, image.index}];
}
void Client::drop(ImageName image) {
    const auto it = holds_.find({image.swapchain, image.index});
    if (it == holds_.end()) return;
    if (!--it->second) holds_.erase(it);
}
void Client::give_back(ImageName image) {
    std::lock_guard<std::mutex> held(lock_);
    drop(image);
    changed_.notify_all();
}
bool Client::taken(ImageName image) const {
    std::lock_guard<std::mutex> held(lock_);
    return holds_.count({image.swapchain, image.index}) != 0;
}
bool Client::wait_free(ImageName image, std::chrono::nanoseconds timeout) const {
    std::unique_lock<std::mutex> held(lock_);
    const auto free = [&] { return holds_.count({image.swapchain, image.index}) == 0; };
    if (timeout.count() <= 0) return free();
    // XR_INFINITE_DURATION and the like: more than the clock can add.
    if (timeout > std::chrono::hours(24)) {
        changed_.wait(held, free);
        return true;
    }
    return changed_.wait_for(held, timeout, free);
}

uint64_t Client::submit(RcaxFrameSubmit frame) {
    Frame record;
    record.images[0] = {frame.eye[0].swapchain_id, frame.eye[0].image_index};
    record.images[1] = {frame.eye[1].swapchain_id, frame.eye[1].image_index};
    record.count = record.images[0] == record.images[1] ? 1 : 2;
    std::lock_guard<std::mutex> held(lock_);
    bool ok = phase_ == Phase::Running;
    for (uint32_t i = 0; ok && i < record.count; ++i) {
        const auto it = swapchains_.find(record.images[i].swapchain);
        ok = it != swapchains_.end() && it->second.state == Registration::Registered;
    }
    if (!ok) {
        for (uint32_t i = 0; i < record.count; ++i) drop(record.images[i]);
        changed_.notify_all();
        return 0;
    }
    frame.frame_id = next_frame_++;
    frames_[frame.frame_id] = record;
    ++counts_.submitted;
    outside_.send(RCAX_MSG_FRAME_SUBMIT, &frame, sizeof frame);
    return frame.frame_id;
}

void Client::release(const RcaxFrameRelease& release) {
    std::lock_guard<std::mutex> held(lock_);
    const auto it = frames_.find(release.frame_id);
    if (it == frames_.end()) {
        // Not one of this connection, or released already. Nothing to free.
        log(Level::Warn, text("the server releases frame %llu, which it does not have", static_cast<unsigned long long>(release.frame_id)));
        return;
    }
    for (uint32_t i = 0; i < it->second.count; ++i) drop(it->second.images[i]);
    frames_.erase(it);
    switch (release.result) {
    case RCAX_FRAME_ENCODED: ++counts_.encoded; break;
    case RCAX_FRAME_DROPPED: ++counts_.dropped; break;
    default:
        if (!counts_.invalid++) log(Level::Warn, text("the server calls frame %llu invalid", static_cast<unsigned long long>(release.frame_id)));
    }
    changed_.notify_all();
}

uint32_t Client::frames_out() const {
    std::lock_guard<std::mutex> held(lock_);
    return static_cast<uint32_t>(frames_.size());
}
Client::Counts Client::counts() const {
    std::lock_guard<std::mutex> held(lock_);
    return counts_;
}

void Client::haptic(const RcaxHapticEvent& event) {
    std::lock_guard<std::mutex> held(lock_);
    if (phase_ == Phase::Running) outside_.send(RCAX_MSG_HAPTIC_EVENT, &event, sizeof event);
}

void Client::running(bool running) {
    std::lock_guard<std::mutex> held(lock_);
    if (running_ == running) return;
    running_ = running;
    const RcaxSessionState state{running ? 1u : 0u, 0};
    if (phase_ == Phase::Running) outside_.send(RCAX_MSG_SESSION_STATE, &state, sizeof state);
}

void Client::bye() {
    std::lock_guard<std::mutex> held(lock_);
    if (phase_ != Phase::Disconnected) outside_.send(RCAX_MSG_BYE, nullptr, 0);
}

}  // namespace axrb::hle::rincast
