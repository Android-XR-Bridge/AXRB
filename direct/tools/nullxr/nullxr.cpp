// A headless OpenXR runtime for measurements and tests: a fixed headset and
// two controllers, Vulkan swapchains whose images nobody shows, frames paced
// by a timer. Games run their whole XR loop against it without SteamVR or a
// headset, so frame times depend only on the game and on AXRB.
//
//   XR_RUNTIME_JSON=<dir>/axrb_nullxr.json
//   AXRB_NULLXR_HZ=<rate>       frame pacing of xrWaitFrame (default 90)
//   AXRB_NULLXR_SIZE=<w>x<h>    recommended eye image size (default 2064x2208)
//   AXRB_NULLXR_HIDE=<name,...> extensions it does not list, as other runtimes lack them
//   AXRB_NULLXR_HANDS=1         adds XR_EXT_hand_tracking: two hands, index fingers pinching
//   AXRB_NULLXR_SEE_THROUGH=1   adds the blend mode ALPHA_BLEND
//   AXRB_NULLXR_LOG=1           notes on stderr, among them every haptic command
//   AXRB_NULLXR_PROBE=<x,y ...> with the log: the layers of each frame that differs
//                               from the last one, with their images' colours at these
//                               points (0..1 of the image's rectangle). Slow.
//
// Not a conformant runtime: it implements what Unity's and Unreal's Quest
// plugins use.

#define XR_USE_GRAPHICS_API_VULKAN 1
#define XR_USE_PLATFORM_WIN32 1
#define VK_NO_PROTOTYPES 1
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <unknwn.h>

#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

void note(const char* format, ...) {
    static const bool on = [] {
        const char* v = std::getenv("AXRB_NULLXR_LOG");
        return v && v[0] == '1';
    }();
    if (!on) return;
    va_list args;
    va_start(args, format);
    std::fputs("nullxr: ", stderr);
    std::vfprintf(stderr, format, args);
    std::fputc('\n', stderr);
    va_end(args);
}

// --- time ---------------------------------------------------------------------

int64_t qpc_frequency() {
    static const int64_t f = [] {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        return q.QuadPart;
    }();
    return f;
}
int64_t qpc_now() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}
XrTime qpc_to_time(int64_t t) {
    const int64_t f = qpc_frequency();
    return (t / f) * 1000000000 + (t % f) * 1000000000 / f;
}
int64_t time_to_qpc(XrTime t) {
    const int64_t f = qpc_frequency();
    return (t / 1000000000) * f + (t % 1000000000) * f / 1000000000;
}

// a * b / c for a >= 0 without the intermediate a * b, which overflows for
// long spans or a fast counter. Equal to the plain expression where that fits.
int64_t mul_div(int64_t a, int64_t b, int64_t c) { return (a / c) * b + (a % c) * b / c; }

// Rates the pacing arithmetic stays exact for: a frame period between 100 us
// and 100 s. Rejects NaN and infinity.
bool valid_rate(double hz) { return std::isfinite(hz) && hz >= 0.01 && hz <= 10000.0; }

double frame_hz() {
    static const double hz = [] {
        const char* v = std::getenv("AXRB_NULLXR_HZ");
        const double value = v ? std::atof(v) : 0.0;
        return valid_rate(value) ? value : 90.0;
    }();
    return hz;
}

// One waitable timer per thread that paces frames, closed when the thread ends.
struct FrameTimer {
    HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    FrameTimer() {
        // Before Windows 10 1803 there is no high resolution timer.
        if (!handle) handle = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }
    ~FrameTimer() {
        if (handle) CloseHandle(handle);
    }
    FrameTimer(const FrameTimer&) = delete;
    FrameTimer& operator=(const FrameTimer&) = delete;
};
// Sleeps for a span of the performance counter.
void wait_ticks(int64_t ticks) {
    if (ticks <= 0) return;
    thread_local FrameTimer timer;
    LARGE_INTEGER relative;
    relative.QuadPart = -mul_div(ticks, 10000000, qpc_frequency());  // 100 ns units
    if (timer.handle && SetWaitableTimer(timer.handle, &relative, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer.handle, INFINITE);
        return;
    }
    Sleep(static_cast<DWORD>(mul_div(ticks, 1000, qpc_frequency())));
}
void eye_size(uint32_t& width, uint32_t& height) {
    static const std::pair<uint32_t, uint32_t> size = [] {
        unsigned w = 0, h = 0;
        const char* v = std::getenv("AXRB_NULLXR_SIZE");
        if (!v || std::sscanf(v, "%ux%u", &w, &h) != 2 || !w || !h) w = 2064, h = 2208;
        return std::pair<uint32_t, uint32_t>(w, h);
    }();
    width = size.first;
    height = size.second;
}

// --- poses --------------------------------------------------------------------

