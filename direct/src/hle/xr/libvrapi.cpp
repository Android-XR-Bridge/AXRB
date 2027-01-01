// libvrapi.so: VrApi, Meta's VR API for Android before OpenXR, on the OpenXR
// commands this runtime gives its apps (xr_api.h) -- so what they emulate for
// the PC's runtime (OpenGL ES, Surfaces, layer shapes) applies here as well.
// Written from Meta's public reference of the Mobile SDK (vrapi_types.h).
//
//   vrapi_Initialize       an XrInstance
//   vrapi_EnterVrMode      an XrSession, kept until vrapi_Shutdown: swapchains
//                          belong to VrApi, not to the ovrMobile
//   vrapi_SubmitFrame(2)   xrEndFrame with the layers in OpenXR's terms, then
//                          xrWaitFrame and xrBeginFrame of the next one
//   the app's space        LOCAL, seen from tracking_base()

#include "vrapi_runtime.h"
#include "vrapi_textures.h"
#include "xr_libraries.h"

#include "../jni_bridge.h"
#include "../libgles.h"

#include "../../kernel.h"
#include "../../log.h"
#include "../../vk_host.h"

#include <chrono>
#include <deque>
#include <set>
#include <string>
#include <thread>

// struct timespec: seconds and nanoseconds, 64 bits each. The platform header
// has its functions only where the host has the type.
#ifdef XR_USE_TIMESPEC
using Timespec = struct timespec;
#else
using Timespec = int64_t;
typedef XrResult(XRAPI_PTR* PFN_xrConvertTimespecTimeToTimeKHR)(XrInstance, const Timespec*, XrTime*);
typedef XrResult(XRAPI_PTR* PFN_xrConvertTimeToTimespecTimeKHR)(XrInstance, XrTime, Timespec*);
#endif
// The platform header has these for Android only.
typedef XrResult(XRAPI_PTR* PFN_xrCreateSwapchainAndroidSurfaceKHR)(XrSession, const XrSwapchainCreateInfo*, XrSwapchain*, jobject*);
typedef XrResult(XRAPI_PTR* PFN_xrGetOpenGLESGraphicsRequirementsKHR)(XrInstance, XrSystemId, void*);

namespace axrb::hle::vrapi {

namespace {

constexpr XrPosef kIdentity{{0, 0, 0, 1}, {0, 0, 0}};
constexpr float kDegrees = 180 / kPi;

// Leaf lock: where the app's space is.
struct {
    std::mutex lock;
    XrPosef recentered = kIdentity;  // what the app calls the centre, in LOCAL
    int32_t space = kSpaceLocal;
    std::optional<XrPosef> transform;  // vrapi_SetTrackingTransform's instead
    std::atomic<uint8_t> recenters{0};
} g_space;

struct Eyes {
    XrPosef offset[2] = {{{0, 0, 0, 1}, {-0.032f, 0, 0}}, {{0, 0, 0, 1}, {0.032f, 0, 0}}};  // in the head's space, not turned
    XrFovf fov[2] = {{-0.87f, 0.87f, 0.87f, -0.87f}, {-0.87f, 0.87f, 0.87f, -0.87f}};
    bool known = false;
};

// The session and its frames. `frames.lock` is held by the thread that ends
// one, also while it waits; what other threads read is atomic.
struct {
    std::mutex lock;
    bool running = false, begun = false;
    std::atomic<bool> inside{false};     // between EnterVrMode and LeaveVrMode
    XrTime displayed = 0;                // xrWaitFrame's answer for the frame begun
    std::atomic<XrTime> predicted{0};    // when the app's next images are shown
    std::atomic<XrDuration> period{13888889};
    std::atomic<int64_t> next_index{-1};  // the frame `predicted` is for
    std::atomic<int32_t> interval{1};
    std::atomic<bool> visible{false};
    std::atomic<float> rate{0};
    uint64_t count = 0;
    jobject activity = nullptr;
} g_frames;

struct {
    std::mutex lock;
    Eyes eyes;
    uint32_t width = 0, height = 0;
    std::map<int32_t, double> properties;
} g_info;

// Under runtime().lock.
struct {
    std::vector<std::unique_ptr<Textures>> all;  // the last one is in use
    std::set<Chain*> chains;
    xrlayers::GlesBinding gles{};
    SystemVulkan vulkan{};
    uint64_t queue = 0;
    std::unique_ptr<Chain> white, icon;
} g_graphics;
Textures* textures() { return g_graphics.all.empty() ? nullptr : g_graphics.all.back().get(); }

// --- instance -----------------------------------------------------------------------------

bool create_instance() {
    Runtime& rt = runtime();
    if (rt.instance) return true;
    uint32_t n = 0;
    XR_APP(xrEnumerateInstanceExtensionProperties)(nullptr, 0, &n, nullptr);
    std::vector<XrExtensionProperties> offered(n, {XR_TYPE_EXTENSION_PROPERTIES});
    if (n) XR_APP(xrEnumerateInstanceExtensionProperties)(nullptr, n, &n, offered.data());
    const char* const wanted[] = {
        "XR_KHR_opengl_es_enable", "XR_KHR_vulkan_enable", "XR_KHR_convert_timespec_time", "XR_KHR_android_surface_swapchain",
        "XR_KHR_composition_layer_cylinder", "XR_KHR_composition_layer_equirect2", "XR_KHR_composition_layer_cube",
        "XR_KHR_composition_layer_color_scale_bias", "XR_FB_composition_layer_alpha_blend", "XR_FB_composition_layer_image_layout",
        "XR_FB_display_refresh_rate", "XR_FB_haptic_amplitude_envelope", "XR_EXT_hand_tracking", "XR_EXT_local_floor", "XR_EPIC_view_configuration_fov"};
    std::vector<const char*> enabled;
    for (const char* name : wanted)
        for (const auto& e : offered)
            if (!std::strcmp(e.extensionName, name)) {
                enabled.push_back(name);
                break;
            }
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strcpy(info.applicationInfo.applicationName, "VrApi app");
    std::strcpy(info.applicationInfo.engineName, "VrApi");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    info.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    info.enabledExtensionNames = enabled.data();
    XrResult r = XR_APP(xrCreateInstance)(&info, &rt.instance);
    if (XR_FAILED(r)) {
        rt.instance = XR_NULL_HANDLE;
        LOGE("vrapi", "no OpenXR instance: %d", r);
        return false;
    }
    return true;
}

// The headset may be connected after the app started: asked for until there is one.
bool find_system() {
    Runtime& rt = runtime();
    if (rt.system != XR_NULL_SYSTEM_ID) return true;
    if (!create_instance()) return false;
    const XrSystemGetInfo info{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    const XrResult r = XR_APP(xrGetSystem)(rt.instance, &info, &rt.system);
    if (XR_FAILED(r)) {
        rt.system = XR_NULL_SYSTEM_ID;
        LOGW("vrapi", "no headset: %d", r);
        return false;
    }
    XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &hands};
    rt.has_hands = XR_SUCCEEDED(XR_APP(xrGetSystemProperties)(rt.instance, rt.system, &properties)) && hands.supportsHandTracking;
    XrViewConfigurationViewFovEPIC fov[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW_FOV_EPIC}, {XR_TYPE_VIEW_CONFIGURATION_VIEW_FOV_EPIC}};
    XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW, &fov[0]}, {XR_TYPE_VIEW_CONFIGURATION_VIEW, &fov[1]}};
    uint32_t n = 0;
    std::lock_guard<std::mutex> held(g_info.lock);
    if (XR_SUCCEEDED(XR_APP(xrEnumerateViewConfigurationViews)(rt.instance, rt.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, views)) && n) {
        g_info.width = views[0].recommendedImageRectWidth;
        g_info.height = views[0].recommendedImageRectHeight;
        if (n == 2 && fov[0].recommendedFov.angleRight > fov[0].recommendedFov.angleLeft && fov[1].recommendedFov.angleRight > fov[1].recommendedFov.angleLeft)
            for (int eye = 0; eye < 2; ++eye) g_info.eyes.fov[eye] = fov[eye].recommendedFov;
    }
    return true;
}

// Displays that are turned outwards: VrApi's eyes look straight ahead, so
// what they see has to include what the display shows.
XrFovf straightened(const XrFovf& fov, const XrQuaternionf& turn) {
    XrFovf out{0, 0, 0, 0};
    float l = 1e9f, r = -1e9f, u = -1e9f, d = 1e9f;
    for (const float x : {fov.angleLeft, fov.angleRight})
        for (const float y : {fov.angleUp, fov.angleDown}) {
            const XrVector3f v = rotate(turn, {std::tan(x), std::tan(y), -1});
            if (v.z > -0.05f) return fov;
            l = std::min(l, v.x / -v.z), r = std::max(r, v.x / -v.z), d = std::min(d, v.y / -v.z), u = std::max(u, v.y / -v.z);
        }
    out.angleLeft = std::atan(l), out.angleRight = std::atan(r), out.angleUp = std::atan(u), out.angleDown = std::atan(d);
    return out;
}

