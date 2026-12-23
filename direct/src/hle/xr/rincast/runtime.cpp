// See runtime.h. What is where: client.h the connection's state, compositor.h
// the images and the GPU, actions.h the input, pacing.h the rhythm; this file
// is OpenXR's side of it: handles, session states, spaces and frames.

#include "runtime.h"

#include "../../../log.h"
#include "actions.h"
#include "clock.h"
#include "compositor.h"
#include "frame_plan.h"
#include "link.h"
#include "pacing.h"
#include "tracking.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <unknwn.h>
#define XR_USE_PLATFORM_WIN32 1
#else
#include <ctime>
#include <dlfcn.h>
#include <unistd.h>
#define XR_USE_TIMESPEC 1
#endif
#define XR_USE_GRAPHICS_API_VULKAN 1
#include <openxr/openxr_platform.h>
#include <openxr/openxr_reflection.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace axrb::hle::rincast {

namespace {

constexpr const char* kVersion = "1.0.0";
constexpr XrVersion kRuntimeVersion = XR_MAKE_VERSION(1, 0, 0);
constexpr XrSystemId kSystem = 1;
constexpr uint32_t kMaxLayers = 32;
constexpr uint32_t kMaxImageSize = 8192;
constexpr float kStandingHeight = 1.6f;  // until the head was seen
constexpr uint32_t kAllFlags = RCAX_POSE_ORIENTATION_VALID | RCAX_POSE_POSITION_VALID | RCAX_POSE_ORIENTATION_TRACKED | RCAX_POSE_POSITION_TRACKED |
                               RCAX_POSE_LINEAR_VELOCITY_VALID | RCAX_POSE_ANGULAR_VELOCITY_VALID;
#if defined(__APPLE__)
constexpr bool kApple = true;
#else
constexpr bool kApple = false;
#endif

void log_line(Level level, const std::string& text) {
    const LogLevel levels[] = {LogLevel::Error, LogLevel::Warn, LogLevel::Info, LogLevel::Debug};
    log_write(levels[static_cast<int>(level)], "rincast", "%s", text.c_str());
}

// --- objects -----------------------------------------------------------------------------

// Handles are the objects' addresses, valid as long as they are in here.
template <class T, class H>
class Handles {
public:
    H add(std::shared_ptr<T> object) {
        const H handle = reinterpret_cast<H>(object.get());
        all_[object.get()] = std::move(object);
        return handle;
    }
    std::shared_ptr<T> find(H handle) const {
        const auto it = all_.find(reinterpret_cast<const T*>(handle));
        return it == all_.end() ? nullptr : it->second;
    }
    std::shared_ptr<T> take(H handle) {
        const auto it = all_.find(reinterpret_cast<const T*>(handle));
        if (it == all_.end()) return nullptr;
        std::shared_ptr<T> out = std::move(it->second);
        all_.erase(it);
        return out;
    }
    void clear() { all_.clear(); }

private:
    std::unordered_map<const T*, std::shared_ptr<T>> all_;
};

struct Space {
    XrReferenceSpaceType type = XR_REFERENCE_SPACE_TYPE_STAGE;
    std::shared_ptr<Action> action;  // an action space if there is one
    XrPath subaction = XR_NULL_PATH;
    XrPosef offset = kIdentity;
};
struct HandTracker {
    int hand;
};

struct Session {
    std::unique_ptr<Compositor> compositor;  // goes after the chains
    Handles<Chain, XrSwapchain> chains;
    Handles<Space, XrSpace> spaces;
    Handles<HandTracker, XrHandTrackerEXT> trackers;

    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool running = false, exit_requested = false;
    // Where the last frames looked from: which sample and epoch their poses are of.
    struct Look {
        XrTime time;
        uint64_t sample;
        uint32_t epoch;
    };
    std::deque<Look> looks;
    std::set<std::string> said;

    // The frame loop. Its lock is held while nothing else is.
    std::mutex frame_lock;
    std::condition_variable frame_changed;
    bool waited = false, begun = false;
    Pacer pacer;

    ~Session() { chains.clear(); }
};

struct Instance {
    explicit Instance(const RcaxHello& hello)
        : surfaces(make_surface_export(log_line)), link(socket_path(), log_line), client(outside(), with_transfers(hello, *surfaces)), actions(paths) {
        created = now_ns();
        link.start(client);
    }
    ~Instance() { link.stop(); }

    static RcaxHello with_transfers(RcaxHello hello, const SurfaceExport& surfaces) {
        hello.transfers = surfaces.transfers();
        return hello;
    }
    Outside outside() {
        Outside o;
        o.send = [this](uint16_t type, const void* payload, uint32_t size) { link.send(type, payload, size); };
        o.send_ports = [this](const Surfaces& s, const std::string& service, const RcaxSurfaceTag& first) { return surfaces->send_ports(s, service, first); };
        o.configured = [this](const RcaxConfig& c) {
            const char* path = c.tracking_path[0] ? c.tracking_path : RCAX_DEFAULT_TRACKING_PATH;
            tracking.use_file(c.flags & RCAX_CONFIG_TRACKING_SHM ? path : "");
        };
        o.tracked = [this](const RcaxTrackingState& s) { tracking.add(s, now_ns()); };
        o.log = log_line;
        return o;
    }

    RcaxConfig config() const {
        RcaxConfig c{};
        if (!client.config(&c)) c = sensible(c);
        return c;
    }
    bool enabled(const char* extension) const { return extensions.count(extension) != 0; }

    std::unique_ptr<SurfaceExport> surfaces;
    Tracking tracking;
    Link link;
    Client client;
    int64_t created = 0;
    std::set<std::string> extensions;

    std::mutex lock;  // everything below, and the session's without a lock of its own
    Paths paths;
    Actions actions;
    Handles<ActionSet, XrActionSet> action_sets;
    Handles<Action, XrAction> all_actions;
    std::deque<XrEventDataBuffer> events;
    std::shared_ptr<Session> session;
    bool had_headset = false;
    PFN_vkGetInstanceProcAddr vk_gipa = nullptr;
    VkInstance vk_instance = VK_NULL_HANDLE;