XrQuaternionf mul(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrVector3f rotate(const XrQuaternionf& q, const XrVector3f& v) {
    const XrQuaternionf p{v.x, v.y, v.z, 0}, c{-q.x, -q.y, -q.z, q.w};
    const XrQuaternionf r = mul(mul(q, p), c);
    return {r.x, r.y, r.z};
}
// a then b: the pose of b's frame expressed through a (a * b).
XrPosef compose(const XrPosef& a, const XrPosef& b) {
    const XrVector3f t = rotate(a.orientation, b.position);
    return {mul(a.orientation, b.orientation), {a.position.x + t.x, a.position.y + t.y, a.position.z + t.z}};
}
XrPosef inverse(const XrPosef& p) {
    const XrQuaternionf c{-p.orientation.x, -p.orientation.y, -p.orientation.z, p.orientation.w};
    const XrVector3f t = rotate(c, p.position);
    return {c, {-t.x, -t.y, -t.z}};
}
constexpr XrPosef kIdentity{{0, 0, 0, 1}, {0, 0, 0}};
constexpr float kEyeHeight = 1.6f;
// World is the stage: the floor's centre.
constexpr XrPosef kHead{{0, 0, 0, 1}, {0, kEyeHeight, 0}};
constexpr XrPosef kHands[2] = {{{0, 0, 0, 1}, {-0.2f, 1.3f, -0.3f}}, {{0, 0, 0, 1}, {0.2f, 1.3f, -0.3f}}};

// --- objects ------------------------------------------------------------------

struct Instance {
    std::mutex lock;
    std::vector<std::string> paths{""};  // XrPath -> string; 0 is XR_NULL_PATH
    std::unordered_map<std::string, XrPath> path_ids;
    std::deque<XrEventDataBuffer> events;
    PFN_vkGetInstanceProcAddr vk_gipa = nullptr;
    VkInstance vk_instance = VK_NULL_HANDLE;  // made by xrCreateVulkanInstanceKHR
};
Instance* g_instance = nullptr;

struct Vk {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetImageMemoryRequirements requirements = nullptr;
    PFN_vkAllocateMemory allocate = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    PFN_vkBindImageMemory bind = nullptr;
    VkPhysicalDeviceMemoryProperties memory{};
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
};

struct Session {
    Vk vk;
    std::atomic<bool> running{false};
    int64_t next_frame = 0;  // qpc
    std::atomic<XrTime> display_time{0};
    std::atomic<float> refresh{0};
    std::mutex lock;
};
// The one session there can be; also what makes an XrSession handle valid.
std::atomic<Session*> g_session{nullptr};

enum class SpaceKind { Reference, Action };
struct Space {
    SpaceKind kind;
    XrReferenceSpaceType reference = XR_REFERENCE_SPACE_TYPE_LOCAL;
    int hand = -1;  // action spaces: 0 left, 1 right, -1 unbound
    XrPosef offset = kIdentity;
    Session* session = nullptr;
};

struct Swapchain {
    XrSwapchainCreateInfo info{};
    Session* session = nullptr;
    Vk vk;  // the device the images belong to, whatever becomes of the session
    std::vector<VkImage> images;
    std::vector<VkDeviceMemory> memory;
    uint32_t next = 0;
    std::deque<uint32_t> acquired;  // oldest first
    bool waited = false;            // the oldest acquired image was waited on
    bool acquired_once = false;     // static swapchains hand their image out once
    int64_t released = -1;          // the last image that came back
};

// The live spaces and swapchains. A session owns the ones made from it and
// takes them along when it goes, so a handle is valid while it is in here.
std::mutex g_objects;
std::unordered_set<Swapchain*> g_swapchains;
std::unordered_set<Space*> g_spaces;

Swapchain* live(XrSwapchain handle) {  // g_objects held
    Swapchain* chain = reinterpret_cast<Swapchain*>(handle);
    return g_swapchains.count(chain) ? chain : nullptr;
}
const Space* live(XrSpace handle) {  // g_objects held
    Space* space = reinterpret_cast<Space*>(handle);
    return g_spaces.count(space) ? space : nullptr;
}

// Returns the images and their memory to the swapchain's own device.
void release_images(Swapchain& chain) {
    const Vk& vk = chain.vk;
    for (VkImage image : chain.images) vk.destroy_image(vk.device, image, nullptr);
    for (VkDeviceMemory memory : chain.memory) vk.free_memory(vk.device, memory, nullptr);
    chain.images.clear();
    chain.memory.clear();
}

struct Action;
struct ActionSet {
    std::string name;
    std::vector<Action*> actions;  // the ones made from it, which go with it
};
struct Action {
    XrActionType type;
    std::string name;
    std::vector<XrPath> subaction_paths;
    ActionSet* set = nullptr;
};

// The live action sets and actions, under g_objects like the rest. The
// instance owns the sets and a set its actions, so a handle is valid while it
// is in here.
std::unordered_set<ActionSet*> g_action_sets;
std::unordered_set<Action*> g_actions;

ActionSet* live(XrActionSet handle) {  // g_objects held
    ActionSet* set = reinterpret_cast<ActionSet*>(handle);
    return g_action_sets.count(set) ? set : nullptr;
}
Action* live(XrAction handle) {  // g_objects held
    Action* action = reinterpret_cast<Action*>(handle);
    return g_actions.count(action) ? action : nullptr;
}

template <class T, class H>
T* from(H handle) {
    return reinterpret_cast<T*>(handle);
}
template <class H, class T>
H to(T* object) {
    return reinterpret_cast<H>(object);
}

void push_event(const void* event, size_t size) {
    XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
    std::memcpy(&buffer, event, std::min(size, sizeof buffer));
    if (!g_instance) return;
    std::lock_guard<std::mutex> held(g_instance->lock);
    g_instance->events.push_back(buffer);
}
void push_state(Session* session, XrSessionState state) {
    XrEventDataSessionStateChanged e{XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED};
    e.session = to<XrSession>(session);
    e.state = state;
    e.time = qpc_to_time(qpc_now());
    push_event(&e, sizeof e);
    note("session state %d", static_cast<int>(state));
}

XrPath path_of(const std::string& text) {
    std::lock_guard<std::mutex> held(g_instance->lock);
    auto it = g_instance->path_ids.find(text);
    if (it != g_instance->path_ids.end()) return it->second;
    g_instance->paths.push_back(text);
    const XrPath id = g_instance->paths.size() - 1;
    g_instance->path_ids.emplace(text, id);
    return id;
}
std::string path_text(XrPath path) {
    std::lock_guard<std::mutex> held(g_instance->lock);
    return path < g_instance->paths.size() ? g_instance->paths[path] : std::string();
}
int hand_of(XrPath path) {
    const std::string text = path_text(path);
    if (text.rfind("/user/hand/left", 0) == 0) return 0;
    if (text.rfind("/user/hand/right", 0) == 0) return 1;
    return -1;
}

// Two-call idiom for arrays.
template <class T>
XrResult fill(uint32_t capacity, uint32_t* count, T* out, const T* values, uint32_t n) {
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    *count = n;
    if (!capacity) return XR_SUCCESS;
    if (capacity < n) return XR_ERROR_SIZE_INSUFFICIENT;
    for (uint32_t i = 0; i < n; ++i) out[i] = values[i];
    return XR_SUCCESS;
}
XrResult fill_text(uint32_t capacity, uint32_t* count, char* out, const std::string& text) {
    const uint32_t n = static_cast<uint32_t>(text.size()) + 1;
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    *count = n;
    if (!capacity) return XR_SUCCESS;
    if (capacity < n) return XR_ERROR_SIZE_INSUFFICIENT;
    std::memcpy(out, text.c_str(), n);
    return XR_SUCCESS;
}

// --- instance -----------------------------------------------------------------

struct Extension {
    const char* name;
    uint32_t version;
};
const Extension kExtensions[] = {
    {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME, XR_KHR_vulkan_enable_SPEC_VERSION},
    {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_KHR_vulkan_enable2_SPEC_VERSION},
    {XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME, XR_KHR_win32_convert_performance_counter_time_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME, XR_KHR_composition_layer_depth_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME, XR_KHR_composition_layer_cylinder_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_CUBE_EXTENSION_NAME, XR_KHR_composition_layer_cube_SPEC_VERSION},
    {XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME, XR_KHR_composition_layer_equirect2_SPEC_VERSION},
    {XR_KHR_VISIBILITY_MASK_EXTENSION_NAME, XR_KHR_visibility_mask_SPEC_VERSION},
    {XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME, XR_FB_display_refresh_rate_SPEC_VERSION},
    {XR_FB_COLOR_SPACE_EXTENSION_NAME, XR_FB_color_space_SPEC_VERSION},
    {XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME, XR_EXT_performance_settings_SPEC_VERSION},
};

bool has_hands() {
    const char* v = std::getenv("AXRB_NULLXR_HANDS");
    return v && v[0] == '1';
}
std::vector<Extension> extensions() {
    std::vector<Extension> all(std::begin(kExtensions), std::end(kExtensions));
    if (has_hands()) all.push_back({XR_EXT_HAND_TRACKING_EXTENSION_NAME, XR_EXT_hand_tracking_SPEC_VERSION});
    const char* v = std::getenv("AXRB_NULLXR_HIDE");
    const std::string hidden = "," + std::string(v ? v : "") + ",";
    std::erase_if(all, [&](const Extension& e) { return hidden.find("," + std::string(e.name) + ",") != std::string::npos; });
    return all;
}

XrResult XRAPI_CALL EnumerateInstanceExtensionProperties(const char*, uint32_t capacity, uint32_t* count, XrExtensionProperties* out) {
    const std::vector<Extension> all = extensions();
    const uint32_t n = static_cast<uint32_t>(all.size());
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    *count = n;
    if (!capacity) return XR_SUCCESS;
    if (capacity < n) return XR_ERROR_SIZE_INSUFFICIENT;
    for (uint32_t i = 0; i < n; ++i) {
        std::strncpy(out[i].extensionName, all[i].name, XR_MAX_EXTENSION_NAME_SIZE - 1);
        out[i].extensionName[XR_MAX_EXTENSION_NAME_SIZE - 1] = 0;
        out[i].extensionVersion = all[i].version;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateApiLayerProperties(uint32_t, uint32_t* count, XrApiLayerProperties*) {
    if (count) *count = 0;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL CreateInstance(const XrInstanceCreateInfo* info, XrInstance* out) {
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (g_instance) return XR_ERROR_LIMIT_REACHED;
    g_instance = new Instance();
    *out = to<XrInstance>(g_instance);
    note("instance for %s", info->applicationInfo.applicationName);
    return XR_SUCCESS;
}
void destroy_session(Session* session);
void destroy_action_sets();
XrResult XRAPI_CALL DestroyInstance(XrInstance handle) {
    if (!g_instance || from<Instance>(handle) != g_instance) return XR_ERROR_HANDLE_INVALID;
    // A session the application left behind goes with its instance, and so
    // do its action sets with their actions.
    if (Session* session = g_session.exchange(nullptr)) destroy_session(session);
    destroy_action_sets();
    delete g_instance;
    g_instance = nullptr;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetInstanceProperties(XrInstance, XrInstanceProperties* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->runtimeVersion = XR_MAKE_VERSION(1, 0, 0);
    std::strncpy(out->runtimeName, "AXRB null runtime", XR_MAX_RUNTIME_NAME_SIZE - 1);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL PollEvent(XrInstance, XrEventDataBuffer* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> held(g_instance->lock);
    if (g_instance->events.empty()) return XR_EVENT_UNAVAILABLE;
    *out = g_instance->events.front();
    g_instance->events.pop_front();
    return XR_SUCCESS;
}
XrResult XRAPI_CALL ResultToString(XrInstance, XrResult value, char buffer[XR_MAX_RESULT_STRING_SIZE]) {
    std::snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_RESULT_%d", static_cast<int>(value));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL StructureTypeToString(XrInstance, XrStructureType value, char buffer[XR_MAX_STRUCTURE_NAME_SIZE]) {
    std::snprintf(buffer, XR_MAX_STRUCTURE_NAME_SIZE, "XR_TYPE_%d", static_cast<int>(value));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetSystem(XrInstance, const XrSystemGetInfo* info, XrSystemId* out) {
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (info->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) return XR_ERROR_FORM_FACTOR_UNSUPPORTED;
    *out = 1;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetSystemProperties(XrInstance, XrSystemId, XrSystemProperties* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    uint32_t width, height;
    eye_size(width, height);
    out->systemId = 1;
    out->vendorId = 0x4158;
    std::strncpy(out->systemName, "AXRB null headset", XR_MAX_SYSTEM_NAME_SIZE - 1);
    out->graphicsProperties.maxSwapchainImageWidth = 8192;
    out->graphicsProperties.maxSwapchainImageHeight = 8192;
    out->graphicsProperties.maxLayerCount = 16;
    out->trackingProperties.orientationTracking = XR_TRUE;
    out->trackingProperties.positionTracking = XR_TRUE;
    // Extension structures in the chain keep the caller's zeros (unsupported).
    for (auto* next = static_cast<XrBaseOutStructure*>(out->next); next; next = next->next)
        if (next->type == XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT)
            reinterpret_cast<XrSystemHandTrackingPropertiesEXT*>(next)->supportsHandTracking = has_hands();
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateEnvironmentBlendModes(XrInstance, XrSystemId, XrViewConfigurationType, uint32_t capacity, uint32_t* count,
                                                   XrEnvironmentBlendMode* out) {
    const XrEnvironmentBlendMode modes[] = {XR_ENVIRONMENT_BLEND_MODE_OPAQUE, XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND};
    const char* v = std::getenv("AXRB_NULLXR_SEE_THROUGH");
    return fill(capacity, count, out, modes, v && v[0] == '1' ? 2 : 1);
}
XrResult XRAPI_CALL EnumerateViewConfigurations(XrInstance, XrSystemId, uint32_t capacity, uint32_t* count, XrViewConfigurationType* out) {
    const XrViewConfigurationType types[] = {XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
    return fill(capacity, count, out, types, 1);
}
XrResult XRAPI_CALL GetViewConfigurationProperties(XrInstance, XrSystemId, XrViewConfigurationType type, XrViewConfigurationProperties* out) {
    if (type != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    out->viewConfigurationType = type;
    out->fovMutable = XR_FALSE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateViewConfigurationViews(XrInstance, XrSystemId, XrViewConfigurationType type, uint32_t capacity, uint32_t* count,
                                                    XrViewConfigurationView* out) {
    if (type != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    *count = 2;
    if (!capacity) return XR_SUCCESS;
    if (capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
    uint32_t width, height;
    eye_size(width, height);
    for (int i = 0; i < 2; ++i) {
        out[i].recommendedImageRectWidth = width;
        out[i].maxImageRectWidth = 8192;
        out[i].recommendedImageRectHeight = height;
        out[i].maxImageRectHeight = 8192;
        out[i].recommendedSwapchainSampleCount = 1;
        out[i].maxSwapchainSampleCount = 4;
    }
    return XR_SUCCESS;
}

XrResult XRAPI_CALL StringToPath(XrInstance, const char* text, XrPath* out) {
    if (!text || !out) return XR_ERROR_VALIDATION_FAILURE;
    *out = path_of(text);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL PathToString(XrInstance, XrPath path, uint32_t capacity, uint32_t* count, char* out) {
    const std::string text = path_text(path);
    if (text.empty()) return XR_ERROR_PATH_INVALID;
    return fill_text(capacity, count, out, text);
}

// --- Vulkan ---------------------------------------------------------------------

PFN_vkGetInstanceProcAddr system_vulkan() {
    static const PFN_vkGetInstanceProcAddr gipa = [] {
        HMODULE m = LoadLibraryW(L"vulkan-1.dll");
        return m ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(m, "vkGetInstanceProcAddr")) : nullptr;
    }();
    return gipa;
}

XrResult XRAPI_CALL GetVulkanGraphicsRequirements2KHR(XrInstance, XrSystemId, XrGraphicsRequirementsVulkanKHR* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->minApiVersionSupported = XR_MAKE_VERSION(1, 0, 0);
    out->maxApiVersionSupported = XR_MAKE_VERSION(1, 4, 0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetVulkanInstanceExtensionsKHR(XrInstance, XrSystemId, uint32_t capacity, uint32_t* count, char* out) {
    return fill_text(capacity, count, out, "");
}
XrResult XRAPI_CALL GetVulkanDeviceExtensionsKHR(XrInstance, XrSystemId, uint32_t capacity, uint32_t* count, char* out) {
    return fill_text(capacity, count, out, "");
}
XrResult first_physical_device(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice* out) {
    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    uint32_t n = 0;
    if (!enumerate || enumerate(instance, &n, nullptr) != VK_SUCCESS || !n) return XR_ERROR_RUNTIME_FAILURE;
    std::vector<VkPhysicalDevice> devices(n);
    enumerate(instance, &n, devices.data());
    *out = devices[0];
    // A discrete GPU when there are several.
    for (uint32_t i = 0; properties && i < n; ++i) {
        VkPhysicalDeviceProperties p{};
        properties(devices[i], &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            *out = devices[i];
            break;
        }
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetVulkanGraphicsDeviceKHR(XrInstance, XrSystemId, VkInstance instance, VkPhysicalDevice* out) {
    PFN_vkGetInstanceProcAddr gipa = g_instance->vk_gipa ? g_instance->vk_gipa : system_vulkan();
    return gipa ? first_physical_device(gipa, instance, out) : XR_ERROR_RUNTIME_FAILURE;
}
XrResult XRAPI_CALL GetVulkanGraphicsDevice2KHR(XrInstance instance, const XrVulkanGraphicsDeviceGetInfoKHR* info, VkPhysicalDevice* out) {
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    return GetVulkanGraphicsDeviceKHR(instance, info->systemId, info->vulkanInstance, out);
}
XrResult XRAPI_CALL CreateVulkanInstanceKHR(XrInstance, const XrVulkanInstanceCreateInfoKHR* info, VkInstance* out, VkResult* result) {
    if (!info || !out || !result || !info->pfnGetInstanceProcAddr) return XR_ERROR_VALIDATION_FAILURE;
    g_instance->vk_gipa = info->pfnGetInstanceProcAddr;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(info->pfnGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!create) return XR_ERROR_RUNTIME_FAILURE;
    *result = create(info->vulkanCreateInfo, info->vulkanAllocator, out);
    if (*result == VK_SUCCESS) g_instance->vk_instance = *out;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL CreateVulkanDeviceKHR(XrInstance, const XrVulkanDeviceCreateInfoKHR* info, VkDevice* out, VkResult* result) {
    if (!info || !out || !result || !info->pfnGetInstanceProcAddr) return XR_ERROR_VALIDATION_FAILURE;
    PFN_vkCreateDevice create = nullptr;
    if (g_instance->vk_instance)
        create = reinterpret_cast<PFN_vkCreateDevice>(info->pfnGetInstanceProcAddr(g_instance->vk_instance, "vkCreateDevice"));
    if (!create) {
        // The application's own instance: the system loader's export dispatches by the physical device.
        HMODULE m = LoadLibraryW(L"vulkan-1.dll");
        create = m ? reinterpret_cast<PFN_vkCreateDevice>(GetProcAddress(m, "vkCreateDevice")) : nullptr;
    }
    if (!create) return XR_ERROR_RUNTIME_FAILURE;
    *result = create(info->vulkanPhysicalDevice, info->vulkanCreateInfo, info->vulkanAllocator, out);
    return XR_SUCCESS;
}

// --- session ------------------------------------------------------------------

XrResult XRAPI_CALL CreateSession(XrInstance, const XrSessionCreateInfo* info, XrSession* out) {
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (g_session) return XR_ERROR_LIMIT_REACHED;
    const XrGraphicsBindingVulkanKHR* binding = nullptr;
    for (auto* s = static_cast<const XrBaseInStructure*>(info->next); s; s = s->next)
        if (s->type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) binding = reinterpret_cast<const XrGraphicsBindingVulkanKHR*>(s);
    if (!binding || !binding->instance || !binding->physicalDevice || !binding->device) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    auto session = std::make_unique<Session>();
    Vk& vk = session->vk;
    vk.instance = binding->instance;
    vk.physical = binding->physicalDevice;
    vk.device = binding->device;
    PFN_vkGetInstanceProcAddr gipa = g_instance->vk_gipa ? g_instance->vk_gipa : system_vulkan();
    if (!gipa) return XR_ERROR_RUNTIME_FAILURE;
    vk.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(vk.instance, "vkGetDeviceProcAddr"));
    auto memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(vk.instance, "vkGetPhysicalDeviceMemoryProperties"));
    if (!vk.gdpa || !memory) return XR_ERROR_RUNTIME_FAILURE;
    memory(vk.physical, &vk.memory);
    vk.create_image = reinterpret_cast<PFN_vkCreateImage>(vk.gdpa(vk.device, "vkCreateImage"));
    vk.destroy_image = reinterpret_cast<PFN_vkDestroyImage>(vk.gdpa(vk.device, "vkDestroyImage"));
    vk.requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(vk.gdpa(vk.device, "vkGetImageMemoryRequirements"));
    vk.allocate = reinterpret_cast<PFN_vkAllocateMemory>(vk.gdpa(vk.device, "vkAllocateMemory"));
    vk.free_memory = reinterpret_cast<PFN_vkFreeMemory>(vk.gdpa(vk.device, "vkFreeMemory"));
    vk.bind = reinterpret_cast<PFN_vkBindImageMemory>(vk.gdpa(vk.device, "vkBindImageMemory"));
    if (!vk.create_image || !vk.destroy_image || !vk.requirements || !vk.allocate || !vk.free_memory || !vk.bind)
        return XR_ERROR_RUNTIME_FAILURE;
    vk.family = binding->queueFamilyIndex;
    if (auto queue = reinterpret_cast<PFN_vkGetDeviceQueue>(vk.gdpa(vk.device, "vkGetDeviceQueue"))) queue(vk.device, vk.family, binding->queueIndex, &vk.queue);
    session->refresh = static_cast<float>(frame_hz());
    Session* none = nullptr;
    if (!g_session.compare_exchange_strong(none, session.get())) return XR_ERROR_LIMIT_REACHED;
    Session* made = session.release();
    *out = to<XrSession>(made);
    push_state(made, XR_SESSION_STATE_IDLE);
    push_state(made, XR_SESSION_STATE_READY);
    return XR_SUCCESS;
}
// Whether the handle names the live session.
Session* live(XrSession handle) {
    Session* session = from<Session>(handle);
    return session && session == g_session.load() ? session : nullptr;
}
// Frees a session that g_session no longer names, with everything made from it.
void destroy_session(Session* session) {
    std::vector<Swapchain*> chains;
    std::vector<Space*> spaces;
    {
        std::lock_guard<std::mutex> held(g_objects);
        std::erase_if(g_swapchains, [&](Swapchain* chain) {
            if (chain->session != session) return false;
            chains.push_back(chain);
            return true;
        });
        std::erase_if(g_spaces, [&](Space* space) {
            if (space->session != session) return false;
            spaces.push_back(space);
            return true;
        });
    }
    for (Swapchain* chain : chains) {
        release_images(*chain);
        delete chain;
    }
    for (Space* space : spaces) delete space;
    if (!chains.empty() || !spaces.empty()) note("session took %zu swapchains and %zu spaces along", chains.size(), spaces.size());
    if (g_instance) {
        // Its queued events would name a later session at the same address.
        const XrSession handle = to<XrSession>(session);
        std::lock_guard<std::mutex> held(g_instance->lock);
        std::erase_if(g_instance->events, [&](const XrEventDataBuffer& event) {
            if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
                return reinterpret_cast<const XrEventDataSessionStateChanged&>(event).session == handle;
            if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED)
                return reinterpret_cast<const XrEventDataInteractionProfileChanged&>(event).session == handle;
            return false;
        });
    }
    delete session;
}
XrResult XRAPI_CALL DestroySession(XrSession handle) {
    Session* session = from<Session>(handle);
    Session* expected = session;
    if (!session || !g_session.compare_exchange_strong(expected, nullptr)) return XR_ERROR_HANDLE_INVALID;
    destroy_session(session);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL BeginSession(XrSession handle, const XrSessionBeginInfo*) {
    Session* session = live(handle);
    if (!session) return XR_ERROR_HANDLE_INVALID;
    session->running = true;
    push_state(session, XR_SESSION_STATE_SYNCHRONIZED);
    push_state(session, XR_SESSION_STATE_VISIBLE);
    push_state(session, XR_SESSION_STATE_FOCUSED);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EndSession(XrSession handle) {
    Session* session = live(handle);
    if (!session) return XR_ERROR_HANDLE_INVALID;
    session->running = false;
    push_state(session, XR_SESSION_STATE_IDLE);
    push_state(session, XR_SESSION_STATE_EXITING);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL RequestExitSession(XrSession handle) {
    Session* session = live(handle);
    if (!session) return XR_ERROR_HANDLE_INVALID;
    push_state(session, XR_SESSION_STATE_VISIBLE);
    push_state(session, XR_SESSION_STATE_SYNCHRONIZED);
    push_state(session, XR_SESSION_STATE_STOPPING);
    return XR_SUCCESS;
}

XrResult XRAPI_CALL WaitFrame(XrSession handle, const XrFrameWaitInfo*, XrFrameState* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    Session* session = live(handle);
    if (!session) return XR_ERROR_HANDLE_INVALID;
    const float refresh = session->refresh;  // one rate for the whole frame
    const int64_t period = std::max<int64_t>(static_cast<int64_t>(static_cast<double>(qpc_frequency()) / refresh), 1);
    int64_t due;
    {
        std::lock_guard<std::mutex> held(session->lock);
        const int64_t now = qpc_now();
        if (session->next_frame < now - period) session->next_frame = now;
        session->next_frame += period;
        due = session->next_frame;
    }
    wait_ticks(due - qpc_now());
    out->predictedDisplayTime = qpc_to_time(due + period);
    out->predictedDisplayPeriod = static_cast<XrDuration>(1e9 / refresh);
    out->shouldRender = XR_TRUE;
    session->display_time = out->predictedDisplayTime;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL BeginFrame(XrSession, const XrFrameBeginInfo*) { return XR_SUCCESS; }

// --- probing layers -------------------------------------------------------------

const std::vector<std::pair<float, float>>& probe_points() {
    static const std::vector<std::pair<float, float>> points = [] {
        std::vector<std::pair<float, float>> out;
        const char* at = std::getenv("AXRB_NULLXR_PROBE");
        float x, y;
        int used = 0;
        for (; at && std::sscanf(at, " %f,%f%n", &x, &y, &used) == 2; at += used)
            if (x >= 0 && x < 1 && y >= 0 && y < 1) out.emplace_back(x, y);
        return out;
    }();
    return points;
}

// The colours of an image at the probe points as " rrggbbaa" each, or what is wrong.
std::string probe(const XrSwapchainSubImage& sub) {
    std::lock_guard<std::mutex> held(g_objects);
    Swapchain* chain = live(sub.swapchain);
    if (!chain) return " not a swapchain";
    if (chain->released < 0) return " nothing released";
    const XrRect2Di& r = sub.imageRect;
    if (r.offset.x < 0 || r.offset.y < 0 || r.extent.width <= 0 || r.extent.height <= 0 ||
        static_cast<uint32_t>(r.offset.x + r.extent.width) > chain->info.width || static_cast<uint32_t>(r.offset.y + r.extent.height) > chain->info.height ||
        sub.imageArrayIndex >= chain->info.arraySize)
        return " a rectangle outside of the image";
    const int64_t format = chain->info.format;
    const bool bgra = format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_B8G8R8A8_UNORM;
    if (!bgra && format != VK_FORMAT_R8G8B8A8_SRGB && format != VK_FORMAT_R8G8B8A8_UNORM) return " a format that is not probed";
    const Vk& vk = chain->vk;
#define VK_FN(name) const auto name = reinterpret_cast<PFN_vk##name>(vk.gdpa(vk.device, "vk" #name))
    VK_FN(CreateBuffer); VK_FN(DestroyBuffer); VK_FN(GetBufferMemoryRequirements); VK_FN(BindBufferMemory); VK_FN(MapMemory);
    VK_FN(CreateCommandPool); VK_FN(DestroyCommandPool); VK_FN(AllocateCommandBuffers); VK_FN(BeginCommandBuffer); VK_FN(EndCommandBuffer);
    VK_FN(CmdPipelineBarrier); VK_FN(CmdCopyImageToBuffer); VK_FN(QueueSubmit); VK_FN(QueueWaitIdle);
#undef VK_FN
    const auto& points = probe_points();
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = points.size() * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (CreateBuffer(vk.device, &bi, nullptr, &buffer) != VK_SUCCESS) return " no buffer";
    VkMemoryRequirements need;
    GetBufferMemoryRequirements(vk.device, buffer, &need);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, 0};
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (!(need.memoryTypeBits >> ai.memoryTypeIndex & 1) || (vk.memory.memoryTypes[ai.memoryTypeIndex].propertyFlags & wanted) != wanted) ++ai.memoryTypeIndex;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    vk.allocate(vk.device, &ai, nullptr, &memory);
    BindBufferMemory(vk.device, buffer, memory, 0);
    void* mapped = nullptr;
    MapMemory(vk.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped);
    const VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, vk.family};
    VkCommandPool pool = VK_NULL_HANDLE;
    CreateCommandPool(vk.device, &pi, nullptr, &pool);
    const VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer commands = VK_NULL_HANDLE;
    AllocateCommandBuffers(vk.device, &ci, &commands);
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    BeginCommandBuffer(commands, &begin);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;  // as the extension has it at the release
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = chain->images[static_cast<size_t>(chain->released)];
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, sub.imageArrayIndex, 1};
    CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    std::vector<VkBufferImageCopy> copies;
    for (size_t i = 0; i < points.size(); ++i) {
        VkBufferImageCopy c{};
        c.bufferOffset = i * 4;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, sub.imageArrayIndex, 1};
        c.imageOffset = {r.offset.x + static_cast<int32_t>(points[i].first * r.extent.width), r.offset.y + static_cast<int32_t>(points[i].second * r.extent.height), 0};
        c.imageExtent = {1, 1, 1};
        copies.push_back(c);
    }
    CmdCopyImageToBuffer(commands, b.image, b.newLayout, buffer, static_cast<uint32_t>(copies.size()), copies.data());
    std::swap(b.oldLayout, b.newLayout);
    CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    EndCommandBuffer(commands);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    const VkResult done = QueueSubmit(vk.queue, 1, &submit, VK_NULL_HANDLE);
    QueueWaitIdle(vk.queue);
    std::string text;
    const auto* bytes = static_cast<const uint8_t*>(mapped);
    for (size_t i = 0; i < points.size(); ++i, bytes += 4) {
        char one[16];
        std::snprintf(one, sizeof one, " %02x%02x%02x%02x", bytes[bgra ? 2 : 0], bytes[1], bytes[bgra ? 0 : 2], bytes[3]);
        text += one;
    }
    DestroyCommandPool(vk.device, pool, nullptr);
    DestroyBuffer(vk.device, buffer, nullptr);
    vk.free_memory(vk.device, memory, nullptr);
    return done == VK_SUCCESS ? text : " a failed copy";
}

std::string describe(const XrCompositionLayerBaseHeader& layer) {
    const std::string flags = " flags " + std::to_string(layer.layerFlags);
    const auto image = [](const XrSwapchainSubImage& s) {
        const XrRect2Di& r = s.imageRect;
        return " " + std::to_string(r.offset.x) + "," + std::to_string(r.offset.y) + " " + std::to_string(r.extent.width) + "x" + std::to_string(r.extent.height) + probe(s);
    };
    switch (layer.type) {
    case XR_TYPE_COMPOSITION_LAYER_QUAD: return "quad" + flags + image(reinterpret_cast<const XrCompositionLayerQuad&>(layer).subImage);
    case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: return "cylinder" + flags + image(reinterpret_cast<const XrCompositionLayerCylinderKHR&>(layer).subImage);
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: return "equirect2" + flags + image(reinterpret_cast<const XrCompositionLayerEquirect2KHR&>(layer).subImage);
    case XR_TYPE_COMPOSITION_LAYER_PROJECTION: {
        const auto& p = reinterpret_cast<const XrCompositionLayerProjection&>(layer);
        std::string text = "projection" + flags;
        for (uint32_t v = 0; v < p.viewCount; ++v) text += (v ? " | " : " ") + image(p.views[v].subImage);
        return text;
    }
    default: return "type " + std::to_string(layer.type) + flags;
    }
}

XrResult XRAPI_CALL EndFrame(XrSession handle, const XrFrameEndInfo* info) {
    if (probe_points().empty() || !live(handle) || !info) return XR_SUCCESS;
    std::string text = std::to_string(info->layerCount) + " layers";
    for (uint32_t i = 0; i < info->layerCount; ++i) text += "\nnullxr:   " + (info->layers[i] ? describe(*info->layers[i]) : std::string("null"));
    if (info->environmentBlendMode != XR_ENVIRONMENT_BLEND_MODE_OPAQUE) text += "\nnullxr:   blend mode " + std::to_string(info->environmentBlendMode);
    static std::string last;
    if (text != last) note("frame: %s", text.c_str());
    last = text;
    return XR_SUCCESS;
}

XrResult XRAPI_CALL EnumerateDisplayRefreshRatesFB(XrSession, uint32_t capacity, uint32_t* count, float* out) {
    const float rates[] = {72.0f, 80.0f, 90.0f, 120.0f};
    return fill(capacity, count, out, rates, 4);
}
XrResult XRAPI_CALL GetDisplayRefreshRateFB(XrSession handle, float* out) {
    Session* session = live(handle);
    if (!session) return XR_ERROR_HANDLE_INVALID;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    *out = session->refresh;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL RequestDisplayRefreshRateFB(XrSession handle, float rate) {
    Session* session = live(handle);
    if (!session) return XR_ERROR_HANDLE_INVALID;
    // Zero asks for no particular rate; anything else has to be one frames can be paced at.
    if (rate != 0 && !valid_rate(rate)) return XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
    // AXRB_NULLXR_HZ stays the pace when it was given.
    if (rate > 0 && !std::getenv("AXRB_NULLXR_HZ")) {
        XrEventDataDisplayRefreshRateChangedFB e{XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB};
        e.fromDisplayRefreshRate = session->refresh.exchange(rate);
        e.toDisplayRefreshRate = rate;
        push_event(&e, sizeof e);
    }
    note("refresh rate request %.1f", rate);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateColorSpacesFB(XrSession, uint32_t capacity, uint32_t* count, XrColorSpaceFB* out) {
    const XrColorSpaceFB spaces[] = {XR_COLOR_SPACE_REC709_FB, XR_COLOR_SPACE_RIFT_CV1_FB, XR_COLOR_SPACE_QUEST_FB, XR_COLOR_SPACE_P3_FB};
    return fill(capacity, count, out, spaces, 4);
}
XrResult XRAPI_CALL SetColorSpaceFB(XrSession, const XrColorSpaceFB) { return XR_SUCCESS; }
XrResult XRAPI_CALL PerfSettingsSetPerformanceLevelEXT(XrSession, XrPerfSettingsDomainEXT, XrPerfSettingsLevelEXT) { return XR_SUCCESS; }

XrResult XRAPI_CALL ConvertWin32PerformanceCounterToTimeKHR(XrInstance, const LARGE_INTEGER* counter, XrTime* out) {
    if (!counter || !out) return XR_ERROR_VALIDATION_FAILURE;
    *out = qpc_to_time(counter->QuadPart);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL ConvertTimeToWin32PerformanceCounterKHR(XrInstance, XrTime time, LARGE_INTEGER* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->QuadPart = time_to_qpc(time);
    return XR_SUCCESS;
}

// --- spaces -------------------------------------------------------------------

XrResult XRAPI_CALL EnumerateReferenceSpaces(XrSession, uint32_t capacity, uint32_t* count, XrReferenceSpaceType* out) {
    const XrReferenceSpaceType types[] = {XR_REFERENCE_SPACE_TYPE_VIEW, XR_REFERENCE_SPACE_TYPE_LOCAL, XR_REFERENCE_SPACE_TYPE_STAGE,
                                          XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR};
    return fill(capacity, count, out, types, 4);
}
// Hands a new space to its session.
XrResult adopt(Space* space, XrSession handle, XrSpace* out) {
    std::lock_guard<std::mutex> held(g_objects);
    space->session = live(handle);
    if (!space->session) {  // destroyed meanwhile
        delete space;
        return XR_ERROR_HANDLE_INVALID;
    }
    g_spaces.insert(space);
    *out = to<XrSpace>(space);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL CreateReferenceSpace(XrSession handle, const XrReferenceSpaceCreateInfo* info, XrSpace* out) {
    if (!live(handle)) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    switch (info->referenceSpaceType) {
        case XR_REFERENCE_SPACE_TYPE_VIEW:
        case XR_REFERENCE_SPACE_TYPE_LOCAL:
        case XR_REFERENCE_SPACE_TYPE_STAGE:
        case XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR:
            break;
        default:
            return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
    }
    auto* space = new Space{SpaceKind::Reference};
    space->reference = info->referenceSpaceType;
    space->offset = info->poseInReferenceSpace;
    return adopt(space, handle, out);
}
XrResult XRAPI_CALL GetReferenceSpaceBoundsRect(XrSession, XrReferenceSpaceType, XrExtent2Df* out) {
    *out = {3.0f, 3.0f};
    return XR_SUCCESS;
}
XrResult XRAPI_CALL CreateActionSpace(XrSession handle, const XrActionSpaceCreateInfo* info, XrSpace* out) {
    if (!live(handle)) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    // What the space takes from its action; it does not need the action afterwards.
    XrPath only_path = XR_NULL_PATH;
    bool named_right = false;
    {
        std::lock_guard<std::mutex> held(g_objects);
        const Action* action = live(info->action);
        if (!action) return XR_ERROR_HANDLE_INVALID;  // never made, or destroyed
        if (action->subaction_paths.size() == 1) only_path = action->subaction_paths[0];
        named_right = action->name.find("right") != std::string::npos;
    }
    auto* space = new Space{SpaceKind::Action};
    space->hand = hand_of(info->subactionPath);
    if (space->hand < 0 && only_path != XR_NULL_PATH) space->hand = hand_of(only_path);
    if (space->hand < 0) space->hand = named_right ? 1 : 0;
    space->offset = info->poseInActionSpace;
    return adopt(space, handle, out);
}
XrResult XRAPI_CALL DestroySpace(XrSpace handle) {
    Space* space = from<Space>(handle);
    {
        // Gone already when its session was destroyed first.
        std::lock_guard<std::mutex> held(g_objects);
        if (!g_spaces.erase(space)) return XR_ERROR_HANDLE_INVALID;
    }
    delete space;
    return XR_SUCCESS;
}
XrPosef world_pose(const Space& space) {
    XrPosef origin = kIdentity;
    if (space.kind == SpaceKind::Action) {
        origin = kHands[space.hand == 1 ? 1 : 0];
    } else if (space.reference == XR_REFERENCE_SPACE_TYPE_VIEW || space.reference == XR_REFERENCE_SPACE_TYPE_LOCAL) {
        origin = kHead;
    }
    return compose(origin, space.offset);
}
constexpr XrSpaceLocationFlags kLocated = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                                          XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
// The world poses of spaces, when all of them are live.
bool world_poses(std::initializer_list<XrSpace> handles, XrPosef* out) {
    std::lock_guard<std::mutex> held(g_objects);
    for (XrSpace handle : handles) {
        const Space* space = live(handle);
        if (!space) return false;
        *out++ = world_pose(*space);
    }
    return true;
}
XrResult XRAPI_CALL LocateSpace(XrSpace space, XrSpace base, XrTime, XrSpaceLocation* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    XrPosef poses[2];
    if (!world_poses({base, space}, poses)) return XR_ERROR_HANDLE_INVALID;
    out->pose = compose(inverse(poses[0]), poses[1]);
    out->locationFlags = kLocated;
    for (auto* s = static_cast<XrBaseOutStructure*>(out->next); s; s = s->next)
        if (s->type == XR_TYPE_SPACE_VELOCITY) {
            auto* v = reinterpret_cast<XrSpaceVelocity*>(s);
            v->velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT | XR_SPACE_VELOCITY_ANGULAR_VALID_BIT;
            v->linearVelocity = {0, 0, 0};
            v->angularVelocity = {0, 0, 0};
        }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL LocateViews(XrSession, const XrViewLocateInfo* info, XrViewState* state, uint32_t capacity, uint32_t* count, XrView* out) {
    if (!info || !state || !count) return XR_ERROR_VALIDATION_FAILURE;
    *count = 2;
    state->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_TRACKED_BIT |
                            XR_VIEW_STATE_POSITION_TRACKED_BIT;
    if (!capacity) return XR_SUCCESS;
    if (capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
    XrPosef base;
    if (!world_poses({info->space}, &base)) return XR_ERROR_HANDLE_INVALID;
    const XrPosef to_base = inverse(base);
    for (int eye = 0; eye < 2; ++eye) {
        const XrPosef in_head{{0, 0, 0, 1}, {eye ? 0.032f : -0.032f, 0, 0}};
        out[eye].pose = compose(to_base, compose(kHead, in_head));
        // A Quest-like asymmetric field of view (radians).
        const float outer = 0.94f, inner = 0.75f, up = 0.84f, down = 0.94f;
        out[eye].fov = {eye ? -inner : -outer, eye ? outer : inner, up, -down};
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetVisibilityMaskKHR(XrSession, XrViewConfigurationType, uint32_t, XrVisibilityMaskTypeKHR, XrVisibilityMaskKHR* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->vertexCountOutput = 0;
    out->indexCountOutput = 0;
    return XR_SUCCESS;
}

// --- swapchains ---------------------------------------------------------------

bool depth_format(int64_t format) {
    return format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT ||
           format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_X8_D24_UNORM_PACK32;
}
XrResult XRAPI_CALL EnumerateSwapchainFormats(XrSession, uint32_t capacity, uint32_t* count, int64_t* out) {
    const int64_t formats[] = {VK_FORMAT_R8G8B8A8_SRGB,      VK_FORMAT_R8G8B8A8_UNORM,    VK_FORMAT_B8G8R8A8_SRGB,
                               VK_FORMAT_B8G8R8A8_UNORM,     VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                               VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_D32_SFLOAT,  VK_FORMAT_D24_UNORM_S8_UINT,
                               VK_FORMAT_D16_UNORM,          VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_R16G16B16A16_UNORM};
    return fill(capacity, count, out, formats, static_cast<uint32_t>(std::size(formats)));
}
XrResult XRAPI_CALL CreateSwapchain(XrSession handle, const XrSwapchainCreateInfo* info, XrSwapchain* out) {
    Session* session = live(handle);
    if (!session) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    const Vk& vk = session->vk;
    // Until it is handed out, the swapchain gives back whatever it holds.
    struct Release {
        void operator()(Swapchain* chain) const {
            release_images(*chain);
            delete chain;
        }
    };
    std::unique_ptr<Swapchain, Release> chain(new Swapchain());
    chain->info = *info;
    chain->info.next = nullptr;
    chain->session = session;
    chain->vk = vk;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = static_cast<VkFormat>(info->format);
    ci.extent = {std::max(info->width, 1u), std::max(info->height, 1u), 1};
    ci.mipLevels = std::max(info->mipCount, 1u);
    ci.arrayLayers = std::max(info->arraySize, 1u) * std::max(info->faceCount, 1u);
    ci.samples = static_cast<VkSampleCountFlagBits>(std::max(info->sampleCount, 1u));
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (info->faceCount == 6) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    const XrSwapchainUsageFlags usage = info->usageFlags;
    if (usage & XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT) ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (usage & XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (usage & XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (usage & XR_SWAPCHAIN_USAGE_UNORDERED_ACCESS_BIT) ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (usage & XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT) ci.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (usage & XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT) ci.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (usage & XR_SWAPCHAIN_USAGE_SAMPLED_BIT) ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (usage & XR_SWAPCHAIN_USAGE_INPUT_ATTACHMENT_BIT_KHR) ci.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    // What an application may do with a compositor image without having said so.
    ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!(ci.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)))
        ci.usage |= depth_format(info->format) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const uint32_t count = (info->createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) ? 1 : 3;
    chain->images.reserve(count);
    chain->memory.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        VkImage image = VK_NULL_HANDLE;
        const VkResult r = vk.create_image(vk.device, &ci, nullptr, &image);
        if (r != VK_SUCCESS) {
            note("vkCreateImage(format %d, %ux%u, usage %x) = %d", static_cast<int>(ci.format), ci.extent.width, ci.extent.height, ci.usage, r);
            if (r == VK_ERROR_FORMAT_NOT_SUPPORTED) return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
            return r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY ? XR_ERROR_OUT_OF_MEMORY : XR_ERROR_RUNTIME_FAILURE;
        }
        chain->images.push_back(image);  // the swapchain's from here on, also when what follows fails
        VkMemoryRequirements need{};
        vk.requirements(vk.device, image, &need);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = need.size;
        allocation.memoryTypeIndex = ~0u;
        for (int pass = 0; pass < 2 && allocation.memoryTypeIndex == ~0u; ++pass)
            for (uint32_t t = 0; t < vk.memory.memoryTypeCount; ++t)
                if ((need.memoryTypeBits & (1u << t)) &&
                    (pass == 1 || (vk.memory.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))) {
                    allocation.memoryTypeIndex = t;
                    break;
                }
        if (allocation.memoryTypeIndex == ~0u) {
            note("no memory type for a swapchain image (bits %x)", need.memoryTypeBits);
            return XR_ERROR_RUNTIME_FAILURE;
        }
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkResult m = vk.allocate(vk.device, &allocation, nullptr, &memory);
        if (m == VK_SUCCESS) {
            chain->memory.push_back(memory);
            m = vk.bind(vk.device, image, memory, 0);
        }
        if (m != VK_SUCCESS) {
            note("memory for swapchain image %u of %u (%llu bytes) = %d", i, count, static_cast<unsigned long long>(need.size), m);
            return XR_ERROR_OUT_OF_MEMORY;
        }
    }
    {
        std::lock_guard<std::mutex> held(g_objects);
        if (live(handle) != session) return XR_ERROR_HANDLE_INVALID;  // destroyed meanwhile
        g_swapchains.insert(chain.get());
    }
    note("swapchain format %lld %ux%u x%u samples %u layers %u", static_cast<long long>(info->format), info->width, info->height, count,
         info->sampleCount, info->arraySize);
    *out = to<XrSwapchain>(chain.release());
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroySwapchain(XrSwapchain handle) {
    Swapchain* chain = from<Swapchain>(handle);
    {
        // Gone already, images included, when its session was destroyed first.
        std::lock_guard<std::mutex> held(g_objects);
        if (!g_swapchains.erase(chain)) return XR_ERROR_HANDLE_INVALID;
    }
    release_images(*chain);
    delete chain;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateSwapchainImages(XrSwapchain handle, uint32_t capacity, uint32_t* count, XrSwapchainImageBaseHeader* out) {
    std::lock_guard<std::mutex> held(g_objects);
    Swapchain* chain = live(handle);
    if (!chain) return XR_ERROR_HANDLE_INVALID;
    const uint32_t n = static_cast<uint32_t>(chain->images.size());
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    *count = n;
    if (!capacity) return XR_SUCCESS;
    if (capacity < n) return XR_ERROR_SIZE_INSUFFICIENT;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    auto* images = reinterpret_cast<XrSwapchainImageVulkanKHR*>(out);
    for (uint32_t i = 0; i < n; ++i) images[i].image = chain->images[i];
    return XR_SUCCESS;
}
// Images go out in order and come back in order: an image is acquired, waited
// on and released, and is not handed out again before it was released.
XrResult XRAPI_CALL AcquireSwapchainImage(XrSwapchain handle, const XrSwapchainImageAcquireInfo*, uint32_t* index) {
    std::lock_guard<std::mutex> held(g_objects);
    Swapchain* chain = live(handle);
    if (!chain) return XR_ERROR_HANDLE_INVALID;
    if (!index) return XR_ERROR_VALIDATION_FAILURE;
    // Every image is out, so the next one would be one the application still holds.
    if (chain->acquired.size() >= chain->images.size()) return XR_ERROR_CALL_ORDER_INVALID;
    const bool is_static = (chain->info.createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) != 0;
    if (is_static && chain->acquired_once) return XR_ERROR_CALL_ORDER_INVALID;
    chain->acquired_once = true;
    *index = chain->next;
    chain->acquired.push_back(chain->next);
    chain->next = (chain->next + 1) % static_cast<uint32_t>(chain->images.size());
    return XR_SUCCESS;
}
XrResult XRAPI_CALL WaitSwapchainImage(XrSwapchain handle, const XrSwapchainImageWaitInfo*) {
    std::lock_guard<std::mutex> held(g_objects);
    Swapchain* chain = live(handle);
    if (!chain) return XR_ERROR_HANDLE_INVALID;
    // Nothing acquired, or the oldest image was waited on and not released yet.
    if (chain->acquired.empty() || chain->waited) return XR_ERROR_CALL_ORDER_INVALID;
    chain->waited = true;  // nobody else uses the images: ready at once
    return XR_SUCCESS;
}
XrResult XRAPI_CALL ReleaseSwapchainImage(XrSwapchain handle, const XrSwapchainImageReleaseInfo*) {
    std::lock_guard<std::mutex> held(g_objects);
    Swapchain* chain = live(handle);
    if (!chain) return XR_ERROR_HANDLE_INVALID;
    // Only an image that was acquired and waited on can come back.
    if (chain->acquired.empty() || !chain->waited) return XR_ERROR_CALL_ORDER_INVALID;
    chain->released = chain->acquired.front();
    chain->acquired.pop_front();
    chain->waited = false;
    return XR_SUCCESS;
}

// --- input --------------------------------------------------------------------

XrResult XRAPI_CALL CreateActionSet(XrInstance handle, const XrActionSetCreateInfo* info, XrActionSet* out) {
    if (!g_instance || from<Instance>(handle) != g_instance) return XR_ERROR_HANDLE_INVALID;
    if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
    auto* set = new ActionSet{info->actionSetName, {}};
    std::lock_guard<std::mutex> held(g_objects);
    g_action_sets.insert(set);
    *out = to<XrActionSet>(set);
    return XR_SUCCESS;
}
// Frees a set with its actions; the caller takes it out of g_action_sets.
void release_action_set(ActionSet* set) {  // g_objects held
    for (Action* action : set->actions) {
        g_actions.erase(action);
        delete action;
    }
    delete set;
}
XrResult XRAPI_CALL DestroyActionSet(XrActionSet handle) {
    std::lock_guard<std::mutex> held(g_objects);
    ActionSet* set = live(handle);
    // Gone already when its instance was destroyed first.
    if (!set) return XR_ERROR_HANDLE_INVALID;
    g_action_sets.erase(set);
    release_action_set(set);
    return XR_SUCCESS;
}
// The action sets an instance leaves behind, when it goes.
void destroy_action_sets() {
    std::lock_guard<std::mutex> held(g_objects);
    if (!g_action_sets.empty()) note("instance took %zu action sets and %zu actions along", g_action_sets.size(), g_actions.size());
    for (ActionSet* set : g_action_sets) release_action_set(set);
    g_action_sets.clear();
}
XrResult XRAPI_CALL CreateAction(XrActionSet handle, const XrActionCreateInfo* info, XrAction* out) {
    {
        std::lock_guard<std::mutex> held(g_objects);
        if (!live(handle)) return XR_ERROR_HANDLE_INVALID;
    }
    if (!info || !out || (info->countSubactionPaths && !info->subactionPaths)) return XR_ERROR_VALIDATION_FAILURE;
    auto action = std::make_unique<Action>();
    action->type = info->actionType;
    action->name = info->actionName;
    action->subaction_paths.assign(info->subactionPaths, info->subactionPaths + info->countSubactionPaths);
    std::lock_guard<std::mutex> held(g_objects);
    ActionSet* set = live(handle);
    if (!set) return XR_ERROR_HANDLE_INVALID;  // destroyed meanwhile
    action->set = set;
    set->actions.push_back(action.get());
    g_actions.insert(action.get());
    *out = to<XrAction>(action.release());
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroyAction(XrAction handle) {
    std::lock_guard<std::mutex> held(g_objects);
    Action* action = live(handle);
    // Gone already when its action set was destroyed first.
    if (!action) return XR_ERROR_HANDLE_INVALID;
    g_actions.erase(action);
    std::erase(action->set->actions, action);
    delete action;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL SuggestInteractionProfileBindings(XrInstance, const XrInteractionProfileSuggestedBinding*) { return XR_SUCCESS; }
XrResult XRAPI_CALL AttachSessionActionSets(XrSession handle, const XrSessionActionSetsAttachInfo*) {
    XrEventDataInteractionProfileChanged e{XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED};
    e.session = handle;
    push_event(&e, sizeof e);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetCurrentInteractionProfile(XrSession, XrPath top, XrInteractionProfileState* out) {
    out->interactionProfile = hand_of(top) >= 0 ? path_of("/interaction_profiles/oculus/touch_controller") : XR_NULL_PATH;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetActionStateBoolean(XrSession, const XrActionStateGetInfo*, XrActionStateBoolean* out) {
    out->currentState = XR_FALSE;
    out->changedSinceLastSync = XR_FALSE;
    out->lastChangeTime = 0;
    out->isActive = XR_TRUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetActionStateFloat(XrSession, const XrActionStateGetInfo*, XrActionStateFloat* out) {
    out->currentState = 0;
    out->changedSinceLastSync = XR_FALSE;
    out->lastChangeTime = 0;
    out->isActive = XR_TRUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetActionStateVector2f(XrSession, const XrActionStateGetInfo*, XrActionStateVector2f* out) {
    out->currentState = {0, 0};
    out->changedSinceLastSync = XR_FALSE;
    out->lastChangeTime = 0;
    out->isActive = XR_TRUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetActionStatePose(XrSession, const XrActionStateGetInfo*, XrActionStatePose* out) {
    out->isActive = XR_TRUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL SyncActions(XrSession, const XrActionsSyncInfo*) { return XR_SUCCESS; }
// Haptic actions have a controller; of the others nothing is said to be bound.
XrResult XRAPI_CALL EnumerateBoundSourcesForAction(XrSession, const XrBoundSourcesForActionEnumerateInfo* info, uint32_t capacity,
                                                   uint32_t* count, XrPath* out) {
    bool haptic = false;
    {
        std::lock_guard<std::mutex> held(g_objects);
        Action* action = info ? live(info->action) : nullptr;
        haptic = action && action->type == XR_ACTION_TYPE_VIBRATION_OUTPUT;
    }
    const XrPath path = haptic ? path_of("/user/hand/left/output/haptic") : XR_NULL_PATH;
    return fill(capacity, count, out, &path, haptic ? 1u : 0u);
}
XrResult XRAPI_CALL GetInputSourceLocalizedName(XrSession, const XrInputSourceLocalizedNameGetInfo*, uint32_t capacity, uint32_t* count, char* out) {
    return fill_text(capacity, count, out, "null");
}
XrResult XRAPI_CALL ApplyHapticFeedback(XrSession, const XrHapticActionInfo*, const XrHapticBaseHeader* haptic) {
    if (!haptic || haptic->type != XR_TYPE_HAPTIC_VIBRATION) return XR_ERROR_VALIDATION_FAILURE;
    const auto* v = reinterpret_cast<const XrHapticVibration*>(haptic);
    note("haptic %.2f for %.0f ms", v->amplitude, static_cast<double>(v->duration) / 1e6);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL StopHapticFeedback(XrSession, const XrHapticActionInfo*) {
    note("haptic stop");
    return XR_SUCCESS;
}

// --- hands (AXRB_NULLXR_HANDS) --------------------------------------------------

XrResult XRAPI_CALL CreateHandTrackerEXT(XrSession, const XrHandTrackerCreateInfoEXT* info, XrHandTrackerEXT* out) {
    if (!info || !out || (info->hand != XR_HAND_LEFT_EXT && info->hand != XR_HAND_RIGHT_EXT)) return XR_ERROR_VALIDATION_FAILURE;
    *out = reinterpret_cast<XrHandTrackerEXT>(static_cast<uintptr_t>(info->hand));  // nothing to keep but which hand
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroyHandTrackerEXT(XrHandTrackerEXT) { return XR_SUCCESS; }
// A flat hand whose index finger touches the thumb; the other tips are 10 cm away.
XrResult XRAPI_CALL LocateHandJointsEXT(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT* info, XrHandJointLocationsEXT* out) {
    if (!info || !out || !out->jointLocations || out->jointCount != XR_HAND_JOINT_COUNT_EXT) return XR_ERROR_VALIDATION_FAILURE;
    const float side = reinterpret_cast<uintptr_t>(tracker) == XR_HAND_LEFT_EXT ? -0.2f : 0.2f;
    out->isActive = XR_TRUE;
    for (uint32_t i = 0; i < out->jointCount; ++i) {
        XrHandJointLocationEXT& joint = out->jointLocations[i];
        joint.locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                              XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
        joint.radius = 0.008f;
        joint.pose = {{0, 0, 0, 1}, {side, 1.3f, -0.4f}};
    }
    for (int tip : {XR_HAND_JOINT_MIDDLE_TIP_EXT, XR_HAND_JOINT_RING_TIP_EXT, XR_HAND_JOINT_LITTLE_TIP_EXT})
        out->jointLocations[tip].pose.position.z = -0.5f;
    return XR_SUCCESS;
}

// --- dispatch -----------------------------------------------------------------

XrResult XRAPI_CALL GetInstanceProcAddr(XrInstance, const char* name, PFN_xrVoidFunction* out);

struct Entry {
    const char* name;
    PFN_xrVoidFunction fn;
};
#define ENTRY(x) {"xr" #x, reinterpret_cast<PFN_xrVoidFunction>(&x)}
const Entry kEntries[] = {
    ENTRY(GetInstanceProcAddr), ENTRY(EnumerateInstanceExtensionProperties), ENTRY(EnumerateApiLayerProperties), ENTRY(CreateInstance),
    ENTRY(DestroyInstance), ENTRY(GetInstanceProperties), ENTRY(PollEvent), ENTRY(ResultToString), ENTRY(StructureTypeToString),
    ENTRY(GetSystem), ENTRY(GetSystemProperties), ENTRY(EnumerateEnvironmentBlendModes), ENTRY(EnumerateViewConfigurations),
    ENTRY(GetViewConfigurationProperties), ENTRY(EnumerateViewConfigurationViews), ENTRY(StringToPath), ENTRY(PathToString),
    ENTRY(GetVulkanGraphicsRequirements2KHR), ENTRY(GetVulkanInstanceExtensionsKHR), ENTRY(GetVulkanDeviceExtensionsKHR),
    ENTRY(GetVulkanGraphicsDeviceKHR), ENTRY(GetVulkanGraphicsDevice2KHR), ENTRY(CreateVulkanInstanceKHR), ENTRY(CreateVulkanDeviceKHR),
    ENTRY(CreateSession), ENTRY(DestroySession), ENTRY(BeginSession), ENTRY(EndSession), ENTRY(RequestExitSession), ENTRY(WaitFrame),
    ENTRY(BeginFrame), ENTRY(EndFrame), ENTRY(EnumerateDisplayRefreshRatesFB), ENTRY(GetDisplayRefreshRateFB),
    ENTRY(RequestDisplayRefreshRateFB), ENTRY(EnumerateColorSpacesFB), ENTRY(SetColorSpaceFB), ENTRY(PerfSettingsSetPerformanceLevelEXT),
    ENTRY(ConvertWin32PerformanceCounterToTimeKHR), ENTRY(ConvertTimeToWin32PerformanceCounterKHR), ENTRY(EnumerateReferenceSpaces),
    ENTRY(CreateReferenceSpace), ENTRY(GetReferenceSpaceBoundsRect), ENTRY(CreateActionSpace), ENTRY(DestroySpace), ENTRY(LocateSpace),
    ENTRY(LocateViews), ENTRY(GetVisibilityMaskKHR), ENTRY(EnumerateSwapchainFormats), ENTRY(CreateSwapchain), ENTRY(DestroySwapchain),
    ENTRY(EnumerateSwapchainImages), ENTRY(AcquireSwapchainImage), ENTRY(WaitSwapchainImage), ENTRY(ReleaseSwapchainImage),
    ENTRY(CreateActionSet), ENTRY(DestroyActionSet), ENTRY(CreateAction), ENTRY(DestroyAction), ENTRY(SuggestInteractionProfileBindings),
    ENTRY(AttachSessionActionSets), ENTRY(GetCurrentInteractionProfile), ENTRY(GetActionStateBoolean), ENTRY(GetActionStateFloat),
    ENTRY(GetActionStateVector2f), ENTRY(GetActionStatePose), ENTRY(SyncActions), ENTRY(EnumerateBoundSourcesForAction),
    ENTRY(GetInputSourceLocalizedName), ENTRY(ApplyHapticFeedback), ENTRY(StopHapticFeedback), ENTRY(CreateHandTrackerEXT),
    ENTRY(DestroyHandTrackerEXT), ENTRY(LocateHandJointsEXT),
};
// xrGetVulkanGraphicsRequirementsKHR has the same signature as the enable2 command.
XrResult XRAPI_CALL GetInstanceProcAddr(XrInstance, const char* name, PFN_xrVoidFunction* out) {
    if (!name || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (std::strcmp(name, "xrGetVulkanGraphicsRequirementsKHR") == 0) name = "xrGetVulkanGraphicsRequirements2KHR";
    for (const Entry& e : kEntries)
        if (std::strcmp(e.name, name) == 0) {
            *out = e.fn;
            return XR_SUCCESS;
        }
    *out = nullptr;
    note("unsupported command %s", name);
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}

}  // namespace

extern "C" __declspec(dllexport) XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(const XrNegotiateLoaderInfo* loader,
                                                                                         XrNegotiateRuntimeRequest* runtime) {
    if (!loader || !runtime || loader->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        runtime->structType != XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST)
        return XR_ERROR_INITIALIZATION_FAILED;
    runtime->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    runtime->runtimeApiVersion = XR_MAKE_VERSION(1, 0, 34);
    runtime->getInstanceProcAddr = &GetInstanceProcAddr;
    return XR_SUCCESS;
}