Eyes eyes_at(XrTime time) {
    Runtime& rt = runtime();
    XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    XrViewState state{XR_TYPE_VIEW_STATE};
    XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, time, rt.view};
    uint32_t n = 0;
    const bool ok = rt.view && time > 0 && XR_SUCCEEDED(XR_APP(xrLocateViews)(rt.session, &info, &state, 2, &n, views)) && n == 2 &&
                    (state.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) && views[0].fov.angleRight > views[0].fov.angleLeft;
    std::lock_guard<std::mutex> held(g_info.lock);
    if (ok) {
        g_info.eyes.known = true;
        for (int eye = 0; eye < 2; ++eye) {
            g_info.eyes.offset[eye] = {{0, 0, 0, 1}, views[eye].pose.position};
            g_info.eyes.fov[eye] = straightened(views[eye].fov, views[eye].pose.orientation);
        }
    }
    return g_info.eyes;
}

// --- session ------------------------------------------------------------------------------

XrSpace reference_space(XrReferenceSpaceType type) {
    const XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, kIdentity};
    XrSpace space = XR_NULL_HANDLE;
    if (XR_FAILED(XR_APP(xrCreateReferenceSpace)(runtime().session, &info, &space))) return XR_NULL_HANDLE;
    return space;
}

// The textures' maker for the graphics the app uses, from the calling
// thread's context if vrapi_EnterVrMode has not told yet.
Textures* graphics(const ModeParms* mode = nullptr) {
    if (g_graphics.vulkan.device) {
        const uint64_t queue = mode && mode->type == kModeParmsVulkan ? reinterpret_cast<const ModeParmsVulkan*>(mode)->queue : g_graphics.queue;
        if (textures() && queue == g_graphics.queue) return textures();
        uint32_t family = 0, index = 0;
        if (!vulkan_find_queue(g_graphics.vulkan.device, queue, &family, &index)) {
            LOGE("vrapi", "the app's Vulkan queue is unknown");
            return textures();
        }
        if (textures() && !queue) return textures();
        const XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr, reinterpret_cast<VkInstance>(g_graphics.vulkan.instance),
                                                 reinterpret_cast<VkPhysicalDevice>(g_graphics.vulkan.physical), reinterpret_cast<VkDevice>(g_graphics.vulkan.device), family, index};
        if (auto made = vulkan_textures(binding)) {
            g_graphics.all.push_back(std::move(made));
            g_graphics.queue = queue;
        }
        return textures();
    }
    if (textures()) return textures();
    const auto display = reinterpret_cast<uint64_t(__stdcall*)()>(gles_function("eglGetCurrentDisplay"));
    const auto context = reinterpret_cast<uint64_t(__stdcall*)()>(gles_function("eglGetCurrentContext"));
    xrlayers::GlesBinding app{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    if (mode && mode->share_context) app.display = mode->display, app.context = mode->share_context;
    else if (display && context) app.display = display(), app.context = context();
    if (display && !app.display) app.display = display();
    if (auto made = app.context ? gles_textures(app, &g_graphics.gles) : nullptr) g_graphics.all.push_back(std::move(made));
    else LOGE("vrapi", "no OpenGL ES context to share");
    return textures();
}

// runtime().lock held.
bool ensure_session(const ModeParms* mode = nullptr) {
    Runtime& rt = runtime();
    Textures* maker = graphics(mode);
    if (!maker || !find_system()) return false;
    if (!rt.session.load()) {
        XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO, nullptr, 0, rt.system};
        XrGraphicsBindingVulkanKHR vulkan{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
        if (g_graphics.vulkan.device) {
            uint32_t family = 0, index = 0;
            vulkan_find_queue(g_graphics.vulkan.device, g_graphics.queue, &family, &index);
            vulkan.instance = reinterpret_cast<VkInstance>(g_graphics.vulkan.instance);
            vulkan.device = reinterpret_cast<VkDevice>(g_graphics.vulkan.device);
            vulkan.physicalDevice = reinterpret_cast<VkPhysicalDevice>(g_graphics.vulkan.physical);
            vulkan.queueFamilyIndex = family, vulkan.queueIndex = index;
            XrGraphicsRequirementsVulkanKHR needs{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
            VkPhysicalDevice wanted = VK_NULL_HANDLE;
            XR_APP(xrGetVulkanGraphicsRequirementsKHR)(rt.instance, rt.system, &needs);
            XR_APP(xrGetVulkanGraphicsDeviceKHR)(rt.instance, rt.system, vulkan.instance, &wanted);
            if (wanted != vulkan.physicalDevice) LOGW("vrapi", "the headset is on another GPU than the one the app draws with");
            info.next = &vulkan;
        } else {
            xrlayers::GlesRequirements needs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
            XR_APP(xrGetOpenGLESGraphicsRequirementsKHR)(rt.instance, rt.system, &needs);
            info.next = &g_graphics.gles;
        }
        XrSession session = XR_NULL_HANDLE;
        const XrResult r = XR_APP(xrCreateSession)(rt.instance, &info, &session);
        if (XR_FAILED(r)) {
            LOGE("vrapi", "no OpenXR session: %d", r);
            return false;
        }
        rt.session = session;
        rt.local = reference_space(XR_REFERENCE_SPACE_TYPE_LOCAL);
        rt.view = reference_space(XR_REFERENCE_SPACE_TYPE_VIEW);
        rt.floor = reference_space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
        rt.stage = reference_space(XR_REFERENCE_SPACE_TYPE_STAGE);
        start_input();
        LOGI("vrapi", "session for an app built with VrApi 1.%d (%s)", rt.minor, g_graphics.vulkan.device ? "Vulkan" : "OpenGL ES");
    }
    uint32_t n = 0;
    XR_APP(xrEnumerateSwapchainFormats)(rt.session, 0, &n, nullptr);
    std::vector<int64_t> formats(n);
    if (n) XR_APP(xrEnumerateSwapchainFormats)(rt.session, n, &n, formats.data());
    maker->set_session(rt.session, std::move(formats));
    return true;
}

void ask_to_finish() {
    JNIEnv* env = jni::host_env();
    if (!env || !g_frames.activity) return;
    const jclass type = env->GetObjectClass(g_frames.activity);
    if (const jmethodID finish = env->GetMethodID(type, "finish", "()V")) env->CallVoidMethod(g_frames.activity, finish);
    env->ExceptionClear();
    env->DeleteLocalRef(type);
}

// g_frames.lock held.
void poll_events() {
    Runtime& rt = runtime();
    for (;;) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        if (XR_APP(xrPollEvent)(rt.instance, &event) != XR_SUCCESS) return;
        if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            const auto& e = reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(event);
            if (e.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL) {
                // The user's own recentering replaces the app's.
                std::lock_guard<std::mutex> held(g_space.lock);
                g_space.recentered = kIdentity;
                ++g_space.recenters;
            }
            continue;
        }
        if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
        const XrSessionState state = reinterpret_cast<const XrEventDataSessionStateChanged&>(event).state;
        LOGI("vrapi", "session state %d", state);
        rt.focused = state == XR_SESSION_STATE_FOCUSED;
        g_frames.visible = state == XR_SESSION_STATE_FOCUSED || state == XR_SESSION_STATE_VISIBLE;
        if (state == XR_SESSION_STATE_READY && !g_frames.running) {
            const XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
            g_frames.running = XR_SUCCEEDED(XR_APP(xrBeginSession)(rt.session, &begin));
        } else if (state == XR_SESSION_STATE_STOPPING && g_frames.running) {
            if (g_frames.begun) {
                const XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, g_frames.displayed, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
                XR_APP(xrEndFrame)(rt.session, &end);
                g_frames.begun = false;
            }
            XR_APP(xrEndSession)(rt.session);
            g_frames.running = false;
        } else if (state == XR_SESSION_STATE_EXITING) {
            ask_to_finish();  // closed on the PC's side
        }
    }
}

void begin_frame() {
    Runtime& rt = runtime();
    if (!g_frames.running) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(g_frames.period.load()));
        g_frames.predicted = xr_time(0) + 2 * g_frames.period;
        return;
    }
    if (g_frames.begun) return;
    XrFrameState state{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(XR_APP(xrWaitFrame)(rt.session, nullptr, &state))) return;
    if (state.predictedDisplayPeriod > 1000000 && state.predictedDisplayPeriod < 100000000) g_frames.period = state.predictedDisplayPeriod;
    g_frames.predicted = g_frames.displayed = state.predictedDisplayTime;
    g_frames.begun = XR_SUCCEEDED(XR_APP(xrBeginFrame)(rt.session, nullptr));
}
void end_frame(const std::vector<const XrCompositionLayerBaseHeader*>& layers) {
    if (!g_frames.begun) return;
    const XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, g_frames.displayed, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, static_cast<uint32_t>(layers.size()), layers.data()};
    const XrResult r = XR_APP(xrEndFrame)(runtime().session, &end);
    if (XR_FAILED(r) && !layers.empty()) {
        // The runtime refused a layer: the frame has to end all the same.
        const XrFrameEndInfo none{XR_TYPE_FRAME_END_INFO, nullptr, g_frames.displayed, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
        XR_APP(xrEndFrame)(runtime().session, &none);
    }
    g_frames.begun = false;
}