    // What the application was told last of what the server changes.
    float refresh_rate = 0;
    bool epoch_known = false;
    uint32_t epoch = 0;
    // Where LOCAL is in the stage: at the head when the headset is put on, level.
    // The stage's middle is that of the user's room, which may be metres away.
    XrPosef local{{0, 0, 0, 1}, {0, kStandingHeight, 0}};
    int64_t local_since = 0;  // 0: no head was seen in this epoch
    bool local_final = false;
    uint64_t worn_on = 0;  // the connection that told that the headset is worn
};

std::mutex g_lock;
std::shared_ptr<Instance> g_instance;
PFN_vkGetInstanceProcAddr g_vulkan = nullptr;
std::function<void(const MirrorFrame&)> g_mirror;  // set once

std::shared_ptr<Instance> current() {
    std::lock_guard<std::mutex> held(g_lock);
    return g_instance;
}
std::shared_ptr<Instance> find(XrInstance handle) {
    std::shared_ptr<Instance> i = current();
    return i && reinterpret_cast<XrInstance>(i.get()) == handle ? i : nullptr;
}
// A session with its instance.
struct Live {
    std::shared_ptr<Instance> in;
    std::shared_ptr<Session> s;
    explicit operator bool() const { return s != nullptr; }
};
Live find(XrSession handle) {
    Live live{current(), nullptr};
    if (!live.in) return live;
    std::lock_guard<std::mutex> held(live.in->lock);
    if (live.in->session && reinterpret_cast<XrSession>(live.in->session.get()) == handle) live.s = live.in->session;
    return live;
}
// The live session, for handles that do not name theirs.
Live live_session() {
    Live live{current(), nullptr};
    if (!live.in) return live;
    std::lock_guard<std::mutex> held(live.in->lock);
    live.s = live.in->session;
    return live;
}

// Two-call idiom.
template <class T>
XrResult fill(uint32_t capacity, uint32_t* count, T* out, const std::vector<T>& values) {
    if (!count || (capacity && !out)) return XR_ERROR_VALIDATION_FAILURE;
    *count = static_cast<uint32_t>(values.size());
    if (!capacity) return XR_SUCCESS;
    if (capacity < values.size()) return XR_ERROR_SIZE_INSUFFICIENT;
    std::copy(values.begin(), values.end(), out);
    return XR_SUCCESS;
}
XrResult fill_text(uint32_t capacity, uint32_t* count, char* out, const std::string& text) {
    return fill(capacity, count, out, std::vector<char>(text.c_str(), text.c_str() + text.size() + 1));
}
template <size_t N>
void put_text(char (&out)[N], const char* text) {
    std::snprintf(out, N, "%s", text);
}
template <class T>
T* chained(void* next, XrStructureType type) {
    for (auto* s = static_cast<XrBaseOutStructure*>(next); s; s = s->next)
        if (s->type == type) return reinterpret_cast<T*>(s);
    return nullptr;
}
template <class T>
const T* chained(const void* next, XrStructureType type) {
    return chained<T>(const_cast<void*>(next), type);
}

XrPosef valid_pose(const XrPosef& p) { return {normalize(p.orientation), p.position}; }

// --- events and what they tell ---------------------------------------------------------------

template <class T>
void push(Instance& in, const T& event) {  // in.lock held
    static_assert(sizeof(T) <= sizeof(XrEventDataBuffer));
    XrEventDataBuffer buffer{};
    std::memcpy(&buffer, &event, sizeof event);
    in.events.push_back(buffer);
}

void set_state(Instance& in, Session& s, XrSessionState state) {  // in.lock held
    s.state = state;
    XrEventDataSessionStateChanged e{};
    e.type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
    e.session = reinterpret_cast<XrSession>(&s);
    e.state = state;
    e.time = now_ns();
    push(in, e);
    LOGD("rincast", "session state %d", static_cast<int>(state));
}

// Where the application's session belongs, seen from the server's side.
// in.lock held. `newest` null: nothing was tracked yet.
void follow_server(Instance& in, Session& s, const RcaxTrackingState* newest) {
    if (!s.running || s.state == XR_SESSION_STATE_STOPPING) return;
    XrSessionState wanted = XR_SESSION_STATE_FOCUSED;
    if (s.exit_requested) wanted = XR_SESSION_STATE_STOPPING;
    else if (!in.client.headset()) wanted = XR_SESSION_STATE_SYNCHRONIZED;
    else if (newest && in.worn_on == in.client.connections() && !(newest->flags & RCAX_TRACKING_USER_PRESENT)) wanted = XR_SESSION_STATE_VISIBLE;
    // One step at a time, as every runtime does it.
    const XrSessionState ladder[] = {XR_SESSION_STATE_READY, XR_SESSION_STATE_SYNCHRONIZED, XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_FOCUSED};
    const auto rung = [&](XrSessionState state) { return static_cast<int>(std::find(std::begin(ladder), std::end(ladder), state) - std::begin(ladder)); };
    const int to = wanted == XR_SESSION_STATE_STOPPING ? 1 : rung(wanted);
    for (int at = rung(s.state); at != to;) set_state(in, s, ladder[at += at < to ? 1 : -1]);
    if (wanted == XR_SESSION_STATE_STOPPING) set_state(in, s, XR_SESSION_STATE_STOPPING);
}

void space_changed(Instance& in, Session& s, XrReferenceSpaceType type, int64_t time) {
    XrEventDataReferenceSpaceChangePending e{};
    e.type = XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING;
    e.session = reinterpret_cast<XrSession>(&s);
    e.referenceSpaceType = type;
    e.changeTime = time;
    e.poseValid = XR_FALSE;  // the bridge does not say where the old space was
    e.poseInPreviousSpace = kIdentity;
    push(in, e);
}

// Looks at what the server says now and tells the application what changed.
// in.lock held.
void look_around(Instance& in) {
    const int64_t now = now_ns();
    RcaxTrackingState newest;
    const bool any = in.tracking.newest(&newest, nullptr, now);
    Session* s = in.session.get();
    if (any) {
        if (newest.flags & RCAX_TRACKING_USER_PRESENT) in.worn_on = in.client.connections();
        if (!in.epoch_known || newest.recenter_epoch != in.epoch) {
            const bool changed = in.epoch_known;
            in.epoch_known = true;
            in.epoch = newest.recenter_epoch;
            in.local_since = 0;
            in.local_final = false;
            if (changed && s)
                for (const XrReferenceSpaceType type : {XR_REFERENCE_SPACE_TYPE_LOCAL, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR, XR_REFERENCE_SPACE_TYPE_STAGE}) space_changed(in, *s, type, newest.sample_time_ns);
        }
        constexpr uint32_t kWhole = RCAX_POSE_POSITION_VALID | RCAX_POSE_ORIENTATION_VALID;
        if (!in.local_final && (newest.hmd.flags & kWhole) == kWhole) {
            if (!in.local_since) in.local_since = now;
            in.local = level(from_rcax(newest.hmd.pose));
            // On a head from now on. A server that does not say so is given a second.
            in.local_final = (newest.flags & RCAX_TRACKING_USER_PRESENT) || now - in.local_since > 1'000'000'000;
            // An application that runs already has used the spaces as they were.
            if (in.local_final && s && s->running)
                for (const XrReferenceSpaceType type : {XR_REFERENCE_SPACE_TYPE_LOCAL, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR}) space_changed(in, *s, type, newest.sample_time_ns);
        }
    }
    const float rate = in.config().refresh_rate;
    if (in.refresh_rate != rate) {
        if (in.refresh_rate != 0 && in.enabled(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)) {
            XrEventDataDisplayRefreshRateChangedFB e{};
            e.type = XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB;
            e.fromDisplayRefreshRate = in.refresh_rate;
            e.toDisplayRefreshRate = rate;
            push(in, e);
        }
        in.refresh_rate = rate;
    }
    if (s) follow_server(in, *s, any ? &newest : nullptr);
}

// --- instance ----------------------------------------------------------------------------------

struct Extension {
    const char* name;
    uint32_t version;
};
constexpr Extension kExtensions[] = {
    {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME, XR_KHR_vulkan_enable_SPEC_VERSION},
    {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_KHR_vulkan_enable2_SPEC_VERSION},
#if defined(_WIN32)
    // libopenxr.cpp makes the timespec one of this.
    {XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME, XR_KHR_win32_convert_performance_counter_time_SPEC_VERSION},
#else
    {XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME, XR_KHR_convert_timespec_time_SPEC_VERSION},
#endif
    {XR_KHR_LOCATE_SPACES_EXTENSION_NAME, XR_KHR_locate_spaces_SPEC_VERSION},
    {XR_KHR_VISIBILITY_MASK_EXTENSION_NAME, XR_KHR_visibility_mask_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME, XR_KHR_composition_layer_depth_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME, XR_KHR_composition_layer_cylinder_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_EQUIRECT_EXTENSION_NAME, XR_KHR_composition_layer_equirect_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME, XR_KHR_composition_layer_equirect2_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME, XR_KHR_composition_layer_color_scale_bias_SPEC_VERSION},
    {XR_FB_COMPOSITION_LAYER_ALPHA_BLEND_EXTENSION_NAME, XR_FB_composition_layer_alpha_blend_SPEC_VERSION},
    {XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME, XR_FB_composition_layer_image_layout_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_CUBE_EXTENSION_NAME, XR_KHR_composition_layer_cube_SPEC_VERSION},
    {XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME, XR_FB_display_refresh_rate_SPEC_VERSION},
    {XR_FB_COLOR_SPACE_EXTENSION_NAME, XR_FB_color_space_SPEC_VERSION},
    {XR_EXT_LOCAL_FLOOR_EXTENSION_NAME, XR_EXT_local_floor_SPEC_VERSION},
    {XR_EXT_HAND_TRACKING_EXTENSION_NAME, XR_EXT_hand_tracking_SPEC_VERSION},
    // Interaction profiles.
    {XR_BD_CONTROLLER_INTERACTION_EXTENSION_NAME, XR_BD_controller_interaction_SPEC_VERSION},
    {XR_FB_TOUCH_CONTROLLER_PRO_EXTENSION_NAME, XR_FB_touch_controller_pro_SPEC_VERSION},
    {XR_FB_TOUCH_CONTROLLER_PROXIMITY_EXTENSION_NAME, XR_FB_touch_controller_proximity_SPEC_VERSION},
    {XR_META_TOUCH_CONTROLLER_PLUS_EXTENSION_NAME, XR_META_touch_controller_plus_SPEC_VERSION},
};

XrResult XRAPI_CALL EnumerateInstanceExtensionProperties(const char* layer, uint32_t capacity, uint32_t* count, XrExtensionProperties* out) {
    if (layer) return XR_ERROR_API_LAYER_NOT_PRESENT;
    if (!count || (capacity && !out)) return XR_ERROR_VALIDATION_FAILURE;
    *count = static_cast<uint32_t>(std::size(kExtensions));
    if (!capacity) return XR_SUCCESS;
    if (capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
    for (uint32_t i = 0; i < *count; ++i) {
        put_text(out[i].extensionName, kExtensions[i].name);
        out[i].extensionVersion = kExtensions[i].version;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateApiLayerProperties(uint32_t, uint32_t* count, XrApiLayerProperties*) {
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    *count = 0;
    return XR_SUCCESS;
}

XrResult XRAPI_CALL CreateInstance(const XrInstanceCreateInfo* info, XrInstance* out) {
    if (!info || !out || info->type != XR_TYPE_INSTANCE_CREATE_INFO) return XR_ERROR_VALIDATION_FAILURE;
    const XrVersion version = info->applicationInfo.apiVersion;
    if (XR_VERSION_MAJOR(version) != 1 || XR_VERSION_MINOR(version) > 1) return XR_ERROR_API_VERSION_UNSUPPORTED;
    if (info->enabledApiLayerCount) return XR_ERROR_API_LAYER_NOT_PRESENT;
    std::set<std::string> enabled;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const char* name = info->enabledExtensionNames[i];
        if (std::none_of(std::begin(kExtensions), std::end(kExtensions), [&](const Extension& e) { return std::strcmp(e.name, name) == 0; })) {
            LOGE("rincast", "no extension %s", name);
            return XR_ERROR_EXTENSION_NOT_PRESENT;
        }
        enabled.insert(name);
    }
    std::lock_guard<std::mutex> held(g_lock);
    if (g_instance) return XR_ERROR_LIMIT_REACHED;
    RcaxHello hello{};
    hello.protocol_version = RCAX_VERSION;
#if defined(_WIN32)
    hello.pid = GetCurrentProcessId();
#else
    hello.pid = static_cast<uint32_t>(getpid());
#endif
    put_text(hello.client_name, "AXRB");
    put_text(hello.client_version, kVersion);
    std::snprintf(hello.application_name, sizeof hello.application_name, "%.*s", static_cast<int>(sizeof hello.application_name - 1), info->applicationInfo.applicationName);
    g_instance = std::make_shared<Instance>(hello);
    g_instance->extensions = std::move(enabled);
    *out = reinterpret_cast<XrInstance>(g_instance.get());
    return XR_SUCCESS;
}

void end_session(Instance& in, const std::shared_ptr<Session>& s) {  // no lock held
    {
        std::lock_guard<std::mutex> held(in.lock);
        if (in.session != s) return;
        in.session = nullptr;
        in.actions.detach();
        // Its events would name a later session at the same address.
        std::erase_if(in.events, [&](const XrEventDataBuffer& e) {
            const auto of = [&](XrSession session) { return session == reinterpret_cast<XrSession>(s.get()); };
            if (e.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) return of(reinterpret_cast<const XrEventDataSessionStateChanged&>(e).session);
            if (e.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) return of(reinterpret_cast<const XrEventDataInteractionProfileChanged&>(e).session);
            if (e.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) return of(reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(e).session);
            return false;
        });
        s->chains.clear();
    }
    in.client.running(false);
    s->compositor.reset();  // when the GPU has done the last frames
}

XrResult XRAPI_CALL DestroyInstance(XrInstance handle) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (const std::shared_ptr<Session> s = live_session().s) end_session(*in, s);
    {
        std::lock_guard<std::mutex> held(g_lock);
        g_instance = nullptr;
    }
    in->link.stop();
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetInstanceProperties(XrInstance handle, XrInstanceProperties* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->runtimeVersion = kRuntimeVersion;
    put_text(out->runtimeName, "AXRB for RinCast");
    return XR_SUCCESS;
}
XrResult XRAPI_CALL PollEvent(XrInstance handle, XrEventDataBuffer* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(in->lock);
    if (in->events.empty()) look_around(*in);
    if (in->events.empty()) return XR_EVENT_UNAVAILABLE;
    *out = in->events.front();
    in->events.pop_front();
    return XR_SUCCESS;
}
const char* name_of(XrResult value) {
    switch (value) {
#define X(name, number) \
    case name: return #name;
        XR_LIST_ENUM_XrResult(X)
#undef X
    default: return nullptr;
    }
}
const char* name_of(XrStructureType value) {
    switch (value) {
#define X(name, number) \
    case name: return #name;
        XR_LIST_ENUM_XrStructureType(X)
#undef X
    default: return nullptr;
    }
}
XrResult XRAPI_CALL ResultToString(XrInstance, XrResult value, char out[XR_MAX_RESULT_STRING_SIZE]) {
    if (const char* name = name_of(value)) std::snprintf(out, XR_MAX_RESULT_STRING_SIZE, "%.63s", name);
    else std::snprintf(out, XR_MAX_RESULT_STRING_SIZE, "XR_UNKNOWN_%s_%d", value < 0 ? "FAILURE" : "SUCCESS", static_cast<int>(value));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL StructureTypeToString(XrInstance, XrStructureType value, char out[XR_MAX_STRUCTURE_NAME_SIZE]) {
    if (const char* name = name_of(value)) std::snprintf(out, XR_MAX_STRUCTURE_NAME_SIZE, "%.63s", name);
    else std::snprintf(out, XR_MAX_STRUCTURE_NAME_SIZE, "XR_UNKNOWN_STRUCTURE_TYPE_%d", static_cast<int>(value));
    return XR_SUCCESS;
}

// --- the headset ---------------------------------------------------------------------------------

int64_t patience() {
    static const int64_t ns = [] {
        const char* v = std::getenv("AXRB_RINCAST_WAIT");
        const double seconds = v && *v ? std::atof(v) : 10.0;
        return static_cast<int64_t>(std::clamp(seconds, 0.0, 3600.0) * 1e9);
    }();
    return ns;
}

XrResult XRAPI_CALL GetSystem(XrInstance handle, const XrSystemGetInfo* info, XrSystemId* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (info->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) return XR_ERROR_FORM_FACTOR_UNSUPPORTED;
    // A server that is just being started, or its headset, is waited for: most
    // games ask once and give up. All calls together wait that long.
    const int64_t left = in->created + patience() - now_ns();
    bool there = in->client.headset();
    if (!there) {
        {
            std::lock_guard<std::mutex> held(in->lock);
            there = in->had_headset;  // it comes back
        }
        if (!there && left > 0) {
            LOGI("rincast", "waiting up to %.0f s for RinCast and a headset (%s)", static_cast<double>(left) / 1e9, socket_path().c_str());
            there = in->client.wait_for_headset(std::chrono::nanoseconds(left));
        }
    }
    if (!there) {
        LOGW("rincast", "%s", in->client.phase() == Phase::Running ? "RinCast has no headset" : "RinCast is not there");
        return XR_ERROR_FORM_FACTOR_UNAVAILABLE;
    }
    std::lock_guard<std::mutex> held(in->lock);
    in->had_headset = true;
    *out = kSystem;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetSystemProperties(XrInstance handle, XrSystemId system, XrSystemProperties* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (system != kSystem) return XR_ERROR_SYSTEM_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    const RcaxConfig config = in->config();
    out->systemId = kSystem;
    out->vendorId = config.headset_model >= RCAX_HEADSET_PICO_NEO3 ? 0x2d40 : 0x2833;
    put_text(out->systemName, config.headset_name[0] ? config.headset_name : "RinCast headset");
    out->graphicsProperties = {kMaxImageSize, kMaxImageSize, kMaxLayers};
    out->trackingProperties = {XR_TRUE, XR_TRUE};
    if (auto* hands = chained<XrSystemHandTrackingPropertiesEXT>(out->next, XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT))
        hands->supportsHandTracking = (config.flags & RCAX_CONFIG_HAND_TRACKING) != 0;
    if (auto* colors = chained<XrSystemColorSpacePropertiesFB>(out->next, XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB)) colors->colorSpace = XR_COLOR_SPACE_REC709_FB;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateEnvironmentBlendModes(XrInstance handle, XrSystemId, XrViewConfigurationType type, uint32_t capacity, uint32_t* count, XrEnvironmentBlendMode* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    if (type != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    return fill(capacity, count, out, {XR_ENVIRONMENT_BLEND_MODE_OPAQUE});
}
XrResult XRAPI_CALL EnumerateViewConfigurations(XrInstance handle, XrSystemId, uint32_t capacity, uint32_t* count, XrViewConfigurationType* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    return fill(capacity, count, out, {XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO});
}
XrResult XRAPI_CALL GetViewConfigurationProperties(XrInstance handle, XrSystemId, XrViewConfigurationType type, XrViewConfigurationProperties* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    if (type != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->viewConfigurationType = type;
    out->fovMutable = XR_TRUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateViewConfigurationViews(XrInstance handle, XrSystemId, XrViewConfigurationType type, uint32_t capacity, uint32_t* count,
                                                    XrViewConfigurationView* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (type != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    if (!count || (capacity && !out)) return XR_ERROR_VALIDATION_FAILURE;
    *count = 2;
    if (!capacity) return XR_SUCCESS;
    if (capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
    const RcaxConfig config = in->config();
    for (int eye = 0; eye < 2; ++eye) {
        out[eye].recommendedImageRectWidth = config.eye_width;
        out[eye].recommendedImageRectHeight = config.eye_height;
        out[eye].maxImageRectWidth = config.max_eye_width ? config.max_eye_width : std::max(kMaxImageSize, config.eye_width);
        out[eye].maxImageRectHeight = config.max_eye_height ? config.max_eye_height : std::max(kMaxImageSize, config.eye_height);
        out[eye].recommendedSwapchainSampleCount = 1;
        out[eye].maxSwapchainSampleCount = 1;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateDisplayRefreshRatesFB(XrSession handle, uint32_t capacity, uint32_t* count, float* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    return fill(capacity, count, out, {live.in->config().refresh_rate});  // the user chose it in RinCast
}
XrResult XRAPI_CALL GetDisplayRefreshRateFB(XrSession handle, float* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    *out = live.in->config().refresh_rate;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL RequestDisplayRefreshRateFB(XrSession handle, float rate) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    return rate == 0 || std::fabs(rate - live.in->config().refresh_rate) < 0.5f ? XR_SUCCESS : XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
}
XrResult XRAPI_CALL EnumerateColorSpacesFB(XrSession handle, uint32_t capacity, uint32_t* count, XrColorSpaceFB* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    return fill(capacity, count, out, {XR_COLOR_SPACE_UNMANAGED_FB, XR_COLOR_SPACE_REC709_FB, XR_COLOR_SPACE_RIFT_S_FB, XR_COLOR_SPACE_QUEST_FB, XR_COLOR_SPACE_P3_FB});
}
// The bridge has one: Rec. 709. Others differ by less than people notice.
XrResult XRAPI_CALL SetColorSpaceFB(XrSession handle, XrColorSpaceFB) { return find(handle) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID; }
XrResult XRAPI_CALL GetVisibilityMaskKHR(XrSession handle, XrViewConfigurationType, uint32_t view, XrVisibilityMaskTypeKHR, XrVisibilityMaskKHR* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    if (view > 1 || !out) return XR_ERROR_VALIDATION_FAILURE;
    out->vertexCountOutput = out->indexCountOutput = 0;  // all of it is encoded
    return XR_SUCCESS;
}

// --- time ------------------------------------------------------------------------------------------

#if defined(_WIN32)
int64_t counter_frequency() {
    static const int64_t f = [] {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        return static_cast<int64_t>(q.QuadPart);
    }();
    return f;
}
// Seconds and the rest apart: no product that can wrap. As now_ns() does it.
XrResult XRAPI_CALL ConvertWin32PerformanceCounterToTimeKHR(XrInstance, const LARGE_INTEGER* counter, XrTime* out) {
    if (!counter || !out) return XR_ERROR_VALIDATION_FAILURE;
    const int64_t f = counter_frequency();
    *out = counter->QuadPart / f * 1'000'000'000 + counter->QuadPart % f * 1'000'000'000 / f;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL ConvertTimeToWin32PerformanceCounterKHR(XrInstance, XrTime time, LARGE_INTEGER* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    if (time <= 0) return XR_ERROR_TIME_INVALID;
    const int64_t f = counter_frequency();
    out->QuadPart = time / 1'000'000'000 * f + (time % 1'000'000'000 * f + 500'000'000) / 1'000'000'000;
    return XR_SUCCESS;
}
#else
// The guest's CLOCK_MONOTONIC is this clock (platform/os.h: ticks_now), also on
// macOS, whose own CLOCK_MONOTONIC goes on while the Mac sleeps.
XrResult XRAPI_CALL ConvertTimespecTimeToTimeKHR(XrInstance, const struct timespec* spec, XrTime* out) {
    if (!spec || !out) return XR_ERROR_VALIDATION_FAILURE;
    *out = static_cast<XrTime>(spec->tv_sec) * 1'000'000'000 + spec->tv_nsec;
    return *out > 0 ? XR_SUCCESS : XR_ERROR_TIME_INVALID;
}
XrResult XRAPI_CALL ConvertTimeToTimespecTimeKHR(XrInstance, XrTime time, struct timespec* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    if (time <= 0) return XR_ERROR_TIME_INVALID;
    out->tv_sec = static_cast<time_t>(time / 1'000'000'000);
    out->tv_nsec = static_cast<long>(time % 1'000'000'000);
    return XR_SUCCESS;
}
#endif

// --- paths -------------------------------------------------------------------------------------------

XrResult XRAPI_CALL StringToPath(XrInstance handle, const char* text, XrPath* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(in->lock);
    return in->paths.from_string(text, out);
}
XrResult XRAPI_CALL PathToString(XrInstance handle, XrPath path, uint32_t capacity, uint32_t* count, char* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(in->lock);
    const std::string* text = in->paths.text(path);
    return text ? fill_text(capacity, count, out, *text) : XR_ERROR_PATH_INVALID;
}

// --- Vulkan --------------------------------------------------------------------------------------------

PFN_vkGetInstanceProcAddr system_vulkan() {
    static const PFN_vkGetInstanceProcAddr gipa = []() -> PFN_vkGetInstanceProcAddr {
#if defined(_WIN32)
        HMODULE m = LoadLibraryW(L"vulkan-1.dll");
        return m ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(m, "vkGetInstanceProcAddr")) : nullptr;
#else
        const char* const names[] = {
#if defined(__APPLE__)
            "libvulkan.dylib", "libvulkan.1.dylib", "@executable_path/libMoltenVK.dylib", "libMoltenVK.dylib",
            "/opt/homebrew/lib/libMoltenVK.dylib", "/usr/local/lib/libMoltenVK.dylib",
            "/opt/homebrew/lib/libvulkan.1.dylib", "/usr/local/lib/libvulkan.1.dylib",
#else
            "libvulkan.so.1", "libvulkan.so",
#endif
        };
        if (const char* named = std::getenv("AXRB_VULKAN_LIBRARY"); named && named[0])
            if (void* m = dlopen(named, RTLD_NOW | RTLD_LOCAL))
                if (void* f = dlsym(m, "vkGetInstanceProcAddr")) return reinterpret_cast<PFN_vkGetInstanceProcAddr>(f);
        for (const char* name : names)
            if (void* m = dlopen(name, RTLD_NOW | RTLD_LOCAL))
                if (void* f = dlsym(m, "vkGetInstanceProcAddr")) return reinterpret_cast<PFN_vkGetInstanceProcAddr>(f);
        return nullptr;
#endif
    }();
    return gipa;
}
PFN_vkGetInstanceProcAddr vulkan_of(Instance& in) {
    {
        std::lock_guard<std::mutex> held(in.lock);
        if (in.vk_gipa) return in.vk_gipa;
    }
    {
        std::lock_guard<std::mutex> held(g_lock);
        if (g_vulkan) return g_vulkan;
    }
    return system_vulkan();
}

bool device_has(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical, const char* extension) {
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gipa(instance, "vkEnumerateDeviceExtensionProperties"));
    uint32_t n = 0;
    if (!enumerate || enumerate(physical, nullptr, &n, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> all(n);
    if (enumerate(physical, nullptr, &n, all.data()) < VK_SUCCESS) return false;
    return std::any_of(all.begin(), all.end(), [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, extension) == 0; });
}
// What a device should have enabled that this runtime makes images on.
std::vector<const char*> wanted_device_extensions() {
    std::vector<const char*> out = surface_device_extensions();
    // A device that is not quite Vulkan (MoltenVK) wants to hear that this is known.
    if constexpr (kApple) out.push_back("VK_KHR_portability_subset");
    return out;
}

XrResult XRAPI_CALL GetVulkanGraphicsRequirements2KHR(XrInstance handle, XrSystemId system, XrGraphicsRequirementsVulkanKHR* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    if (system != kSystem) return XR_ERROR_SYSTEM_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->minApiVersionSupported = XR_MAKE_VERSION(1, 0, 0);
    out->maxApiVersionSupported = XR_MAKE_VERSION(1, 4, 0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetVulkanInstanceExtensionsKHR(XrInstance handle, XrSystemId, uint32_t capacity, uint32_t* count, char* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    return fill_text(capacity, count, out, "");
}
XrResult XRAPI_CALL GetVulkanDeviceExtensionsKHR(XrInstance handle, XrSystemId, uint32_t capacity, uint32_t* count, char* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    std::string names;  // MoltenVK has them all
    for (const char* name : wanted_device_extensions()) names += (names.empty() ? "" : " ") + std::string(name);
    return fill_text(capacity, count, out, names);
}
XrResult XRAPI_CALL GetVulkanGraphicsDeviceKHR(XrInstance handle, XrSystemId system, VkInstance instance, VkPhysicalDevice* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (system != kSystem) return XR_ERROR_SYSTEM_INVALID;
    const PFN_vkGetInstanceProcAddr gipa = vulkan_of(*in);
    if (!gipa || !instance || !out) return gipa ? XR_ERROR_VALIDATION_FAILURE : XR_ERROR_RUNTIME_FAILURE;
    {
        std::lock_guard<std::mutex> held(in->lock);
        in->vk_instance = instance;
    }
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    uint32_t n = 0;
    if (!enumerate || !properties || enumerate(instance, &n, nullptr) < VK_SUCCESS || !n) return XR_ERROR_RUNTIME_FAILURE;
    std::vector<VkPhysicalDevice> devices(n);
    if (enumerate(instance, &n, devices.data()) < VK_SUCCESS || !n) return XR_ERROR_RUNTIME_FAILURE;
    *out = devices[0];
    for (uint32_t i = 0; i < n; ++i) {  // a discrete GPU when there are several
        VkPhysicalDeviceProperties p{};
        properties(devices[i], &p);
        if (p.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) continue;
        *out = devices[i];
        break;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetVulkanGraphicsDevice2KHR(XrInstance handle, const XrVulkanGraphicsDeviceGetInfoKHR* info, VkPhysicalDevice* out) {
    if (!info) return XR_ERROR_VALIDATION_FAILURE;
    return GetVulkanGraphicsDeviceKHR(handle, info->systemId, info->vulkanInstance, out);
}

// `wanted` behind the names the application has, without those it has already.
std::vector<const char*> joined(const char* const* names, uint32_t count, const std::vector<const char*>& wanted) {
    std::vector<const char*> out(names, names + count);
    for (const char* w : wanted)
        if (std::none_of(out.begin(), out.end(), [&](const char* n) { return std::strcmp(n, w) == 0; })) out.push_back(w);
    return out;
}
XrResult XRAPI_CALL CreateVulkanInstanceKHR(XrInstance handle, const XrVulkanInstanceCreateInfoKHR* info, VkInstance* out, VkResult* result) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out || !result || !info->pfnGetInstanceProcAddr || !info->vulkanCreateInfo) return XR_ERROR_VALIDATION_FAILURE;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(info->pfnGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!create) return XR_ERROR_RUNTIME_FAILURE;
    VkInstanceCreateInfo with = *info->vulkanCreateInfo;
    std::vector<const char*> names(with.ppEnabledExtensionNames, with.ppEnabledExtensionNames + with.enabledExtensionCount);
    if constexpr (kApple) {
        // Behind the Vulkan loader MoltenVK is not listed without this.
        constexpr const char* portability = "VK_KHR_portability_enumeration";
        const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(info->pfnGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
        uint32_t n = 0;
        if (enumerate && enumerate(nullptr, &n, nullptr) >= VK_SUCCESS) {
            std::vector<VkExtensionProperties> all(n);
            enumerate(nullptr, &n, all.data());
            if (std::any_of(all.begin(), all.end(), [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, portability) == 0; })) {
                names = joined(names.data(), static_cast<uint32_t>(names.size()), {portability});
                with.flags |= 0x00000001;  // VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR
            }
        }
    }
    with.enabledExtensionCount = static_cast<uint32_t>(names.size());
    with.ppEnabledExtensionNames = names.data();
    *result = create(&with, info->vulkanAllocator, out);
    if (*result == VK_SUCCESS) {
        std::lock_guard<std::mutex> held(in->lock);
        in->vk_gipa = info->pfnGetInstanceProcAddr;
        in->vk_instance = *out;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL CreateVulkanDeviceKHR(XrInstance handle, const XrVulkanDeviceCreateInfoKHR* info, VkDevice* out, VkResult* result) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out || !result || !info->pfnGetInstanceProcAddr || !info->vulkanCreateInfo) return XR_ERROR_VALIDATION_FAILURE;
    VkInstance instance;
    {
        std::lock_guard<std::mutex> held(in->lock);
        instance = in->vk_instance;
    }
    const PFN_vkGetInstanceProcAddr gipa = info->pfnGetInstanceProcAddr;
    const auto create = instance ? reinterpret_cast<PFN_vkCreateDevice>(gipa(instance, "vkCreateDevice")) : nullptr;
    if (!create) return XR_ERROR_RUNTIME_FAILURE;  // xrGetVulkanGraphicsDevice2KHR comes first
    std::vector<const char*> wanted;
    for (const char* name : wanted_device_extensions())
        if (device_has(gipa, instance, info->vulkanPhysicalDevice, name)) wanted.push_back(name);
    VkDeviceCreateInfo with = *info->vulkanCreateInfo;
    const std::vector<const char*> names = joined(with.ppEnabledExtensionNames, with.enabledExtensionCount, wanted);
    with.enabledExtensionCount = static_cast<uint32_t>(names.size());
    with.ppEnabledExtensionNames = names.data();
    *result = create(info->vulkanPhysicalDevice, &with, info->vulkanAllocator, out);
    if (*result == VK_SUCCESS) {
        std::lock_guard<std::mutex> held(in->lock);
        in->vk_gipa = gipa;
    }
    return XR_SUCCESS;
}

// --- session -------------------------------------------------------------------------------------------

XrResult XRAPI_CALL CreateSession(XrInstance handle, const XrSessionCreateInfo* info, XrSession* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (info->systemId != kSystem) return XR_ERROR_SYSTEM_INVALID;
    const auto* binding = chained<XrGraphicsBindingVulkanKHR>(info->next, XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR);
    if (!binding || !binding->instance || !binding->physicalDevice || !binding->device) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    {
        std::lock_guard<std::mutex> held(in->lock);
        if (in->session) return XR_ERROR_LIMIT_REACHED;
    }
    auto s = std::make_shared<Session>();
    Vulkan vk;
    vk.instance = binding->instance;
    vk.physical = binding->physicalDevice;
    vk.device = binding->device;
    vk.family = binding->queueFamilyIndex;
    s->compositor = Compositor::make(vulkan_of(*in), vk, binding->queueIndex, in->client, *in->surfaces, log_line);
    if (!s->compositor) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    s->compositor->set_mirror(g_mirror);
    std::lock_guard<std::mutex> held(in->lock);
    if (in->session) return XR_ERROR_LIMIT_REACHED;
    in->session = s;
    *out = reinterpret_cast<XrSession>(s.get());
    set_state(*in, *s, XR_SESSION_STATE_IDLE);
    set_state(*in, *s, XR_SESSION_STATE_READY);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroySession(XrSession handle) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    end_session(*live.in, live.s);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL BeginSession(XrSession handle, const XrSessionBeginInfo* info) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info) return XR_ERROR_VALIDATION_FAILURE;
    if (info->primaryViewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    {
        std::lock_guard<std::mutex> held(live.in->lock);
        if (live.s->running) return XR_ERROR_SESSION_RUNNING;
        if (live.s->state != XR_SESSION_STATE_READY) return XR_ERROR_SESSION_NOT_READY;
        live.s->running = true;
        look_around(*live.in);
    }
    live.in->client.running(true);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EndSession(XrSession handle) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    {
        std::lock_guard<std::mutex> held(live.in->lock);
        if (!live.s->running) return XR_ERROR_SESSION_NOT_RUNNING;
        if (live.s->state != XR_SESSION_STATE_STOPPING) return XR_ERROR_SESSION_NOT_STOPPING;
        live.s->running = false;
        set_state(*live.in, *live.s, XR_SESSION_STATE_IDLE);
        set_state(*live.in, *live.s, XR_SESSION_STATE_EXITING);
    }
    {
        std::lock_guard<std::mutex> held(live.s->frame_lock);
        live.s->waited = live.s->begun = false;
    }
    live.s->frame_changed.notify_all();
    live.in->client.running(false);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL RequestExitSession(XrSession handle) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(live.in->lock);
    if (!live.s->running) return XR_ERROR_SESSION_NOT_RUNNING;
    live.s->exit_requested = true;
    look_around(*live.in);
    return XR_SUCCESS;
}

// --- spaces ----------------------------------------------------------------------------------------------

Motion fixed(const XrPosef& pose) {
    Motion m;
    m.pose = pose;
    m.flags = kAllFlags;
    return m;
}

// A space in the stage. in.lock held. `head`: where VIEW is, if that is given.
Motion locate(Instance& in, const Session& s, const Space& space, int64_t time, int64_t now, const XrPosef* head) {
    Motion m;
    if (space.action) {
        PoseSource source;
        // Without focus there is no input, as with every other action.
        if (s.state != XR_SESSION_STATE_FOCUSED || in.actions.pose_source(*space.action, space.subaction, &source) != XR_SUCCESS || source.hand < 0) return {};
        const Device devices[2][2] = {{Device::LeftGrip, Device::LeftAim}, {Device::RightGrip, Device::RightAim}};
        m = in.tracking.at(devices[source.hand][source.aim], time, now);
    } else {
        switch (space.type) {
        case XR_REFERENCE_SPACE_TYPE_VIEW: m = head ? fixed(*head) : in.tracking.at(Device::Head, time, now); break;
        case XR_REFERENCE_SPACE_TYPE_LOCAL: m = fixed(in.local); break;
        case XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR: m = fixed({in.local.orientation, {in.local.position.x, 0, in.local.position.z}}); break;
        default: m = fixed(kIdentity); break;  // STAGE
        }
    }
    return attached(m, space.offset);
}

XrResult XRAPI_CALL EnumerateReferenceSpaces(XrSession handle, uint32_t capacity, uint32_t* count, XrReferenceSpaceType* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    return fill(capacity, count, out, {XR_REFERENCE_SPACE_TYPE_VIEW, XR_REFERENCE_SPACE_TYPE_LOCAL, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR, XR_REFERENCE_SPACE_TYPE_STAGE});
}
XrResult XRAPI_CALL CreateReferenceSpace(XrSession handle, const XrReferenceSpaceCreateInfo* info, XrSpace* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    switch (info->referenceSpaceType) {
    case XR_REFERENCE_SPACE_TYPE_VIEW:
    case XR_REFERENCE_SPACE_TYPE_LOCAL:
    case XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR:
    case XR_REFERENCE_SPACE_TYPE_STAGE: break;
    default: return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
    }
    auto space = std::make_shared<Space>();
    space->type = info->referenceSpaceType;
    space->offset = valid_pose(info->poseInReferenceSpace);
    std::lock_guard<std::mutex> held(live.in->lock);
    *out = live.s->spaces.add(std::move(space));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetReferenceSpaceBoundsRect(XrSession handle, XrReferenceSpaceType, XrExtent2Df* out) {
    if (!find(handle)) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    *out = {0, 0};
    return XR_SPACE_BOUNDS_UNAVAILABLE;
}
XrResult XRAPI_CALL CreateActionSpace(XrSession handle, const XrActionSpaceCreateInfo* info, XrSpace* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(live.in->lock);
    auto space = std::make_shared<Space>();
    space->action = live.in->all_actions.find(info->action);
    if (!space->action) return XR_ERROR_HANDLE_INVALID;
    if (space->action->type != XR_ACTION_TYPE_POSE_INPUT) return XR_ERROR_ACTION_TYPE_MISMATCH;
    space->subaction = info->subactionPath;
    space->offset = valid_pose(info->poseInActionSpace);
    *out = live.s->spaces.add(std::move(space));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroySpace(XrSpace handle) {
    const Live live = live_session();
    if (!live) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(live.in->lock);
    return live.s->spaces.take(handle) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID;
}

static_assert(XR_SPACE_LOCATION_ORIENTATION_VALID_BIT == RCAX_POSE_ORIENTATION_VALID && XR_SPACE_LOCATION_POSITION_VALID_BIT == RCAX_POSE_POSITION_VALID &&
              XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT == RCAX_POSE_ORIENTATION_TRACKED && XR_SPACE_LOCATION_POSITION_TRACKED_BIT == RCAX_POSE_POSITION_TRACKED);
XrSpaceLocationFlags location_flags(const Motion& m) {
    // "Tracked" without "valid" is nothing OpenXR knows.
    const uint32_t valid = m.flags & (RCAX_POSE_ORIENTATION_VALID | RCAX_POSE_POSITION_VALID);
    return valid | (m.flags & valid << 2);
}
XrSpaceVelocityFlags velocity_flags(const Motion& m) {
    return (m.flags & RCAX_POSE_LINEAR_VELOCITY_VALID ? XR_SPACE_VELOCITY_LINEAR_VALID_BIT : 0) | (m.flags & RCAX_POSE_ANGULAR_VELOCITY_VALID ? XR_SPACE_VELOCITY_ANGULAR_VALID_BIT : 0);
}

XrResult XRAPI_CALL LocateSpace(XrSpace handle, XrSpace base, XrTime time, XrSpaceLocation* out) {
    const Live live = live_session();
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    if (time <= 0) return XR_ERROR_TIME_INVALID;
    std::lock_guard<std::mutex> held(live.in->lock);
    const std::shared_ptr<Space> a = live.s->spaces.find(handle), b = live.s->spaces.find(base);
    if (!a || !b) return XR_ERROR_HANDLE_INVALID;
    const int64_t now = now_ns();
    const Motion m = relative(locate(*live.in, *live.s, *b, time, now, nullptr), locate(*live.in, *live.s, *a, time, now, nullptr));
    out->locationFlags = location_flags(m);
    out->pose = m.pose;
    if (auto* v = chained<XrSpaceVelocity>(out->next, XR_TYPE_SPACE_VELOCITY)) {
        v->velocityFlags = velocity_flags(m);
        v->linearVelocity = m.linear;
        v->angularVelocity = m.angular;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL LocateSpaces(XrSession handle, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out || !info->spaces || !out->locations || !info->spaceCount || out->locationCount != info->spaceCount) return XR_ERROR_VALIDATION_FAILURE;
    if (info->time <= 0) return XR_ERROR_TIME_INVALID;
    auto* velocities = chained<XrSpaceVelocities>(out->next, XR_TYPE_SPACE_VELOCITIES);
    if (velocities && (!velocities->velocities || velocities->velocityCount != info->spaceCount)) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(live.in->lock);
    const std::shared_ptr<Space> base = live.s->spaces.find(info->baseSpace);
    if (!base) return XR_ERROR_HANDLE_INVALID;
    const int64_t now = now_ns();
    const Motion b = locate(*live.in, *live.s, *base, info->time, now, nullptr);
    for (uint32_t i = 0; i < info->spaceCount; ++i) {
        const std::shared_ptr<Space> space = live.s->spaces.find(info->spaces[i]);
        if (!space) return XR_ERROR_HANDLE_INVALID;
        const Motion m = relative(b, locate(*live.in, *live.s, *space, info->time, now, nullptr));
        out->locations[i] = {location_flags(m), m.pose};
        if (velocities) velocities->velocities[i] = {velocity_flags(m), m.linear, m.angular};
    }
    return XR_SUCCESS;
}

// Each eye in the head, with the distance the user has set.
void eyes_in_head(const RcaxConfig& config, float ipd, XrPosef (&out)[2]) {
    for (int eye = 0; eye < 2; ++eye) out[eye] = from_rcax(config.eye_in_head[eye]);
    if (!(ipd > 0.03f && ipd < 0.1f)) return;
    const float middle = (out[0].position.x + out[1].position.x) / 2;
    out[0].position.x = middle - ipd / 2;
    out[1].position.x = middle + ipd / 2;
}
// The eyes in the stage at `time`. in.lock held.
Motion eyes_at(Instance& in, const RcaxConfig& config, int64_t time, int64_t now, XrPosef (&eyes)[2], XrPosef (&in_head)[2], RcaxTrackingState* sample) {
    RcaxTrackingState newest{};
    in.tracking.newest(&newest, nullptr, now);
    eyes_in_head(config, newest.ipd, in_head);
    Motion head = in.tracking.at(Device::Head, time, now);
    if (!(head.flags & RCAX_POSE_POSITION_VALID)) head.pose.position = in.local.position;
    for (int eye = 0; eye < 2; ++eye) eyes[eye] = compose(head.pose, in_head[eye]);
    if (sample) *sample = newest;
    return head;
}

XrResult XRAPI_CALL LocateViews(XrSession handle, const XrViewLocateInfo* info, XrViewState* state, uint32_t capacity, uint32_t* count, XrView* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !state || !count || (capacity && !out)) return XR_ERROR_VALIDATION_FAILURE;
    if (info->viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    if (info->displayTime <= 0) return XR_ERROR_TIME_INVALID;
    if (capacity && capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
    *count = 2;
    const RcaxConfig config = live.in->config();
    const int64_t now = now_ns();
    std::lock_guard<std::mutex> held(live.in->lock);
    const std::shared_ptr<Space> space = live.s->spaces.find(info->space);
    if (!space) return XR_ERROR_HANDLE_INVALID;
    XrPosef eyes[2], in_head[2];
    RcaxTrackingState sample;
    const Motion head = eyes_at(*live.in, config, info->displayTime, now, eyes, in_head, &sample);
    const Motion base = locate(*live.in, *live.s, *space, info->displayTime, now, &head.pose);
    state->viewStateFlags = location_flags(relative(base, head));
    if (!capacity) return XR_SUCCESS;
    const XrPosef to_base = inverse(base.pose);
    for (int eye = 0; eye < 2; ++eye) {
        out[eye].pose = compose(to_base, eyes[eye]);
        out[eye].fov = from_rcax(config.fov[eye]);
    }
    auto& looks = live.s->looks;
    std::erase_if(looks, [&](const Session::Look& l) { return l.time == info->displayTime; });
    looks.push_back({info->displayTime, sample.sample_id, sample.recenter_epoch});
    if (looks.size() > 8) looks.pop_front();
    return XR_SUCCESS;
}

// --- frames ------------------------------------------------------------------------------------------------

XrResult XRAPI_CALL WaitFrame(XrSession handle, const XrFrameWaitInfo*, XrFrameState* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    Instance& in = *live.in;
    Session& s = *live.s;
    bool shown;
    {
        std::lock_guard<std::mutex> held(in.lock);
        if (!s.running) return XR_ERROR_SESSION_NOT_RUNNING;
        look_around(in);
        shown = s.state == XR_SESSION_STATE_VISIBLE || s.state == XR_SESSION_STATE_FOCUSED;
    }
    {
        // The last frame has to begin first. An application that never begins it is not waited for.
        std::unique_lock<std::mutex> held(s.frame_lock);
        s.frame_changed.wait_for(held, std::chrono::milliseconds(500), [&] { return !s.waited; });
    }
    // One frame may still be on the GPU while the next is made.
    s.compositor->wait_behind(1, std::chrono::milliseconds(200));
    const int64_t now = now_ns();
    RcaxTrackingState newest;
    int64_t seen = 0, display = 0;
    int64_t period = static_cast<int64_t>(1e9 / static_cast<double>(in.config().refresh_rate));
    // The server's rhythm as long as it beats.
    if (shown && in.tracking.newest(&newest, &seen, now) && now - seen < 200'000'000) {
        if (newest.display_period_ns > 2'000'000 && newest.display_period_ns < 100'000'000) period = newest.display_period_ns;
        display = newest.predicted_display_time_ns;
    }
    Pacer::Frame frame;
    {
        std::lock_guard<std::mutex> held(s.frame_lock);
        frame = s.pacer.next(now, period, display, seen);
        s.waited = true;
    }
    sleep_until_ns(frame.due);
    out->predictedDisplayTime = frame.display;
    out->predictedDisplayPeriod = frame.period;
    out->shouldRender = shown;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL BeginFrame(XrSession handle, const XrFrameBeginInfo*) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    bool discarded;
    {
        std::lock_guard<std::mutex> held(live.s->frame_lock);
        if (!live.s->waited) return XR_ERROR_CALL_ORDER_INVALID;
        live.s->waited = false;
        discarded = live.s->begun;
        live.s->begun = true;
    }
    live.s->frame_changed.notify_all();
    return discarded ? XR_FRAME_DISCARDED : XR_SUCCESS;
}
XrResult XRAPI_CALL EndFrame(XrSession handle, const XrFrameEndInfo* info) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || (info->layerCount && !info->layers)) return XR_ERROR_VALIDATION_FAILURE;
    Instance& in = *live.in;
    Session& s = *live.s;
    {
        std::lock_guard<std::mutex> held(s.frame_lock);
        if (!s.begun) return XR_ERROR_CALL_ORDER_INVALID;
        s.begun = false;
    }
    if (info->displayTime <= 0) return XR_ERROR_TIME_INVALID;
    if (info->environmentBlendMode != XR_ENVIRONMENT_BLEND_MODE_OPAQUE) return XR_ERROR_ENVIRONMENT_BLEND_MODE_UNSUPPORTED;
    if (info->layerCount > kMaxLayers) return XR_ERROR_LAYER_LIMIT_EXCEEDED;
    const int64_t now = now_ns();
    std::unordered_map<XrSwapchain, std::shared_ptr<Chain>> used;
    RcaxFrameSubmit frame{};
    FrameInput input;
    Plan plan;
    {
        std::lock_guard<std::mutex> held(in.lock);
        if (!s.running) return XR_ERROR_SESSION_NOT_RUNNING;
        if (s.state != XR_SESSION_STATE_VISIBLE && s.state != XR_SESSION_STATE_FOCUSED) return XR_SUCCESS;  // nobody would see it
        input.layers = info->layers;
        input.count = info->layerCount;
        input.config = in.config();
        input.max_size = s.compositor->max_size();
        RcaxTrackingState sample;
        XrPosef eyes[2];
        eyes_at(in, input.config, info->displayTime, now, eyes, input.eye_in_head, &sample);
        for (int eye = 0; eye < 2; ++eye) {
            input.predicted[eye].pose = eyes[eye];
            input.predicted[eye].fov = from_rcax(input.config.fov[eye]);
        }
        input.chain = [&](XrSwapchain chain) -> const ChainView* {
            const auto it = used.find(chain);
            if (it != used.end()) return it->second.get();
            std::shared_ptr<Chain> found = s.chains.find(chain);
            if (!found) return nullptr;
            s.compositor->look_at(*found);
            return (used[chain] = std::move(found)).get();
        };
        input.space = [&](XrSpace space, const XrPosef* head, XrPosef* out) {
            const std::shared_ptr<Space> found = s.spaces.find(space);
            if (!found) return false;
            const Motion m = locate(in, s, *found, info->displayTime, now, head);
            *out = m.pose;
            return (m.flags & RCAX_POSE_ORIENTATION_VALID) != 0;
        };
        plan = plan_frame(input);
        for (const std::string& note : plan.notes)
            if (s.said.insert(note).second) LOGW("rincast", "not shown: %s", note.c_str());
        frame.tracking_sample_id = sample.sample_id;
        frame.recenter_epoch = sample.recenter_epoch;
        for (const Session::Look& look : s.looks)
            if (look.time == info->displayTime) frame.tracking_sample_id = look.sample, frame.recenter_epoch = look.epoch;
    }
    frame.predicted_display_time_ns = info->displayTime;
    frame.head = to_rcax(plan.head);
    std::vector<std::shared_ptr<Chain>> chains;
    for (auto& [name, chain] : used) chains.push_back(std::move(chain));
    s.compositor->present(plan, frame, input.config, std::move(chains));
    return XR_SUCCESS;
}

// --- swapchains -----------------------------------------------------------------------------------------------

XrResult XRAPI_CALL EnumerateSwapchainFormats(XrSession handle, uint32_t capacity, uint32_t* count, int64_t* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    return fill(capacity, count, out, live.s->compositor->formats());
}
XrResult XRAPI_CALL CreateSwapchain(XrSession handle, const XrSwapchainCreateInfo* info, XrSwapchain* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    std::shared_ptr<Chain> chain;
    const XrResult r = live.s->compositor->create_chain(*info, live.in->config(), &chain);
    if (r != XR_SUCCESS) return r;
    LOGD("rincast", "swapchain %ux%u, format %lld, %u layers, %zu images%s", chain->width, chain->height, static_cast<long long>(chain->format), chain->layers,
         chain->images.size(), chain->id ? ", shared" : "");
    std::lock_guard<std::mutex> held(live.in->lock);
    *out = live.s->chains.add(std::move(chain));
    return XR_SUCCESS;
}
struct LiveChain {
    Live live;
    std::shared_ptr<Chain> chain;
};
LiveChain find(XrSwapchain handle) {
    LiveChain out{live_session(), nullptr};
    if (!out.live) return out;
    std::lock_guard<std::mutex> held(out.live.in->lock);
    out.chain = out.live.s->chains.find(handle);
    return out;
}
XrResult XRAPI_CALL DestroySwapchain(XrSwapchain handle) {
    const Live live = live_session();
    if (!live) return XR_ERROR_HANDLE_INVALID;
    std::shared_ptr<Chain> gone;
    {
        std::lock_guard<std::mutex> held(live.in->lock);
        gone = live.s->chains.take(handle);
    }
    if (!gone) return XR_ERROR_HANDLE_INVALID;
    live.s->compositor->retire(std::move(gone));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateSwapchainImages(XrSwapchain handle, uint32_t capacity, uint32_t* count, XrSwapchainImageBaseHeader* out) {
    const LiveChain c = find(handle);
    if (!c.chain) return XR_ERROR_HANDLE_INVALID;
    if (!count || (capacity && !out)) return XR_ERROR_VALIDATION_FAILURE;
    *count = static_cast<uint32_t>(c.chain->images.size());
    if (!capacity) return XR_SUCCESS;
    if (capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
    auto* images = reinterpret_cast<XrSwapchainImageVulkanKHR*>(out);
    for (uint32_t i = 0; i < *count; ++i) images[i].image = c.chain->images[i].shared.image;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL AcquireSwapchainImage(XrSwapchain handle, const XrSwapchainImageAcquireInfo*, uint32_t* index) {
    const LiveChain c = find(handle);
    if (!c.chain) return XR_ERROR_HANDLE_INVALID;
    return index ? c.live.s->compositor->acquire(*c.chain, index) : XR_ERROR_VALIDATION_FAILURE;
}
XrResult XRAPI_CALL WaitSwapchainImage(XrSwapchain handle, const XrSwapchainImageWaitInfo* info) {
    const LiveChain c = find(handle);
    if (!c.chain) return XR_ERROR_HANDLE_INVALID;
    return info ? c.live.s->compositor->wait(*c.chain, info->timeout) : XR_ERROR_VALIDATION_FAILURE;
}
XrResult XRAPI_CALL ReleaseSwapchainImage(XrSwapchain handle, const XrSwapchainImageReleaseInfo*) {
    const LiveChain c = find(handle);
    if (!c.chain) return XR_ERROR_HANDLE_INVALID;
    return c.live.s->compositor->release(*c.chain);
}

// --- input -----------------------------------------------------------------------------------------------------

XrResult XRAPI_CALL CreateActionSet(XrInstance handle, const XrActionSetCreateInfo* info, XrActionSet* out) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (!info->actionSetName[0]) return XR_ERROR_NAME_INVALID;
    if (!info->localizedActionSetName[0]) return XR_ERROR_LOCALIZED_NAME_INVALID;
    auto set = std::make_shared<ActionSet>();
    set->name = info->actionSetName;
    set->priority = info->priority;
    std::lock_guard<std::mutex> held(in->lock);
    *out = in->action_sets.add(std::move(set));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroyActionSet(XrActionSet handle) {
    const std::shared_ptr<Instance> in = current();
    if (!in) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(in->lock);
    const std::shared_ptr<ActionSet> set = in->action_sets.take(handle);
    if (!set) return XR_ERROR_HANDLE_INVALID;
    for (const auto& action : set->actions) {
        in->all_actions.take(reinterpret_cast<XrAction>(action.get()));
        action->set = nullptr;  // spaces may still hold it
    }
    set->actions.clear();
    return XR_SUCCESS;
}
XrResult XRAPI_CALL CreateAction(XrActionSet handle, const XrActionCreateInfo* info, XrAction* out) {
    const std::shared_ptr<Instance> in = current();
    if (!in) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(in->lock);
    const std::shared_ptr<ActionSet> set = in->action_sets.find(handle);
    if (!set) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out || (info->countSubactionPaths && !info->subactionPaths)) return XR_ERROR_VALIDATION_FAILURE;
    if (set->attached) return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
    if (!info->actionName[0]) return XR_ERROR_NAME_INVALID;
    if (!info->localizedActionName[0]) return XR_ERROR_LOCALIZED_NAME_INVALID;
    auto action = std::make_shared<Action>();
    action->type = info->actionType;
    action->name = info->actionName;
    action->set = set.get();
    for (uint32_t i = 0; i < info->countSubactionPaths; ++i) {
        const std::string* text = in->paths.text(info->subactionPaths[i]);
        if (!text) return XR_ERROR_PATH_INVALID;
        if (text->rfind("/user/", 0) != 0) return XR_ERROR_PATH_UNSUPPORTED;
        action->subaction_paths.push_back(info->subactionPaths[i]);
    }
    set->actions.push_back(action);
    *out = in->all_actions.add(std::move(action));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroyAction(XrAction handle) {
    const std::shared_ptr<Instance> in = current();
    if (!in) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(in->lock);
    const std::shared_ptr<Action> action = in->all_actions.take(handle);
    if (!action) return XR_ERROR_HANDLE_INVALID;
    if (action->set) std::erase(action->set->actions, action);
    action->set = nullptr;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL SuggestInteractionProfileBindings(XrInstance handle, const XrInteractionProfileSuggestedBinding* info) {
    const std::shared_ptr<Instance> in = find(handle);
    if (!in) return XR_ERROR_HANDLE_INVALID;
    if (!info || !info->suggestedBindings) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(in->lock);
    for (uint32_t i = 0; i < info->countSuggestedBindings; ++i)
        if (!in->all_actions.find(info->suggestedBindings[i].action)) return XR_ERROR_HANDLE_INVALID;
    return in->actions.suggest(info->interactionProfile, info->suggestedBindings, info->countSuggestedBindings);
}
XrResult XRAPI_CALL AttachSessionActionSets(XrSession handle, const XrSessionActionSetsAttachInfo* info) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !info->countActionSets || !info->actionSets) return XR_ERROR_VALIDATION_FAILURE;
    const uint32_t model = live.in->config().headset_model;
    std::lock_guard<std::mutex> held(live.in->lock);
    std::vector<std::shared_ptr<ActionSet>> sets;
    for (uint32_t i = 0; i < info->countActionSets; ++i) {
        sets.push_back(live.in->action_sets.find(info->actionSets[i]));
        if (!sets.back()) return XR_ERROR_HANDLE_INVALID;
    }
    return live.in->actions.attach(sets, model);
}
XrResult XRAPI_CALL SyncActions(XrSession handle, const XrActionsSyncInfo* info) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || (info->countActiveActionSets && !info->activeActionSets)) return XR_ERROR_VALIDATION_FAILURE;
    Instance& in = *live.in;
    const int64_t now = now_ns();
    std::lock_guard<std::mutex> held(in.lock);
    for (uint32_t i = 0; i < info->countActiveActionSets; ++i) {
        const std::shared_ptr<ActionSet> set = in.action_sets.find(info->activeActionSets[i].actionSet);
        if (!set) return XR_ERROR_HANDLE_INVALID;
        if (!set->attached) return XR_ERROR_ACTIONSET_NOT_ATTACHED;
    }
    if (!in.actions.attached()) return XR_ERROR_ACTIONSET_NOT_ATTACHED;
    look_around(in);
    if (live.s->state != XR_SESSION_STATE_FOCUSED) {
        in.actions.clear();
        return XR_SESSION_NOT_FOCUSED;
    }
    RcaxTrackingState newest;
    int64_t seen = 0;
    const bool fresh = in.tracking.newest(&newest, &seen, now) && now - seen < Tracking::kStale;
    if (in.actions.sync(info->activeActionSets, info->countActiveActionSets, fresh ? &newest : nullptr, now)) {
        XrEventDataInteractionProfileChanged e{};
        e.type = XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED;
        e.session = handle;
        push(in, e);
    }
    return XR_SUCCESS;
}

// The action of a request, with in.lock held by the caller.
XrResult state_of(const Live& live, const XrActionStateGetInfo* info, XrActionType type, Action::State* out) {
    const std::shared_ptr<Action> action = live.in->all_actions.find(info->action);
    if (!action) return XR_ERROR_HANDLE_INVALID;
    return live.in->actions.state(*action, type, info->subactionPath, out);
}
template <class T, class Put>
XrResult get_state(XrSession handle, const XrActionStateGetInfo* info, XrActionType type, T* out, Put&& put) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(live.in->lock);
    Action::State state;
    const XrResult r = state_of(live, info, type, &state);
    if (r != XR_SUCCESS) return r;
    out->isActive = state.active;
    put(state);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetActionStateBoolean(XrSession session, const XrActionStateGetInfo* info, XrActionStateBoolean* out) {
    return get_state(session, info, XR_ACTION_TYPE_BOOLEAN_INPUT, out, [&](const Action::State& s) {
        out->currentState = s.value.x > 0;
        out->changedSinceLastSync = s.changed;
        out->lastChangeTime = s.since;
    });
}
XrResult XRAPI_CALL GetActionStateFloat(XrSession session, const XrActionStateGetInfo* info, XrActionStateFloat* out) {
    return get_state(session, info, XR_ACTION_TYPE_FLOAT_INPUT, out, [&](const Action::State& s) {
        out->currentState = s.value.x;
        out->changedSinceLastSync = s.changed;
        out->lastChangeTime = s.since;
    });
}
XrResult XRAPI_CALL GetActionStateVector2f(XrSession session, const XrActionStateGetInfo* info, XrActionStateVector2f* out) {
    return get_state(session, info, XR_ACTION_TYPE_VECTOR2F_INPUT, out, [&](const Action::State& s) {
        out->currentState = {s.value.x, s.value.y};
        out->changedSinceLastSync = s.changed;
        out->lastChangeTime = s.since;
    });
}
XrResult XRAPI_CALL GetActionStatePose(XrSession session, const XrActionStateGetInfo* info, XrActionStatePose* out) {
    return get_state(session, info, XR_ACTION_TYPE_POSE_INPUT, out, [](const Action::State&) {});
}
XrResult XRAPI_CALL GetCurrentInteractionProfile(XrSession handle, XrPath top, XrInteractionProfileState* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(live.in->lock);
    return live.in->actions.current_profile(top, &out->interactionProfile);
}
XrResult XRAPI_CALL EnumerateBoundSourcesForAction(XrSession handle, const XrBoundSourcesForActionEnumerateInfo* info, uint32_t capacity, uint32_t* count, XrPath* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(live.in->lock);
    const std::shared_ptr<Action> action = live.in->all_actions.find(info->action);
    if (!action) return XR_ERROR_HANDLE_INVALID;
    if (!action->set || !action->set->attached) return XR_ERROR_ACTIONSET_NOT_ATTACHED;
    return fill(capacity, count, out, live.in->actions.bound_sources(*action));
}
XrResult XRAPI_CALL GetInputSourceLocalizedName(XrSession handle, const XrInputSourceLocalizedNameGetInfo* info, uint32_t capacity, uint32_t* count, char* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !info->whichComponents) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(live.in->lock);
    if (!live.in->paths.text(info->sourcePath)) return XR_ERROR_PATH_INVALID;
    return fill_text(capacity, count, out, live.in->actions.localized_name(info->sourcePath, info->whichComponents));
}

XrResult send_haptic(XrSession handle, const XrHapticActionInfo* info, RcaxHapticEvent event) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(live.in->lock);
    const std::shared_ptr<Action> action = live.in->all_actions.find(info->action);
    if (!action) return XR_ERROR_HANDLE_INVALID;
    uint32_t hands = 0;
    if (const XrResult r = live.in->actions.haptic_hands(*action, info->subactionPath, &hands); r != XR_SUCCESS) return r;
    if (live.s->state != XR_SESSION_STATE_FOCUSED) return XR_SESSION_NOT_FOCUSED;
    for (uint32_t hand = 0; hand < 2; ++hand)
        if (hands & 1u << hand) {
            event.hand = hand;
            live.in->client.haptic(event);
        }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL ApplyHapticFeedback(XrSession handle, const XrHapticActionInfo* info, const XrHapticBaseHeader* haptic) {
    if (!haptic || haptic->type != XR_TYPE_HAPTIC_VIBRATION) return XR_ERROR_VALIDATION_FAILURE;
    const auto& v = *reinterpret_cast<const XrHapticVibration*>(haptic);
    RcaxHapticEvent event{};
    event.amplitude = std::isfinite(v.amplitude) ? std::clamp(v.amplitude, 0.0f, 1.0f) : 0.0f;
    event.frequency = std::isfinite(v.frequency) ? std::max(v.frequency, 0.0f) : 0.0f;  // XR_FREQUENCY_UNSPECIFIED is 0
    event.duration_ns = std::max<XrDuration>(v.duration, 0);                           // XR_MIN_HAPTIC_DURATION is -1
    return send_haptic(handle, info, event);
}
XrResult XRAPI_CALL StopHapticFeedback(XrSession handle, const XrHapticActionInfo* info) { return send_haptic(handle, info, {}); }

// --- hands --------------------------------------------------------------------------------------------------------

XrResult XRAPI_CALL CreateHandTrackerEXT(XrSession handle, const XrHandTrackerCreateInfoEXT* info, XrHandTrackerEXT* out) {
    const Live live = find(handle);
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out || (info->hand != XR_HAND_LEFT_EXT && info->hand != XR_HAND_RIGHT_EXT) || info->handJointSet != XR_HAND_JOINT_SET_DEFAULT_EXT) return XR_ERROR_VALIDATION_FAILURE;
    if (!(live.in->config().flags & RCAX_CONFIG_HAND_TRACKING)) return XR_ERROR_FEATURE_UNSUPPORTED;
    std::lock_guard<std::mutex> held(live.in->lock);
    *out = live.s->trackers.add(std::make_shared<HandTracker>(HandTracker{info->hand == XR_HAND_LEFT_EXT ? RCAX_LEFT : RCAX_RIGHT}));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroyHandTrackerEXT(XrHandTrackerEXT handle) {
    const Live live = live_session();
    if (!live) return XR_ERROR_HANDLE_INVALID;
    std::lock_guard<std::mutex> held(live.in->lock);
    return live.s->trackers.take(handle) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID;
}
// The joints of the newest sample: the bridge has no velocities for them.
XrResult XRAPI_CALL LocateHandJointsEXT(XrHandTrackerEXT handle, const XrHandJointsLocateInfoEXT* info, XrHandJointLocationsEXT* out) {
    static_assert(XR_HAND_JOINT_COUNT_EXT == RCAX_HAND_JOINTS);
    const Live live = live_session();
    if (!live) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out || !out->jointLocations || out->jointCount != XR_HAND_JOINT_COUNT_EXT) return XR_ERROR_VALIDATION_FAILURE;
    if (info->time <= 0) return XR_ERROR_TIME_INVALID;
    const int64_t now = now_ns();
    std::lock_guard<std::mutex> held(live.in->lock);
    const std::shared_ptr<HandTracker> tracker = live.s->trackers.find(handle);
    const std::shared_ptr<Space> space = live.s->spaces.find(info->baseSpace);
    if (!tracker || !space) return XR_ERROR_HANDLE_INVALID;
    const Motion base = locate(*live.in, *live.s, *space, info->time, now, nullptr);
    RcaxTrackingState newest;
    int64_t seen = 0;
    const bool active = live.in->tracking.newest(&newest, &seen, now) && now - seen < Tracking::kStale && (newest.hand[tracker->hand].flags & RCAX_HAND_ACTIVE) &&
                        (base.flags & RCAX_POSE_ORIENTATION_VALID) && live.s->state == XR_SESSION_STATE_FOCUSED;
    out->isActive = active;
    const XrPosef to_base = inverse(base.pose);
    for (uint32_t i = 0; i < out->jointCount; ++i) {
        XrHandJointLocationEXT& joint = out->jointLocations[i];
        joint = {0, kIdentity, 0};
        if (!active) continue;
        joint.locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT |
                              XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
        joint.pose = compose(to_base, from_rcax(newest.hand[tracker->hand].joints[i].pose));
        joint.radius = newest.hand[tracker->hand].joints[i].radius;
    }
    if (auto* v = chained<XrHandJointVelocitiesEXT>(out->next, XR_TYPE_HAND_JOINT_VELOCITIES_EXT))
        for (uint32_t i = 0; v->jointVelocities && i < v->jointCount; ++i) v->jointVelocities[i] = {};
    return XR_SUCCESS;
}

// --- dispatch --------------------------------------------------------------------------------------------------------

XrResult XRAPI_CALL GetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* out);

struct Entry {
    const char* name;
    PFN_xrVoidFunction fn;
    const char* extension = nullptr;  // that it is of; null: core
};
template <class F>
PFN_xrVoidFunction untyped(F* f) {
    return reinterpret_cast<PFN_xrVoidFunction>(f);
}
#define ENTRY(x) {"xr" #x, untyped(&x)}
#define ENTRY_OF(x, extension) {"xr" #x, untyped(&x), extension}
const Entry kEntries[] = {
    ENTRY(GetInstanceProcAddr), ENTRY(EnumerateInstanceExtensionProperties), ENTRY(EnumerateApiLayerProperties), ENTRY(CreateInstance), ENTRY(DestroyInstance),
    ENTRY(GetInstanceProperties), ENTRY(PollEvent), ENTRY(ResultToString), ENTRY(StructureTypeToString), ENTRY(GetSystem), ENTRY(GetSystemProperties),
    ENTRY(EnumerateEnvironmentBlendModes), ENTRY(EnumerateViewConfigurations), ENTRY(GetViewConfigurationProperties), ENTRY(EnumerateViewConfigurationViews),
    ENTRY(StringToPath), ENTRY(PathToString), ENTRY(CreateSession), ENTRY(DestroySession), ENTRY(BeginSession), ENTRY(EndSession), ENTRY(RequestExitSession),
    ENTRY(WaitFrame), ENTRY(BeginFrame), ENTRY(EndFrame), ENTRY(EnumerateReferenceSpaces), ENTRY(CreateReferenceSpace), ENTRY(GetReferenceSpaceBoundsRect),
    ENTRY(CreateActionSpace), ENTRY(DestroySpace), ENTRY(LocateSpace), ENTRY(LocateSpaces), ENTRY(LocateViews), ENTRY(EnumerateSwapchainFormats),
    ENTRY(CreateSwapchain), ENTRY(DestroySwapchain), ENTRY(EnumerateSwapchainImages), ENTRY(AcquireSwapchainImage), ENTRY(WaitSwapchainImage),
    ENTRY(ReleaseSwapchainImage), ENTRY(CreateActionSet), ENTRY(DestroyActionSet), ENTRY(CreateAction), ENTRY(DestroyAction),
    ENTRY(SuggestInteractionProfileBindings), ENTRY(AttachSessionActionSets), ENTRY(GetCurrentInteractionProfile), ENTRY(GetActionStateBoolean),
    ENTRY(GetActionStateFloat), ENTRY(GetActionStateVector2f), ENTRY(GetActionStatePose), ENTRY(SyncActions), ENTRY(EnumerateBoundSourcesForAction),
    ENTRY(GetInputSourceLocalizedName), ENTRY(ApplyHapticFeedback), ENTRY(StopHapticFeedback),
    ENTRY_OF(GetVulkanGraphicsRequirements2KHR, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME),
    ENTRY_OF(GetVulkanGraphicsDevice2KHR, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME),
    ENTRY_OF(CreateVulkanInstanceKHR, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME),
    ENTRY_OF(CreateVulkanDeviceKHR, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME),
    {"xrGetVulkanGraphicsRequirementsKHR", untyped(&GetVulkanGraphicsRequirements2KHR), XR_KHR_VULKAN_ENABLE_EXTENSION_NAME},
    ENTRY_OF(GetVulkanInstanceExtensionsKHR, XR_KHR_VULKAN_ENABLE_EXTENSION_NAME),
    ENTRY_OF(GetVulkanDeviceExtensionsKHR, XR_KHR_VULKAN_ENABLE_EXTENSION_NAME),
    ENTRY_OF(GetVulkanGraphicsDeviceKHR, XR_KHR_VULKAN_ENABLE_EXTENSION_NAME),
    {"xrLocateSpacesKHR", untyped(&LocateSpaces), XR_KHR_LOCATE_SPACES_EXTENSION_NAME},
    ENTRY_OF(GetVisibilityMaskKHR, XR_KHR_VISIBILITY_MASK_EXTENSION_NAME),
    ENTRY_OF(EnumerateDisplayRefreshRatesFB, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME),
    ENTRY_OF(GetDisplayRefreshRateFB, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME),
    ENTRY_OF(RequestDisplayRefreshRateFB, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME),
    ENTRY_OF(EnumerateColorSpacesFB, XR_FB_COLOR_SPACE_EXTENSION_NAME),
    ENTRY_OF(SetColorSpaceFB, XR_FB_COLOR_SPACE_EXTENSION_NAME),
    ENTRY_OF(CreateHandTrackerEXT, XR_EXT_HAND_TRACKING_EXTENSION_NAME),
    ENTRY_OF(DestroyHandTrackerEXT, XR_EXT_HAND_TRACKING_EXTENSION_NAME),
    ENTRY_OF(LocateHandJointsEXT, XR_EXT_HAND_TRACKING_EXTENSION_NAME),
#if defined(_WIN32)
    ENTRY_OF(ConvertWin32PerformanceCounterToTimeKHR, XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME),
    ENTRY_OF(ConvertTimeToWin32PerformanceCounterKHR, XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME),
#else
    ENTRY_OF(ConvertTimespecTimeToTimeKHR, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME),
    ENTRY_OF(ConvertTimeToTimespecTimeKHR, XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME),
#endif
};

XrResult XRAPI_CALL GetInstanceProcAddr(XrInstance handle, const char* name, PFN_xrVoidFunction* out) {
    if (!name || !out) return XR_ERROR_VALIDATION_FAILURE;
    *out = nullptr;
    for (const Entry& e : kEntries) {
        if (std::strcmp(e.name, name) != 0) continue;
        if (e.extension) {
            const std::shared_ptr<Instance> in = find(handle);
            if (!in) return XR_ERROR_HANDLE_INVALID;
            if (!in->enabled(e.extension)) return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        *out = e.fn;
        return XR_SUCCESS;
    }
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}

}  // namespace

PFN_xrGetInstanceProcAddr xr_entry() { return &GetInstanceProcAddr; }

void use_vulkan(PFN_vkGetInstanceProcAddr gipa) {
    std::lock_guard<std::mutex> held(g_lock);
    g_vulkan = gipa;
}

void set_mirror(std::function<void(const MirrorFrame&)> mirror) {
    std::lock_guard<std::mutex> held(g_lock);
    g_mirror = std::move(mirror);
}

void* iosurface_of(XrSwapchain swapchain, uint32_t index) {
    const LiveChain c = find(swapchain);
    return c.chain && index < c.chain->images.size() ? c.chain->images[index].shared.surface.get() : nullptr;
}

}  // namespace axrb::hle::rincast