// --- entry points: start and end ----------------------------------------------------------

int32_t initialize(const InitParms* parms) {
    Runtime& rt = runtime();
    std::lock_guard<std::recursive_mutex> held(rt.lock);
    if (!parms) return kInitializeUnknownError;
    if (rt.users) return kAlreadyInitialized;
    rt.minor = parms->minor;
    if (!create_instance()) return kInitializeUnknownError;
    find_system();
    rt.users = 1;
    LOGI("vrapi", "VrApi %d.%d.%d.%d", parms->product, parms->major, parms->minor, parms->patch);
    return kInitialized;
}

void destroy_chain(Chain* chain) {
    chain->maker->settle();
    if (textures() && textures() != chain->maker) textures()->settle();
    chain->maker->drop_targets(*chain);
    if (chain->surface) XR_APP(xrDestroySwapchain)(chain->surface);
    if (chain->java)
        if (JNIEnv* env = jni::host_env()) env->DeleteGlobalRef(chain->java);
    chain->maker->drop(*chain);
}

void shutdown() {
    Runtime& rt = runtime();
    std::lock_guard<std::mutex> frames(g_frames.lock);
    std::lock_guard<std::recursive_mutex> held(rt.lock);
    if (!rt.users) return;
    rt.users = 0;
    g_frames.inside = false;
    for (Chain* c : g_graphics.chains) {
        destroy_chain(c);
        delete c;
    }
    g_graphics.chains.clear();
    for (auto* own : {&g_graphics.white, &g_graphics.icon}) {
        if (*own) destroy_chain(own->get());
        own->reset();
    }
    if (rt.session.load()) stop_input();
    const XrSession session = rt.session.exchange(XR_NULL_HANDLE);
    if (session) XR_APP(xrDestroySession)(session);
    rt.local = rt.view = rt.floor = rt.stage = XR_NULL_HANDLE;
    g_graphics.all.clear();
    if (rt.instance) XR_APP(xrDestroyInstance)(rt.instance);
    rt.instance = XR_NULL_HANDLE;
    rt.system = XR_NULL_SYSTEM_ID;
    rt.focused = false;
    g_frames.running = g_frames.begun = false;
    g_frames.visible = false;
    if (g_frames.activity)
        if (JNIEnv* env = jni::host_env()) env->DeleteGlobalRef(g_frames.activity);
    g_frames.activity = nullptr;
}

uint64_t enter(const ModeParms* mode) {
    Runtime& rt = runtime();
    if (!mode || !rt.users) return 0;
    std::lock_guard<std::mutex> frames(g_frames.lock);
    if (g_frames.inside) return kMobile;
    {
        std::lock_guard<std::recursive_mutex> held(rt.lock);
        if (!ensure_session(mode)) return 0;
    }
    if (JNIEnv* env = jni::host_env(); env && mode->java.activity && !g_frames.activity) g_frames.activity = env->NewGlobalRef(static_cast<jobject>(mode->java.activity));
    // The runtime gets a session ready in a moment, or once the headset is there.
    const int64_t until = monotonic_ns() + 5000000000;
    for (poll_events(); !g_frames.running && monotonic_ns() < until; poll_events()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!g_frames.running) LOGW("vrapi", "the headset is not ready: the app runs without it until it is");
    g_frames.next_index = -1;
    begin_frame();
    eyes_at(g_frames.predicted);
    g_frames.inside = true;
    return kMobile;
}
void leave(uint64_t) {
    std::lock_guard<std::mutex> frames(g_frames.lock);
    if (!g_frames.inside) return;
    end_frame({});
    g_frames.inside = false;
}

// --- time and tracking ----------------------------------------------------------------------

double predicted_display_time(uint64_t mobile, int64_t index) {
    if (!mobile || !g_frames.predicted) return seconds_now();
    const int64_t next = g_frames.next_index;
    const int64_t ahead = next < 0 ? 0 : std::clamp<int64_t>(index - next, 0, 3);
    return seconds_of(g_frames.predicted + ahead * g_frames.interval * g_frames.period);
}

Tracking predicted_tracking(uint64_t mobile, double seconds) {
    Tracking t{};
    t.head.pose.orientation.w = 1;
    t.status = kHmdConnected;
    if (mobile) locate(runtime().view, seconds, &t.head, &t.status);
    t.status |= kHmdConnected;
    return t;
}
Tracking2 predicted_tracking2(uint64_t mobile, double seconds) {
    const Tracking now = predicted_tracking(mobile, seconds);
    Tracking2 t{};
    t.status = now.status;
    t.head = now.head;
    const Eyes eyes = eyes_at(xr_time(seconds));
    for (int eye = 0; eye < 2; ++eye) {
        t.eye[eye].projection = projection_of(eyes.fov[eye]);
        t.eye[eye].view = matrix_of(inverse(compose(to_xr(now.head.pose), eyes.offset[eye])));
    }
    return t;
}

XrPosef pose_in_local(XrSpace space) {
    XrSpaceLocation at{XR_TYPE_SPACE_LOCATION};
    const XrTime time = g_frames.predicted ? g_frames.predicted.load() : xr_time(0);
    if (!space || !runtime().local || XR_FAILED(XR_APP(xrLocateSpace)(space, runtime().local, time, &at)) || !(at.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT))
        return kIdentity;
    return at.pose;
}
float floor_height() {
    const float y = pose_in_local(runtime().floor).position.y;
    return y < -0.2f ? y : -1.6f;  // a floor at eye level is a runtime that knows none
}
XrPosef space_in_local(int32_t space, const XrPosef& recentered) {
    switch (space) {
    case kSpaceLocalFloor: return {recentered.orientation, {recentered.position.x, floor_height(), recentered.position.z}};
    case kSpaceStage: {
        const XrPosef stage = pose_in_local(runtime().stage);
        return {stage.orientation, {stage.position.x, floor_height(), stage.position.z}};
    }
    case kSpaceLocalFixedYaw: return {{0, 0, 0, 1}, recentered.position};
    default: return recentered;
    }
}

int32_t get_space(uint64_t) {
    std::lock_guard<std::mutex> held(g_space.lock);
    return g_space.space;
}
int32_t set_space(uint64_t mobile, int32_t space) {
    if (!mobile || !(space == kSpaceLocal || space == kSpaceLocalFloor || space == kSpaceLocalTilted || space == kSpaceStage || space == kSpaceLocalFixedYaw)) return kErrorInvalidParameter;
    std::lock_guard<std::mutex> held(g_space.lock);
    g_space.space = space;
    g_space.transform.reset();
    return kSuccess;
}
Pose locate_space(uint64_t, int32_t target) {
    XrPosef recentered;
    int32_t space;
    {
        std::lock_guard<std::mutex> held(g_space.lock);
        recentered = g_space.recentered, space = g_space.space;
    }
    return from_xr(compose(inverse(space_in_local(space, recentered)), space_in_local(target, recentered)));
}
Pose get_transform(uint64_t, int32_t which) {
    if (which == kTransformIdentity) return from_xr(kIdentity);
    if (which == kTransformCurrent) return from_xr(tracking_base());
    std::lock_guard<std::mutex> held(g_space.lock);
    return from_xr(space_in_local(which == kTransformFloorLevel ? kSpaceLocalFloor : kSpaceLocal, g_space.recentered));
}
void set_transform(uint64_t, const Pose* pose) {
    if (!pose) return;
    const XrPosef p = to_xr(*pose);
    std::lock_guard<std::mutex> held(g_space.lock);
    g_space.transform = XrPosef{yaw_of(p.orientation), p.position};
}
void recenter(uint64_t mobile) {
    XrSpaceLocation at{XR_TYPE_SPACE_LOCATION};
    if (!mobile || XR_FAILED(XR_APP(xrLocateSpace)(runtime().view, runtime().local, xr_time(0), &at)) || !(at.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) return;
    std::lock_guard<std::mutex> held(g_space.lock);
    g_space.recentered = {yaw_of(at.pose.orientation), at.pose.position};
    if (g_space.transform) {
        const bool floor = g_space.transform->position.y < -0.5f;
        g_space.transform = space_in_local(floor ? kSpaceLocalFloor : kSpaceLocal, g_space.recentered);
    }
    ++g_space.recenters;
}

// --- textures ---------------------------------------------------------------------------------

uint64_t create_chain(int32_t type, int64_t format, int32_t width, int32_t height, int32_t levels, int32_t count, bool named) {
    Runtime& rt = runtime();
    std::lock_guard<std::recursive_mutex> held(rt.lock);
    if (!rt.users || width <= 0 || height <= 0 || width > 16384 || height > 16384 || count < 1 || count > 16) return 0;
    if (type != kTexture2D && type != kTextureArray && type != kTextureCube) return 0;
    Textures* maker = graphics();
    if (!maker) return 0;
    auto chain = std::make_unique<Chain>();
    chain->type = type;
    chain->format = named ? maker->format_of(static_cast<int32_t>(format)) : format;
    chain->width = static_cast<uint32_t>(width), chain->height = static_cast<uint32_t>(height);
    uint32_t full = 1;
    while (std::max(width, height) >> full) ++full;
    chain->levels = levels < 1 ? full : std::min(static_cast<uint32_t>(levels), full);
    chain->layers = type == kTextureArray ? 2 : 1;
    chain->maker = maker;
    const bool ok = chain->format && maker->make(*chain, static_cast<uint32_t>(count));
    LOGI("vrapi", "swapchain of %d textures %dx%d, type %d, format 0x%llx, %u levels%s", count, width, height, type, static_cast<unsigned long long>(chain->format), chain->levels, ok ? "" : ": failed");
    if (!ok) return 0;
    g_graphics.chains.insert(chain.get());
    return reinterpret_cast<uint64_t>(chain.release());
}
uint64_t create_chain1(int32_t type, int32_t format, int32_t width, int32_t height, int32_t levels, bool buffered) { return create_chain(type, format, width, height, levels, buffered ? 3 : 1, true); }
uint64_t create_chain2(int32_t type, int32_t format, int32_t width, int32_t height, int32_t levels, int32_t count) { return create_chain(type, format, width, height, levels, count, true); }
uint64_t create_chain3(int32_t type, int64_t format, int32_t width, int32_t height, int32_t levels, int32_t count) { return create_chain(type, format, width, height, levels, count, false); }

uint64_t create_surface(int32_t width, int32_t height) {
    Runtime& rt = runtime();
    std::lock_guard<std::recursive_mutex> held(rt.lock);
    if (!rt.users || !ensure_session()) return 0;
    auto chain = std::make_unique<Chain>();
    chain->maker = textures();
    chain->width = width > 0 ? static_cast<uint32_t>(width) : 1920, chain->height = height > 0 ? static_cast<uint32_t>(height) : 1080;
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    info.width = chain->width, info.height = chain->height;
    jobject surface = nullptr;
    if (XR_FAILED(XR_APP(xrCreateSwapchainAndroidSurfaceKHR)(rt.session, &info, &chain->surface, &surface)) || !surface) return 0;
    JNIEnv* env = jni::host_env();
    chain->java = env->NewGlobalRef(surface);
    g_graphics.chains.insert(chain.get());
    return reinterpret_cast<uint64_t>(chain.release());
}

Chain* live(uint64_t handle) {
    const auto it = g_graphics.chains.find(reinterpret_cast<Chain*>(handle));
    return it == g_graphics.chains.end() ? nullptr : *it;
}
void destroy_texture_chain(uint64_t handle) {
    std::lock_guard<std::mutex> frames(g_frames.lock);  // not while a frame shows it
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    Chain* chain = live(handle);
    if (!chain) return;
    destroy_chain(chain);
    g_graphics.chains.erase(chain);
    delete chain;
}
int32_t chain_length(uint64_t handle) {
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    const Chain* chain = live(handle);
    return !chain ? 0 : chain->surface ? 1 : static_cast<int32_t>(chain->length());
}
uint32_t chain_texture(uint64_t handle, int32_t index) {
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    const Chain* chain = live(handle);
    return chain && index >= 0 && static_cast<size_t>(index) < chain->names.size() ? chain->names[static_cast<size_t>(index)] : 0;
}
void set_chain_texture(uint64_t handle, int32_t index, uint32_t name) {
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    Chain* chain = live(handle);
    if (chain && index >= 0 && static_cast<size_t>(index) < chain->names.size()) chain->names[static_cast<size_t>(index)] = name;
}
uint64_t chain_image(uint64_t handle, int32_t index) {
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    const Chain* chain = live(handle);
    return chain && index >= 0 && static_cast<size_t>(index) < chain->images.size() ? chain->images[static_cast<size_t>(index)] : 0;
}
jobject chain_surface(uint64_t handle, CallArg) {
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    const Chain* chain = live(handle);
    JNIEnv* env = jni::host_env();
    return chain && chain->java && env ? env->NewLocalRef(chain->java) : nullptr;
}

// --- Vulkan ---------------------------------------------------------------------------------------

template <class Get>
int32_t extension_names(Get&& get, char* names, uint32_t* size) {
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    if (!size) return kErrorInvalidParameter;
    if (!find_system()) return kErrorNoDevice;
    uint32_t need = 0;
    if (XR_FAILED(get(0, &need, nullptr))) return kErrorNotInitialized;
    std::string text(need + 1, '\0');
    if (need && XR_FAILED(get(need, &need, text.data()))) return kErrorNotInitialized;
    text.resize(std::strlen(text.c_str()));
    if (names && *size > text.size()) std::memcpy(names, text.c_str(), text.size() + 1);
    else if (names) return kErrorInvalidParameter;
    *size = static_cast<uint32_t>(text.size() + 1);
    return kSuccess;
}
int32_t instance_extensions(char* names, uint32_t* size) {
    return extension_names([](uint32_t n, uint32_t* count, char* out) { return XR_APP(xrGetVulkanInstanceExtensionsKHR)(runtime().instance, runtime().system, n, count, out); }, names, size);
}
int32_t device_extensions(char* names, uint32_t* size) {
    return extension_names([](uint32_t n, uint32_t* count, char* out) { return XR_APP(xrGetVulkanDeviceExtensionsKHR)(runtime().instance, runtime().system, n, count, out); }, names, size);
}
int32_t create_system_vulkan(const SystemVulkan* system) {
    if (!system || !system->device) return kErrorInvalidParameter;
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    g_graphics.vulkan = *system;
    g_graphics.queue = 0;
    return kSuccess;
}
void destroy_system_vulkan() {
    // Its device is about to go: with it goes what was made on it.
    Runtime& rt = runtime();
    std::lock_guard<std::mutex> frames(g_frames.lock);
    std::lock_guard<std::recursive_mutex> held(rt.lock);
    if (!g_graphics.vulkan.device) return;
    for (Chain* c : g_graphics.chains) {
        destroy_chain(c);
        delete c;
    }
    g_graphics.chains.clear();
    for (auto* own : {&g_graphics.white, &g_graphics.icon}) {
        if (*own) destroy_chain(own->get());
        own->reset();
    }
    if (rt.session.load()) {
        stop_input();
        XR_APP(xrDestroySession)(rt.session.exchange(XR_NULL_HANDLE));
        rt.local = rt.view = rt.floor = rt.stage = XR_NULL_HANDLE;
        g_frames.running = g_frames.begun = false;
    }
    g_graphics.all.clear();
    g_graphics.vulkan = {};
    g_graphics.queue = 0;
}

// --- layers ------------------------------------------------------------------------------------------

// Both ways to submit in one form.
struct EyeImage {
    uint64_t chain = 0;
    int32_t index = 0;
    const Matrix4* tan = nullptr;
    Rect rect{0, 0, 1, 1};
    const Matrix4* texture = nullptr;
    const Pose* head = nullptr;
};
struct AppLayer {
    int32_t type = kLayerProjection;
    uint32_t flags = 0;
    Vector4 scale{1, 1, 1, 1};
    int32_t src = kBlendOne, dst = kBlendZero;
    float spin_speed = 0, spin_scale = 0;
    EyeImage eye[2];
};

// The frame in OpenXR's structures; deques, as the layers point at each other.
class Frame {
public:
    explicit Frame(uint64_t number) : number_(number), eyes_(eyes_at(g_frames.predicted)), base_(tracking_base()) {}

    void add(const AppLayer& layer) {
        const bool opaque = layer.src == kBlendOne && layer.dst == kBlendZero;
        const bool black = layer.scale.x == 0 && layer.scale.y == 0 && layer.scale.z == 0;
        if (black && layer.type == kLayerProjection && (layer.eye[0].chain <= kDefaultSwapchain) && !layer.dst) {
            out_.clear();  // all of the view is black
            return;
        }
        if (layer.src == kBlendZero && layer.dst == kBlendOne) return;
        next_ = colour(layer);
        flags_ = opaque ? 0 : blend(layer);
        fixed_ = (layer.flags & kLayerFixedToView) != 0;
        if (layer.type == kLayerLoadingIcon || (layer.flags & kLayerSpin)) return spinner(layer);
        ShownImage shown[2];
        Shape shapes[2];
        for (int eye = 0; eye < 2; ++eye) shapes[eye] = shape(layer, eye, &shown[eye]);
        if (shapes[0].kind == Kind::kProjected && shapes[1].kind == Kind::kProjected && shown[0].layout_flip == shown[1].layout_flip) return projection(layer, shapes, shown);
        const bool same = alike(shapes[0], shapes[1]);
        for (int eye = 0; eye < (same ? 1 : 2); ++eye) emit(shapes[eye], shown[eye], same ? XR_EYE_VISIBILITY_BOTH : eye ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT);
    }
    const std::vector<const XrCompositionLayerBaseHeader*>& layers() const { return out_; }

private:
    enum class Kind { kNone, kProjected, kQuad, kCylinder, kSphere, kCube };
    struct Shape {
        Kind kind = Kind::kNone;
        XrSwapchainSubImage image{};
        XrPosef pose = kIdentity;
        XrFovf fov{};
        XrExtent2Df size{};
        float a = 0, b = 0, c = 0;  // cylinder: radius, angle, aspect; sphere: horizontal, upper, lower
    };

    static bool alike(const Shape& a, const Shape& b) {
        const auto close = [](float x, float y) { return std::fabs(x - y) < 1e-3f; };
        return a.kind == b.kind && (a.kind == Kind::kCylinder || a.kind == Kind::kSphere || a.kind == Kind::kCube) && a.image.swapchain == b.image.swapchain &&
               a.image.imageArrayIndex == b.image.imageArrayIndex && !std::memcmp(&a.image.imageRect, &b.image.imageRect, sizeof a.image.imageRect) &&
               close(a.pose.orientation.x, b.pose.orientation.x) && close(a.pose.orientation.y, b.pose.orientation.y) && close(a.pose.orientation.z, b.pose.orientation.z) &&
               close(a.pose.orientation.w, b.pose.orientation.w) && close(a.pose.position.x, b.pose.position.x) && close(a.pose.position.y, b.pose.position.y) &&
               close(a.pose.position.z, b.pose.position.z) && close(a.a, b.a) && close(a.b, b.b) && close(a.c, b.c);
    }

    // An eye's picture rather than a panel that happens to face it straight on.
    static bool fills_view(const XrFovf& f) {
        return std::tan(f.angleRight) - std::tan(f.angleLeft) > 1.1f && std::tan(f.angleUp) - std::tan(f.angleDown) > 1.1f;
    }
    const void* colour(const AppLayer& layer) {
        const Vector4& s = layer.scale;
        if (s.x == 1 && s.y == 1 && s.z == 1 && s.w == 1) return nullptr;
        return &colours_.emplace_back(XrCompositionLayerColorScaleBiasKHR{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR, nullptr, {s.x, s.y, s.z, s.w}, {0, 0, 0, 0}});
    }
    XrCompositionLayerFlags blend(const AppLayer& layer) {
        constexpr XrCompositionLayerFlags alpha = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        if (layer.dst == kBlendOneMinusSrcAlpha && layer.src == kBlendSrcAlpha) return alpha | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        if (layer.dst == kBlendOneMinusSrcAlpha && layer.src == kBlendOne) return alpha;
        const auto factor = [](int32_t f) {
            return f == kBlendZero ? XR_BLEND_FACTOR_ZERO_FB : f == kBlendOne ? XR_BLEND_FACTOR_ONE_FB : f == kBlendSrcAlpha ? XR_BLEND_FACTOR_SRC_ALPHA_FB : XR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA_FB;
        };
        next_ = &blends_.emplace_back(XrCompositionLayerAlphaBlendFB{XR_TYPE_COMPOSITION_LAYER_ALPHA_BLEND_FB, const_cast<void*>(next_), factor(layer.src), factor(layer.dst), factor(layer.src), factor(layer.dst)});
        return alpha;
    }
    const void* chained(const ShownImage& shown) {
        if (!shown.layout_flip) return next_;
        return &flips_.emplace_back(XrCompositionLayerImageLayoutFB{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB, const_cast<void*>(next_), XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB});
    }
    XrSpace space() const { return fixed_ ? runtime().view : runtime().local; }

    // The runtime's own images.
    Chain* own_chain(uint64_t id) {
        auto& slot = id == kDefaultSwapchain ? g_graphics.white : g_graphics.icon;
        if (slot) return slot.get();
        Textures* maker = textures();
        const uint32_t size = id == kDefaultSwapchain ? 16 : 256;
        std::vector<uint32_t> pixels(size * size, 0xffffffff);
        if (id != kDefaultSwapchain)  // a ring that fades out
            for (uint32_t y = 0; y < size; ++y)
                for (uint32_t x = 0; x < size; ++x) {
                    const float dx = (static_cast<float>(x) + 0.5f) / size * 2 - 1, dy = (static_cast<float>(y) + 0.5f) / size * 2 - 1;
                    const float edge = std::clamp((0.12f - std::fabs(std::hypot(dx, dy) - 0.8f)) * size / 4, 0.0f, 1.0f);
                    const float fade = (std::atan2(dy, dx) + kPi) / (2 * kPi);
                    pixels[y * size + x] = 0xffffff | static_cast<uint32_t>(edge * fade * 255) << 24;
                }
        auto chain = std::make_unique<Chain>();
        chain->format = maker->format_of(kFormatSrgb);
        chain->width = chain->height = size;
        chain->maker = maker;
        if (!maker->make(*chain, 1) || !maker->fill(*chain, pixels)) return nullptr;
        slot = std::move(chain);
        return slot.get();
    }
    Chain* chain_of(uint64_t handle) { return handle == kDefaultSwapchain || handle == kLoadingIconSwapchain ? own_chain(handle) : live(handle); }

    bool image(const EyeImage& e, int eye, const Rect& rect, bool first_row_up, ShownImage* shown, Shape* out, Rect* exact) {
        Chain* chain = chain_of(e.chain);
        if (!chain || !textures()->show(*chain, e.index, first_row_up, number_, shown)) return false;
        out->image.swapchain = shown->handle;
        out->image.imageArrayIndex = chain->type == kTextureArray ? static_cast<uint32_t>(eye) : 0;
        out->image.imageRect = pixels(rect, chain->width, chain->height, shown->turned);
        // What the whole pixels cover of the texture.
        if (exact) {
            const XrRect2Di r = pixels(rect, chain->width, chain->height, false);
            const auto w = static_cast<float>(chain->width), h = static_cast<float>(chain->height);
            *exact = {static_cast<float>(r.offset.x) / w, static_cast<float>(r.offset.y) / h, static_cast<float>(r.extent.width) / w, static_cast<float>(r.extent.height) / h};
        }
        return true;
    }

    Shape shape(const AppLayer& layer, int eye, ShownImage* shown) {
        Shape s;
        const EyeImage& e = layer.eye[eye];
        if (!e.chain || !e.tan) return s;
        const XrPosef in_head = eyes_.offset[eye];
        const XrPosef from_eye = fixed_ ? in_head : compose(base_, compose(e.head ? to_xr(*e.head) : kIdentity, in_head));
        Rect exact;
        if (layer.type == kLayerProjection) {
            if (const auto p = as_projection(*e.tan, e.rect); p && fills_view(p->fov)) {
                if (!image(e, eye, usable(e.rect), p->first_row_up, shown, &s, &exact)) return s;
                s.kind = Kind::kProjected;
                s.fov = as_projection(*e.tan, exact)->fov;
                s.pose = from_eye;
            } else if (auto q = as_quad(*e.tan, e.rect)) {
                if (!image(e, eye, usable(e.rect), q->first_row_up, shown, &s, &exact)) return s;
                if (const auto better = as_quad(*e.tan, exact)) q = better;
                s.kind = Kind::kQuad;
                s.pose = compose(from_eye, q->pose);
                s.size = q->size;
            }
            return s;
        }
        if (layer.type == kLayerCube) {
            if (!image(e, eye, {0, 0, 1, 1}, false, shown, &s, nullptr)) return s;
            s.kind = Kind::kCube;
            s.pose.orientation = multiply(from_eye.orientation, rotation_of_directions(*e.tan));
            return s;
        }
        const auto window = e.texture ? window_of(*e.texture, e.rect) : std::nullopt;
        if (!window) return s;
        if (layer.type == kLayerEquirect) {
            const Sphere sphere = as_sphere(*e.tan, *window);
            if (!image(e, eye, window->rect, window->first_row_up, shown, &s, nullptr)) return s;
            s.kind = Kind::kSphere;
            s.pose.orientation = multiply(from_eye.orientation, sphere.rotation);
            s.a = sphere.horizontal, s.b = sphere.upper, s.c = sphere.lower;
        } else if (layer.type == kLayerCylinder) {
            const auto cylinder = as_cylinder(*e.tan, *window);
            if (!cylinder || !image(e, eye, window->rect, window->first_row_up, shown, &s, nullptr)) return s;
            s.kind = Kind::kCylinder;
            s.pose = compose(from_eye, cylinder->pose);
            s.a = cylinder->radius, s.b = cylinder->angle, s.c = cylinder->aspect;
        }
        return s;
    }

    void push(const void* layer) { out_.push_back(static_cast<const XrCompositionLayerBaseHeader*>(layer)); }

    void projection(const AppLayer&, const Shape (&shapes)[2], const ShownImage (&shown)[2]) {
        auto& views = views_.emplace_back();
        for (int eye = 0; eye < 2; ++eye) views[static_cast<size_t>(eye)] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, nullptr, shapes[eye].pose, shapes[eye].fov, shapes[eye].image};
        push(&projections_.emplace_back(XrCompositionLayerProjection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, chained(shown[0]), flags_, space(), 2, views.data()}));
    }
    void emit(const Shape& s, const ShownImage& shown, XrEyeVisibility seen) {
        switch (s.kind) {
        case Kind::kNone: return;
        case Kind::kProjected: {
            // One eye alone: the same as a piece in front of it.
            const float l = std::tan(s.fov.angleLeft), r = std::tan(s.fov.angleRight), u = std::tan(s.fov.angleUp), d = std::tan(s.fov.angleDown);
            const XrPosef at = compose(s.pose, {{0, 0, 0, 1}, {l + r, u + d, -2}});
            push(&quads_.emplace_back(XrCompositionLayerQuad{XR_TYPE_COMPOSITION_LAYER_QUAD, chained(shown), flags_, space(), seen, s.image, at, {2 * (r - l), 2 * (u - d)}}));
            return;
        }
        case Kind::kQuad:
            push(&quads_.emplace_back(XrCompositionLayerQuad{XR_TYPE_COMPOSITION_LAYER_QUAD, chained(shown), flags_, space(), seen, s.image, s.pose, s.size}));
            return;
        case Kind::kCylinder:
            push(&cylinders_.emplace_back(XrCompositionLayerCylinderKHR{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR, chained(shown), flags_, space(), seen, s.image, s.pose, s.a, s.b, s.c}));
            return;
        case Kind::kSphere:
            push(&spheres_.emplace_back(XrCompositionLayerEquirect2KHR{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR, chained(shown), flags_, space(), seen, s.image, s.pose, 0, s.a, s.b, s.c}));
            return;
        case Kind::kCube:
            push(&cubes_.emplace_back(XrCompositionLayerCubeKHR{XR_TYPE_COMPOSITION_LAYER_CUBE_KHR, next_, flags_, space(), seen, s.image.swapchain, s.image.imageArrayIndex, s.pose.orientation}));
            return;
        }
    }
    // Turns ahead of the eyes, whatever the head does.
    void spinner(const AppLayer& layer) {
        fixed_ = true;
        ShownImage shown;
        Shape s;
        if (!image(layer.eye[0], 0, usable(layer.eye[0].rect), true, &shown, &s, nullptr)) return;
        s.kind = Kind::kQuad;
        const float turn = -std::fmod(static_cast<float>(std::fmod(seconds_now() * layer.spin_speed, 2 * static_cast<double>(kPi))), 2 * kPi) / 2;
        s.pose = {{0, 0, std::sin(turn), std::cos(turn)}, {0, 0, -2}};
        s.size.width = s.size.height = 4 / (layer.spin_scale > 0.1f ? layer.spin_scale : 16.0f);
        emit(s, shown, XR_EYE_VISIBILITY_BOTH);
    }

    const uint64_t number_;
    const Eyes eyes_;
    const XrPosef base_;
    const void* next_ = nullptr;
    XrCompositionLayerFlags flags_ = 0;
    bool fixed_ = false;
    std::vector<const XrCompositionLayerBaseHeader*> out_;
    std::deque<std::array<XrCompositionLayerProjectionView, 2>> views_;
    std::deque<XrCompositionLayerProjection> projections_;
    std::deque<XrCompositionLayerQuad> quads_;
    std::deque<XrCompositionLayerCylinderKHR> cylinders_;
    std::deque<XrCompositionLayerEquirect2KHR> spheres_;
    std::deque<XrCompositionLayerCubeKHR> cubes_;
    std::deque<XrCompositionLayerColorScaleBiasKHR> colours_;
    std::deque<XrCompositionLayerAlphaBlendFB> blends_;
    std::deque<XrCompositionLayerImageLayoutFB> flips_;
};

int32_t submit(const std::vector<AppLayer>& layers, uint64_t fence, int64_t index, uint32_t interval) {
    std::lock_guard<std::mutex> frames(g_frames.lock);
    if (!g_frames.inside) return kErrorInvalidOperation;
    poll_events();
    // Counted from where the session was when the frame's poses were asked for.
    if (g_frames.begun) {
        std::lock_guard<std::recursive_mutex> held(runtime().lock);
        Frame frame(++g_frames.count);
        if (textures()->begin(fence)) {
            for (const AppLayer& layer : layers) frame.add(layer);
            // Ends before the app's context is back: the session uses this one.
            end_frame(frame.layers());
            textures()->end();
        }
        end_frame({});
    }
    interval = std::clamp(interval, 1u, 4u);
    g_frames.interval = static_cast<int32_t>(interval);
    begin_frame();
    // The images stay for several display periods.
    if (interval > 1 && g_frames.running) std::this_thread::sleep_for(std::chrono::nanoseconds((interval - 1) * g_frames.period.load()));
    if (interval > 1) g_frames.predicted = g_frames.predicted + static_cast<XrDuration>(interval - 1) * g_frames.period;
    g_frames.next_index = index + 1;
    return kSuccess;
}

void submit_frame(uint64_t mobile, const FrameParms* parms) {
    if (!mobile || !parms) return;
    std::vector<AppLayer> layers;
    uint64_t fence = 0;
    for (int32_t i = 0; i < std::clamp(parms->layer_count, 0, 4); ++i) {
        const FrameLayer& from = parms->layers[i];
        AppLayer& to = layers.emplace_back();
        to.flags = from.flags;
        to.scale = {from.colour_scale, from.colour_scale, from.colour_scale, from.colour_scale};
        to.src = from.src_blend, to.dst = from.dst_blend;
        to.spin_speed = from.spin_speed, to.spin_scale = from.spin_scale;
        for (int eye = 0; eye < 2; ++eye) {
            const FrameLayerTexture& t = from.textures[eye];
            to.eye[eye] = {t.colour, t.index, &t.tex_from_tan, t.rect, nullptr, &t.head.pose};
            if (t.fence) fence = t.fence;
        }
    }
    submit(layers, fence, parms->frame_index, static_cast<uint32_t>(std::max(parms->swap_interval, 1)));
}

int32_t submit_frame2(uint64_t mobile, const SubmitFrameDescription* frame) {
    if (!mobile || !frame || (frame->layer_count && !frame->layers)) return kErrorInvalidParameter;
    std::vector<AppLayer> layers;
    for (uint32_t i = 0; i < std::min(frame->layer_count, 16u); ++i) {
        const LayerHeader* header = frame->layers[i];
        if (!header) continue;
        AppLayer to;
        to.type = header->type;
        to.flags = header->flags;
        to.scale = header->colour_scale;
        to.src = header->src_blend, to.dst = header->dst_blend;
        switch (header->type) {
        case kLayerProjection: {
            const auto* l = reinterpret_cast<const LayerProjection*>(header);
            for (int eye = 0; eye < 2; ++eye) to.eye[eye] = {l->textures[eye].colour, l->textures[eye].index, &l->textures[eye].tex_from_tan, l->textures[eye].rect, nullptr, &l->head.pose};
            break;
        }
        case kLayerCylinder: {
            const auto* l = reinterpret_cast<const LayerCylinder*>(header);
            for (int eye = 0; eye < 2; ++eye)
                to.eye[eye] = {l->textures[eye].colour, l->textures[eye].index, &l->textures[eye].tex_from_tan, l->textures[eye].rect, &l->textures[eye].matrix, &l->head.pose};
            break;
        }
        case kLayerEquirect: {
            const auto* l = reinterpret_cast<const LayerEquirect*>(header);
            for (int eye = 0; eye < 2; ++eye) to.eye[eye] = {l->textures[eye].colour, l->textures[eye].index, &l->tex_from_tan, l->textures[eye].rect, &l->textures[eye].matrix, &l->head.pose};
            break;
        }
        case kLayerCube: {
            const auto* l = reinterpret_cast<const LayerCube*>(header);
            for (int eye = 0; eye < 2; ++eye) to.eye[eye] = {l->textures[eye].colour, l->textures[eye].index, &l->tex_from_tan, {0, 0, 1, 1}, nullptr, &l->head.pose};
            break;
        }
        case kLayerLoadingIcon: {
            const auto* l = reinterpret_cast<const LayerLoadingIcon*>(header);
            to.spin_speed = l->spin_speed, to.spin_scale = l->spin_scale;
            to.eye[0].chain = to.eye[1].chain = l->colour;
            to.eye[0].index = to.eye[1].index = l->index;
            break;
        }
        default: {
            static std::once_flag once;
            std::call_once(once, [&] { LOGW("vrapi", "layers of type %d are not known and left out", header->type); });
            continue;
        }
        }
        layers.push_back(to);
    }
    return submit(layers, frame->fence, static_cast<int64_t>(frame->frame_index), frame->swap_interval);
}

// --- properties ----------------------------------------------------------------------------------------

float refresh_rate() {
    float rate = 0;
    if (runtime().session.load() && XR_SUCCEEDED(XR_APP(xrGetDisplayRefreshRateFB)(runtime().session, &rate)) && rate > 1) return rate;
    return g_frames.predicted ? std::round(1e9f / static_cast<float>(g_frames.period.load())) : 72.0f;
}
std::vector<float> refresh_rates() {
    uint32_t n = 0;
    std::vector<float> rates;
    if (runtime().session.load() && XR_SUCCEEDED(XR_APP(xrEnumerateDisplayRefreshRatesFB)(runtime().session, 0, &n, nullptr)) && n) {
        rates.resize(n);
        if (XR_FAILED(XR_APP(xrEnumerateDisplayRefreshRatesFB)(runtime().session, n, &n, rates.data()))) rates.clear();
        rates.resize(std::min<size_t>(n, rates.size()));
    }
    if (rates.empty()) rates.push_back(refresh_rate());
    return rates;
}
std::vector<int64_t> texture_formats() {
    std::lock_guard<std::recursive_mutex> held(runtime().lock);
    if (textures()) return textures()->formats();
    return {0x8C43, 0x8058, 0x881A};  // OpenGL ES: SRGB8_ALPHA8, RGBA8, RGBA16F
}

double system_property(int32_t property) {
    Runtime& rt = runtime();
    {
        std::lock_guard<std::recursive_mutex> held(rt.lock);
        if (rt.users) find_system();
    }
    Eyes eyes;
    uint32_t width, height;
    {
        std::lock_guard<std::mutex> held(g_info.lock);
        eyes = g_info.eyes, width = g_info.width ? g_info.width : 1440, height = g_info.height ? g_info.height : 1584;
    }
    switch (property) {
    case kPropDeviceType: return rt.go() ? kDeviceGo : kDeviceQuest;
    case kPropHeadsetType: return rt.go() ? kHeadsetGo : kHeadsetQuest;
    case kPropMaxSamples: return 4;
    case kPropPixelsWide: return width * 2.0;
    case kPropPixelsHigh: return height;
    case kPropRefreshRate: return refresh_rate();
    case kPropEyeWidth: return width;
    case kPropEyeHeight: return height;
    // Apps take it for both sides of both eyes: what the widest needs.
    case kPropFovX: return std::round(2 * kDegrees * std::max({-eyes.fov[0].angleLeft, eyes.fov[0].angleRight, -eyes.fov[1].angleLeft, eyes.fov[1].angleRight}));
    case kPropFovY: return std::round(2 * kDegrees * std::max({eyes.fov[0].angleUp, -eyes.fov[0].angleDown, eyes.fov[1].angleUp, -eyes.fov[1].angleDown}));
    case kPropVideoDecoderLimit: return 3840 * 2160;
    case kPropDominantHand: return 2;
    case kPropRefreshRateCount: return static_cast<double>(refresh_rates().size());
    case kPropFormatCount: return static_cast<double>(texture_formats().size());
    case kPropMultiview: case kPropSrgbLayers: return 1;
    default: return 0;  // no region, foveation or SD card
    }
}
int32_t property_int(const Java*, int32_t property) { return static_cast<int32_t>(system_property(property)); }
float property_float(const Java*, int32_t property) { return static_cast<float>(system_property(property)); }
const char* property_text(const Java*, int32_t property) { return property == kPropSdcardPath ? "/sdcard/" : ""; }
template <class T, class V>
int32_t put(const std::vector<V>& values, T* out, int32_t room) {
    const int32_t n = out ? std::min(room, static_cast<int32_t>(values.size())) : 0;
    for (int32_t i = 0; i < n; ++i) out[i] = static_cast<T>(values[static_cast<size_t>(i)]);
    return std::max(n, 0);
}
int32_t property_floats(const Java*, int32_t property, float* out, int32_t room) { return property == kPropRefreshRates ? put(refresh_rates(), out, room) : 0; }
int32_t property_longs(const Java*, int32_t property, int64_t* out, int32_t room) { return property == kPropFormats ? put(texture_formats(), out, room) : 0; }

double system_status(int32_t status) {
    switch (status) {
    case kStatusMounted: return g_frames.visible;
    case kStatusSystemUx: return g_frames.visible && !runtime().focused;
    case kStatusRecenterCount: return recenter_count();
    case kStatusFramesPerSecond: return refresh_rate() / static_cast<float>(g_frames.interval.load());
    case kStatusFrontBufferSrgb: return 1;
    default: return 0;
    }
}
int32_t status_int(const Java*, int32_t status) { return static_cast<int32_t>(system_status(status)); }
float status_float(const Java*, int32_t status) { return static_cast<float>(system_status(status)); }

void set_property(int32_t property, double value) {
    std::lock_guard<std::mutex> held(g_info.lock);
    g_info.properties[property] = value;
}
void set_property_int(const Java*, int32_t property, int32_t value) { set_property(property, value); }
void set_property_float(const Java*, int32_t property, float value) { set_property(property, value); }
bool get_property_int(const Java*, int32_t property, int32_t* out) {
    if (!out) return false;
    if (property == kActiveInputDevice) {
        *out = 2;  // the right controller
        return true;
    }
    std::lock_guard<std::mutex> held(g_info.lock);
    const auto it = g_info.properties.find(property);
    *out = it == g_info.properties.end() ? 0 : static_cast<int32_t>(it->second);
    return it != g_info.properties.end();
}
int32_t set_refresh_rate(uint64_t mobile, float rate) {
    if (!mobile) return kErrorInvalidParameter;
    return XR_SUCCEEDED(XR_APP(xrRequestDisplayRefreshRateFB)(runtime().session, rate)) ? kSuccess : kErrorInvalidParameter;
}

// --- boundary --------------------------------------------------------------------------------------------

// Half the size of the play area; false: there is none.
bool play_area(XrExtent2Df* half, XrPosef* in_app) {
    if (!runtime().session.load() || XR_APP(xrGetReferenceSpaceBoundsRect)(runtime().session, XR_REFERENCE_SPACE_TYPE_STAGE, half) != XR_SUCCESS || !(half->width > 0) || !(half->height > 0))
        return false;
    half->width /= 2, half->height /= 2;
    *in_app = compose(inverse(tracking_base()), space_in_local(kSpaceStage, kIdentity));
    return true;
}
int32_t boundary_geometry(uint64_t mobile, uint32_t room, uint32_t* count, Vector3* points) {
    if (!mobile || !count) return kErrorInvalidParameter;
    XrExtent2Df half;
    XrPosef pose;
    *count = 0;
    if (!play_area(&half, &pose)) return kSuccessBoundaryInvalid;
    const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    *count = !points || !room ? 4 : std::min(room, 4u);
    for (uint32_t i = 0; points && room && i < *count; ++i) {
        const XrVector3f p = compose(pose, {{0, 0, 0, 1}, {corners[i][0] * half.width, 0, corners[i][1] * half.height}}).position;
        points[i] = {p.x, p.y, p.z};
    }
    return kSuccess;
}
int32_t boundary_box(uint64_t mobile, Pose* pose, Vector3* scale) {
    if (!mobile || !pose || !scale) return kErrorInvalidParameter;
    XrExtent2Df half;
    XrPosef at;
    if (!play_area(&half, &at)) {
        *pose = from_xr(kIdentity), *scale = {0, 0, 0};
        return kSuccessBoundaryInvalid;
    }
    *pose = from_xr(at);
    *scale = {half.width, 1.25f, half.height};
    return kSuccess;
}
int32_t test_boundary(const XrVector3f& point, bool* inside, BoundaryTrigger* result) {
    XrExtent2Df half;
    XrPosef pose;
    if (!play_area(&half, &pose)) {
        if (inside) *inside = true;
        if (result) *result = {};
        return kSuccessBoundaryInvalid;
    }
    const XrVector3f p = compose(inverse(pose), {{0, 0, 0, 1}, point}).position;
    const bool in = std::fabs(p.x) <= half.width && std::fabs(p.z) <= half.height;
    if (inside) *inside = in;
    if (!result) return kSuccess;
    XrVector3f closest{std::clamp(p.x, -half.width, half.width), p.y, std::clamp(p.z, -half.height, half.height)}, normal{0, 0, 0};  // the normal points inwards
    const float to_x = half.width - std::fabs(p.x), to_z = half.height - std::fabs(p.z);
    if (in ? to_x < to_z : to_x < 0) closest.x = std::copysign(half.width, p.x), normal.x = -std::copysign(1.0f, p.x);
    else closest.z = std::copysign(half.height, p.z), normal.z = -std::copysign(1.0f, p.z);
    const float distance = detail::length({closest.x - p.x, 0, closest.z - p.z});
    const XrVector3f c = compose(pose, {{0, 0, 0, 1}, closest}).position, n = rotate(pose.orientation, normal);
    *result = {{c.x, c.y, c.z}, {n.x, n.y, n.z}, distance, !in || distance < 0.2f};
    return kSuccess;
}
int32_t point_in_boundary(uint64_t mobile, float x, float y, float z, bool* inside, BoundaryTrigger* result) {
    return mobile && inside ? test_boundary({x, y, z}, inside, result) : kErrorInvalidParameter;
}
int32_t boundary_trigger(uint64_t mobile, int32_t device, BoundaryTrigger* result) {
    if (!mobile || !result || device < 0 || device > 2) return kErrorInvalidParameter;
    // The PC's runtime watches the controllers itself.
    const Tracking head = predicted_tracking(mobile, 0);
    const Vector3& p = head.head.pose.position;
    return test_boundary({p.x, p.y, p.z}, nullptr, result);
}
int32_t boundary_visible(uint64_t mobile, bool* visible) {
    if (!mobile || !visible) return kErrorInvalidParameter;
    *visible = false;
    return kSuccess;
}

// --- the rest -----------------------------------------------------------------------------------------------

int32_t accept(uint64_t, uint64_t, uint64_t) { return kSuccess; }
bool show_system_ui(const Java*, int32_t type) {
    // The menus are the PC runtime's, which has its own button for them.
    LOGI("vrapi", "vrapi_ShowSystemUI(%d)", type);
    if (type == 1) ask_to_finish();  // the dialog that asks whether to leave the app
    return true;
}
bool show_system_ui_with(const Java* java, int32_t type, const char*) { return show_system_ui(java, type); }
void show_fatal_error(const Java*, const char* title, const char* message, const char* file, uint32_t line) {
    LOGE("vrapi", "%s: %s (%s:%u)", title ? title : "", message ? message : "", file ? file : "", line);
}
const char* version_text() { return "1.1.50.0 axrb"; }

}  // namespace

// --- vrapi_runtime.h -----------------------------------------------------------------------------------------

Runtime& runtime() {
    static Runtime r;
    return r;
}

// CLOCK_MONOTONIC, as the app's own clock.
double seconds_now() { return static_cast<double>(monotonic_ns()) * 1e-9; }
XrTime xr_time(double seconds) {
    const int64_t ns = seconds > 0 ? static_cast<int64_t>(seconds * 1e9) : monotonic_ns();
    const int64_t spec[2] = {ns / 1000000000, ns % 1000000000};
    XrTime time = 0;
    return XR_SUCCEEDED(XR_APP(xrConvertTimespecTimeToTimeKHR)(runtime().instance, reinterpret_cast<const Timespec*>(spec), &time)) ? time : ns;
}
double seconds_of(XrTime time) {
    int64_t spec[2]{};
    if (XR_FAILED(XR_APP(xrConvertTimeToTimespecTimeKHR)(runtime().instance, time, reinterpret_cast<Timespec*>(spec)))) return static_cast<double>(time) * 1e-9;
    return static_cast<double>(spec[0]) + static_cast<double>(spec[1]) * 1e-9;
}

XrPosef tracking_base() {
    std::lock_guard<std::mutex> held(g_space.lock);
    return g_space.transform ? *g_space.transform : space_in_local(g_space.space, g_space.recentered);
}

bool locate(XrSpace space, double seconds, RigidBodyPose* out, uint32_t* status) {
    Runtime& rt = runtime();
    XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation at{XR_TYPE_SPACE_LOCATION, &velocity};
    const double now = seconds_now();
    *out = {};
    out->pose.orientation.w = 1;
    out->time = seconds > 0 ? seconds : now;
    out->prediction = std::max(0.0, out->time - now);
    *status = 0;
    if (!space || !rt.local || XR_FAILED(XR_APP(xrLocateSpace)(space, rt.local, xr_time(seconds), &at))) return false;
    const XrPosef to_app = inverse(tracking_base());
    const auto turned = [&](const XrVector3f& v) {
        const XrVector3f t = rotate(to_app.orientation, v);
        return Vector3{t.x, t.y, t.z};
    };
    const auto has = [&](XrSpaceLocationFlags bit, uint32_t as) { *status |= at.locationFlags & bit ? as : 0; };
    has(XR_SPACE_LOCATION_ORIENTATION_VALID_BIT, kOrientationValid);
    has(XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT, kOrientationTracked);
    has(XR_SPACE_LOCATION_POSITION_VALID_BIT, kPositionValid);
    has(XR_SPACE_LOCATION_POSITION_TRACKED_BIT, kPositionTracked);
    if (!(*status & kOrientationValid)) at.pose.orientation = {0, 0, 0, 1};
    if (!(*status & kPositionValid)) at.pose.position = {0, 0, 0};
    out->pose = from_xr(compose(to_app, at.pose));
    if (velocity.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) out->linear_velocity = turned(velocity.linearVelocity);
    if (velocity.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) out->angular_velocity = turned(velocity.angularVelocity);
    return true;
}

uint8_t recenter_count() { return g_space.recenters; }

}  // namespace axrb::hle::vrapi

namespace axrb::hle::xr {

void register_libvrapi() {
    using namespace vrapi;
    HostLibrary& lib = host_library("libvrapi.so");
    lib.fn<&version_text>("vrapi_GetVersionString");
    lib.fn<&seconds_now>("vrapi_GetTimeInSeconds");
    lib.fn<&initialize>("vrapi_Initialize");
    lib.fn<&vrapi::shutdown>("vrapi_Shutdown");
    lib.fn<&enter>("vrapi_EnterVrMode");
    lib.fn<&leave>("vrapi_LeaveVrMode");
    lib.fn<&predicted_display_time>("vrapi_GetPredictedDisplayTime");
    lib.fn<&predicted_tracking>("vrapi_GetPredictedTracking");
    lib.fn<&predicted_tracking2>("vrapi_GetPredictedTracking2");
    lib.fn<&get_space>("vrapi_GetTrackingSpace");
    lib.fn<&set_space>("vrapi_SetTrackingSpace");
    lib.fn<&locate_space>("vrapi_LocateTrackingSpace");
    lib.fn<&get_transform>("vrapi_GetTrackingTransform");
    lib.fn<&set_transform>("vrapi_SetTrackingTransform");
    lib.fn<&recenter>("vrapi_RecenterPose");
    lib.fn<&create_chain1>("vrapi_CreateTextureSwapChain");
    lib.fn<&create_chain2>("vrapi_CreateTextureSwapChain2");
    lib.fn<&create_chain3>("vrapi_CreateTextureSwapChain3");
    lib.fn<&create_surface>("vrapi_CreateAndroidSurfaceSwapChain");
    lib.fn<&destroy_texture_chain>("vrapi_DestroyTextureSwapChain");
    lib.fn<&chain_length>("vrapi_GetTextureSwapChainLength");
    lib.fn<&chain_texture>("vrapi_GetTextureSwapChainHandle");
    lib.fn<&set_chain_texture>("vrapi_SetTextureSwapChainHandle");
    lib.fn<&chain_image>("vrapi_GetTextureSwapChainBufferVulkan");
    lib.fn<&chain_surface>("vrapi_GetTextureSwapChainAndroidSurface");
    lib.fn<&instance_extensions>("vrapi_GetInstanceExtensionsVulkan");
    lib.fn<&device_extensions>("vrapi_GetDeviceExtensionsVulkan");
    lib.fn<&create_system_vulkan>("vrapi_CreateSystemVulkan");
    lib.fn<&destroy_system_vulkan>("vrapi_DestroySystemVulkan");
    lib.fn<&submit_frame>("vrapi_SubmitFrame");
    lib.fn<&submit_frame2>("vrapi_SubmitFrame2");
    lib.fn<&property_int>("vrapi_GetSystemPropertyInt");
    lib.fn<&property_float>("vrapi_GetSystemPropertyFloat");
    lib.fn<&property_floats>("vrapi_GetSystemPropertyFloatArray");
    lib.fn<&property_longs>("vrapi_GetSystemPropertyInt64Array");
    lib.fn<&property_text>("vrapi_GetSystemPropertyString");
    lib.fn<&status_int>("vrapi_GetSystemStatusInt");
    lib.fn<&status_float>("vrapi_GetSystemStatusFloat");
    lib.fn<&set_property_int>("vrapi_SetPropertyInt");
    lib.fn<&set_property_float>("vrapi_SetPropertyFloat");
    lib.fn<&get_property_int>("vrapi_GetPropertyInt");
    lib.fn<&set_refresh_rate>("vrapi_SetDisplayRefreshRate");
    lib.fn<&boundary_geometry>("vrapi_GetBoundaryGeometry");
    lib.fn<&boundary_box>("vrapi_GetBoundaryOrientedBoundingBox");
    lib.fn<&point_in_boundary>("vrapi_TestPointIsInBoundary");
    lib.fn<&boundary_trigger>("vrapi_GetBoundaryTriggerState");
    lib.fn<&boundary_visible>("vrapi_GetBoundaryVisible");
    // Hints about a Quest's clocks and compositor.
    for (const char* name : {"vrapi_RequestBoundaryVisible", "vrapi_SetClockLevels", "vrapi_SetPerfThread", "vrapi_SetExtraLatencyMode"}) lib.fn<&accept>(name);
    lib.fn<&show_system_ui>("vrapi_ShowSystemUI");
    lib.fn<&show_system_ui_with>("vrapi_ShowSystemUIWithExtra");
    lib.fn<&show_fatal_error>("vrapi_ShowFatalError");
    register_input(lib);
}

}  // namespace axrb::hle::xr
