// libopenxr_loader.so of the HLE runtime: the game's OpenXR calls go to the
// PC's OpenXR runtime (SteamVR, ...) through the Khronos loader in this
// process. OpenXR's structures have the same layout on Android and Windows
// (fixed-width types), so most commands pass straight through; what differs
// is translated here:
//   - Android-only extensions (create_instance, loader_init, thread settings)
//     are accepted and dropped; XR_KHR_convert_timespec_time runs on the
//     host's performance-counter conversion (Windows) or is the host's;
//   - Vulkan enable2 instance/device creation gets the host Vulkan loader and
//     the same create-info translation as libvulkan.so (vk_host.cpp);
//   - debug messengers (guest callbacks) are not installed;
//   - the instance and system report a Quest runtime, as Meta's SDKs expect.
// This replaces the APK's own loader copy and Meta's forward loader.

#include "xr_libraries.h"
#include "gles_session.h"
#include "hand_shape.h"
#include "haptic_player.h"
#include "layers.h"
#include "meta_extensions.h"
#include "mixed_reality.h"
#include "rincast/runtime.h"
#include "rincast_axrb_bridge.h"
#include "xr_api.h"
#include "xr_frame.h"
#include "reference_spaces.h"

#include "../display.h"
#include "../hle.h"
#include "../libgles.h"

#include "../../log.h"
#include "../../vk_host.h"

#define XR_USE_GRAPHICS_API_VULKAN 1
#include "../../kernel.h"
#include "../../platform/os.h"
#include "../../platform/text.h"

#ifdef _WIN32
#define XR_USE_PLATFORM_WIN32 1
#include <windows.h>
#include <unknwn.h>
#else
#include <time.h>
#ifndef XR_USE_TIMESPEC
#define XR_USE_TIMESPEC 1
#endif
#endif
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace axrb::hle {

namespace {

#include "generated/xr_commands.inc"

constexpr uint32_t kXrCount = sizeof kXrCommands / sizeof kXrCommands[0];

// Structure types and extension names of Android-only features.
constexpr XrStructureType kInstanceCreateInfoAndroid = static_cast<XrStructureType>(1000008000);
constexpr XrStructureType kLoaderInitInfoAndroid = static_cast<XrStructureType>(1000089000);

// XR_FB_swapchain_update_state_android_surface, whose structure the platform
// header only has for Android.
constexpr XrStructureType kSurfaceDimensions = XR_TYPE_SWAPCHAIN_STATE_ANDROID_SURFACE_DIMENSIONS_FB;
struct SurfaceDimensions {
    XrStructureType type;
    void* next;
    uint32_t width, height;
};

PFN_xrGetInstanceProcAddr g_host_gipa = nullptr;
std::mutex g_lock;                      // changes of g_instance and of what is cached for it
std::atomic<XrInstance> g_instance{XR_NULL_HANDLE};
std::unique_ptr<std::atomic<void*>[]> g_host_fns;  // per command, for g_instance
std::vector<uint64_t> g_trampolines;    // per command
uint64_t g_gipa_trampoline = 0;
using Override = uint64_t (*)(const uint64_t* a);
std::vector<Override> g_overrides;      // per command

// What belongs to g_instance besides the cached commands: set when
// xrCreateInstance succeeds (a failed call changes nothing), cleared when the
// instance is destroyed. Written under g_lock; read by every thread.
std::atomic<bool> g_timespec{false};    // the guest asked for XR_KHR_convert_timespec_time
// Extensions the PC's runtime lacks that are implemented here for g_instance (xr_frame.h).
std::atomic<uint64_t> g_emulated{0};            // xrframe::emulation_bits
std::atomic<uint64_t> g_system_answers{0};      // xrmeta::answered_by_host
xrframe::ReferenceSpaces g_reference_spaces;
std::atomic<bool> g_steamvr{false};
std::atomic<XrDuration> g_frame_period{0};      // the last xrWaitFrame's
std::atomic<float> g_refresh_rate{0};           // what the app was told (emulated extension)
// Per command: what xrframe::kAbsentCommands answers while its bit is in g_emulated.
struct Absent {
    uint64_t bit = 0;
    XrResult result = XR_SUCCESS;
};
std::vector<Absent> g_absent;
// Per command: what mixed_reality.h does while its bit is in g_emulated.
struct Mixed {
    uint64_t bit = 0;
    xrmixed::Command command = nullptr;
};
std::vector<Mixed> g_mixed;

template <bool xrframe::Emulation::*Flag>
bool emulated() {
    constexpr uint64_t bit = xrframe::emulation_bit(Flag);
    static_assert(bit != 0);
    return (g_emulated.load(std::memory_order_relaxed) & bit) != 0;
}

std::mutex g_app_name_lock;
std::string g_app_name;  // of the newest instance
bool g_own_runtime = false;  // rincast/runtime.h, not the PC's; set by load_loader()

bool load_loader() {
    static std::once_flag once;
    std::call_once(once, [] {
        // AXRB_XR_BACKEND=rincast|system: this process' own runtime, which speaks
        // to RinCast and is all there is on a Mac, or the PC's.
        const char* backend = std::getenv("AXRB_XR_BACKEND");
#ifdef __APPLE__
        const bool own = !backend || std::strcmp(backend, "system") != 0;
#else
        const bool own = backend && std::strcmp(backend, "rincast") == 0;
#endif
        if (own) {
            g_own_runtime = true;
            rincast::use_vulkan(reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr()));
#ifdef __APPLE__
            // AXRB_XR_GAMEPLAY_WINDOW=0: no window with the headset's picture.
            const char* window = std::getenv("AXRB_XR_GAMEPLAY_WINDOW");
            if ((!window || std::strcmp(window, "0") != 0) && display_info().kind == DisplayKind::kNone)
                rincast::set_mirror([](const rincast::MirrorFrame& f) {
                    std::string title;
                    {
                        std::lock_guard<std::mutex> held(g_app_name_lock);
                        title = g_app_name;
                    }
                    display_gameplay({f.surface.get(), f.format == RCAX_FORMAT_RGBA8_UNORM, f.format == RCAX_FORMAT_RGBA16_FLOAT, f.x, f.y,
                                      static_cast<int>(f.width), static_cast<int>(f.height)}, title);
                });
#endif
            g_host_gipa = rincast::xr_entry();
            return;
        }
        // The Khronos loader beside the program, or where the host looks for one.
        const std::wstring name = os::library_file_name(L"openxr_loader");
        void* loader = nullptr;
        for (const std::wstring& path : {os::program_directory() + name, name})
            if (!loader) loader = os::library_open(path);
        if (!loader) {
            LOGE("xr", "%s not found: no OpenXR runtime for the game", narrow(name).c_str());
            return;
        }
        g_host_gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(os::library_symbol(loader, "xrGetInstanceProcAddr"));
    });
    return g_host_gipa != nullptr;
}

void* host_fn(XrInstance instance, const char* name) {
    if (!load_loader()) return nullptr;
    PFN_xrVoidFunction fn = nullptr;
    if (XR_FAILED(g_host_gipa(instance, name, &fn))) return nullptr;
    return reinterpret_cast<void*>(fn);
}

int command_id(const char* name) {
    for (uint32_t i = 0; i < kXrCount; ++i)
        if (std::strcmp(kXrCommands[i].name, name) == 0) return static_cast<int>(i);
    return -1;
}

// The table index of a command this file calls: looked up once per call site.
uint32_t known_command(const char* name) {
    const int id = command_id(name);
    if (id < 0) fatal("xr: %s is not in the command table", name);
    return static_cast<uint32_t>(id);
}

// The host's function of a command. Every command of every frame comes through
// here: once resolved, it is one atomic load (no lock, no name lookup).
void* resolve(uint32_t id) {
    if (void* fn = g_host_fns[id].load(std::memory_order_acquire)) return fn;
    std::lock_guard<std::mutex> held(g_lock);
    void* fn = g_host_fns[id].load(std::memory_order_relaxed);
    if (!fn) {
        fn = host_fn(g_instance.load(std::memory_order_relaxed), kXrCommands[id].name);
        g_host_fns[id].store(fn, std::memory_order_release);
    }
    return fn;
}

// PFN_<command> of the host, e.g. XR_HOST(xrEndFrame); null if the PC's runtime lacks it.
#define XR_HOST(command)                                           \
    ([]() -> PFN_##command {                                       \
        static const uint32_t id = known_command(#command);        \
        return reinterpret_cast<PFN_##command>(resolve(id));       \
    }())

// Host commands that are not in the guest's command table (Windows-only
// extensions this file implements Android ones with), resolved once per instance.
struct HostOnlyCommand {
    const char* name;
    std::atomic<void*> fn{nullptr};
};
// Between the runtime's time and os::ticks_now's.
#ifdef _WIN32
constexpr const char* kTimeExtension = "XR_KHR_win32_convert_performance_counter_time";
HostOnlyCommand g_counter_to_time{"xrConvertWin32PerformanceCounterToTimeKHR"};
HostOnlyCommand g_time_to_counter{"xrConvertTimeToWin32PerformanceCounterKHR"};
#else
constexpr const char* kTimeExtension = "XR_KHR_convert_timespec_time";
HostOnlyCommand g_counter_to_time{"xrConvertTimespecTimeToTimeKHR"};
HostOnlyCommand g_time_to_counter{"xrConvertTimeToTimespecTimeKHR"};
#endif

void* host_only(HostOnlyCommand& command, XrInstance instance) {
    if (instance != g_instance.load(std::memory_order_acquire)) return host_fn(instance, command.name);
    if (void* fn = command.fn.load(std::memory_order_acquire)) return fn;
    void* fn = host_fn(instance, command.name);
    std::lock_guard<std::mutex> held(g_lock);
    if (instance == g_instance.load(std::memory_order_relaxed)) command.fn.store(fn, std::memory_order_release);
    return fn;
}

// Integer-class arguments only (the callee reads the registers it needs, and no
// command has more than fit them on ARM); commands with float parameters are
// overridden.
uint64_t call_host(void* fn, const uint64_t* a, uint32_t n) {
    using F = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    (void)n;
    return reinterpret_cast<F>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
}

uint64_t result(XrResult r) { return static_cast<uint64_t>(static_cast<int64_t>(r)); }

template <class T>
T* p(uint64_t v) {
    return reinterpret_cast<T*>(v);
}

// Unlinks structures of the given types from a next chain during a call.
class ChainFilter {
public:
    ChainFilter(const void** head, std::initializer_list<XrStructureType> drop) {
        const void** link = head;
        while (*link) {
            auto* s = static_cast<const XrBaseInStructure*>(*link);
            if (std::find(drop.begin(), drop.end(), s->type) != drop.end()) {
                saved_.emplace_back(link, *link);
                *link = s->next;
            } else {
                link = reinterpret_cast<const void**>(const_cast<const XrBaseInStructure**>(&s->next));
            }
        }
    }
    ~ChainFilter() {
        for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) *it->first = it->second;
    }

private:
    std::vector<std::pair<const void**, const void*>> saved_;
};

// --- extensions ------------------------------------------------------------------

const char* const kAndroidOnly[] = {"XR_KHR_android_create_instance", "XR_KHR_loader_init", "XR_KHR_loader_init_android",
                                    "XR_KHR_android_thread_settings"};
const char* const kHostOnly[] = {"XR_KHR_D3D11_enable", "XR_KHR_D3D12_enable", "XR_KHR_opengl_enable", "XR_KHR_metal_enable",
                                 "XR_KHR_win32_convert_performance_counter_time", "XR_MSFT_holographic_window_attachment",
                                 "XR_MSFT_perception_anchor_interop", "XR_EXT_win32_appcontainer_compatible",
                                 "XR_EXT_samsung_odyssey_controller"};

// Extensions every Quest runtime has that PC runtimes may lack, implemented
// here when the PC's runtime does not have them. Foveation only saves GPU time
// on a Quest's panels: profiles are accepted and have no effect. (OVRPlugin's
// layer setup fails without them, and Unity then never starts the display.)
// Space warp: games render motion vectors for the Quest's frame
// extrapolation. Without the extension OVRPlugin still creates (empty, 0x0)
// motion-vector swapchains that the GPU then faults on; with it emulated the
// game renders them at a proper size and xrEndFrame drops them.
//
// XR_META_recommended_layer_resolution: OVRPlugin asks every frame what
// resolution the runtime recommends for the eye layer and logs an error each
// time when the extension is missing. A PC runtime that has the extension
// answers itself; otherwise the answer here is "no recommendation", which
// leaves the game's resolution as it is.
//
// The table and what is emulated when are in xr_frame.h (xrframe::kEmulatedExtensions).

bool env_not_zero(const char* name) {
    const char* v = std::getenv(name);
    return !(v && v[0] == '0');
}
// AXRB_XR_SPACEWARP=0: XR_FB_space_warp is not offered.
// AXRB_XR_RECOMMENDED_RESOLUTION=0: XR_META_recommended_layer_resolution is not offered.
// AXRB_XR_ABSENT_FEATURES=0: XR_EXT_hand_tracking and XR_FB_passthrough are not
// offered when the PC's runtime lacks them (otherwise as unsupported features).
// AXRB_XR_LAYERS=0: no Surface swapchains and none of the layers that are
// drawn here when the PC's runtime lacks them (layers.h).
const xrframe::EmulationOffer& emulation_offer() {
    static const xrframe::EmulationOffer offer = [] {
        xrframe::EmulationOffer o;
        o.space_warp = env_not_zero("AXRB_XR_SPACEWARP");
        o.recommended_resolution = env_not_zero("AXRB_XR_RECOMMENDED_RESOLUTION");
        o.absent_features = env_not_zero("AXRB_XR_ABSENT_FEATURES");
        o.layers = env_not_zero("AXRB_XR_LAYERS");
        o.gles = gles_present();
        // AXRB_XR_MIXED_REALITY=0: passthrough, anchors and scene only as the PC's runtime has them.
        if (env_not_zero("AXRB_XR_MIXED_REALITY")) {
            o.passthrough = xrmixed::wish().passthrough;
            o.anchors = xrmixed::wish().anchors;
        }
        return o;
    }();
    return offer;
}

// g_lock held. Everything of the current instance; `instance` null: there is none.
void set_current_instance(XrInstance instance, const xrframe::Emulation& emulation, bool timespec, uint64_t system_answers) {
    XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
    auto get = instance ? reinterpret_cast<PFN_xrGetInstanceProperties>(host_fn(instance, "xrGetInstanceProperties")) : nullptr;
    g_steamvr.store(get && XR_SUCCEEDED(get(instance, &props)) && std::strncmp(props.runtimeName, "SteamVR", 7) == 0);
    g_instance.store(instance, std::memory_order_release);
    for (uint32_t i = 0; i < kXrCount; ++i) g_host_fns[i].store(nullptr, std::memory_order_release);
    g_counter_to_time.fn.store(nullptr, std::memory_order_release);
    g_time_to_counter.fn.store(nullptr, std::memory_order_release);
    g_timespec.store(timespec, std::memory_order_release);
    g_emulated.store(xrframe::emulation_bits(emulation), std::memory_order_release);
    g_system_answers.store(system_answers, std::memory_order_release);
    g_frame_period.store(0, std::memory_order_relaxed);
    g_refresh_rate.store(0, std::memory_order_relaxed);
}

// What is emulated for `instance`: nothing unless it is the current one.
xrframe::Emulation emulation_of(XrInstance instance) {
    std::lock_guard<std::mutex> held(g_lock);
    if (instance == XR_NULL_HANDLE || instance != g_instance.load(std::memory_order_relaxed)) return {};
    return xrframe::emulation_from_bits(g_emulated.load(std::memory_order_relaxed));
}

bool emulate_foveation() { return emulated<&xrframe::Emulation::foveation>(); }
bool emulate_swapchain_state() { return emulate_foveation() || emulated<&xrframe::Emulation::swapchain_update>(); }
bool emulate_space_warp() { return emulated<&xrframe::Emulation::space_warp>(); }

std::vector<XrExtensionProperties> host_extensions() {
    std::vector<XrExtensionProperties> out;
    auto enumerate = reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(host_fn(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties"));
    uint32_t n = 0;
    if (!enumerate || XR_FAILED(enumerate(nullptr, 0, &n, nullptr))) return out;
    out.resize(n, {XR_TYPE_EXTENSION_PROPERTIES});
    enumerate(nullptr, n, &n, out.data());
    out.resize(n);
    return out;
}
bool host_has(const std::vector<XrExtensionProperties>& list, const char* name) {
    for (const auto& e : list)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

uint64_t EnumerateInstanceExtensionProperties(const uint64_t* a) {
    if (a[0]) return result(XR_ERROR_API_LAYER_NOT_PRESENT);
    const uint32_t capacity = static_cast<uint32_t>(a[1]);
    auto* count = p<uint32_t>(a[2]);
    auto* props = p<XrExtensionProperties>(a[3]);
    const auto host = host_extensions();
    std::vector<XrExtensionProperties> visible;
    auto add = [&](const char* name, uint32_t version) {
        XrExtensionProperties e{XR_TYPE_EXTENSION_PROPERTIES};
        std::strncpy(e.extensionName, name, XR_MAX_EXTENSION_NAME_SIZE - 1);
        e.extensionVersion = version;
        visible.push_back(e);
    };
    for (const auto& e : host) {
        bool hidden = false;
        for (const char* h : kHostOnly) hidden |= std::strcmp(e.extensionName, h) == 0;
        if (!hidden) visible.push_back(e);
    }
    for (const char* name : kAndroidOnly) add(name, 1);
    if (host_has(host, kTimeExtension)) add("XR_KHR_convert_timespec_time", 1);
    // The same question xrCreateInstance asks: what is listed is what gets emulated.
    const auto has = [&](const char* name) { return host_has(host, name); };
    for (const auto& e : xrframe::kEmulatedExtensions)
        if (xrframe::emulated_extension(e.name, has, emulation_offer()) == &e) add(e.name, e.version);
    if (count) *count = static_cast<uint32_t>(visible.size());
    if (!capacity) return result(XR_SUCCESS);
    if (capacity < visible.size()) return result(XR_ERROR_SIZE_INSUFFICIENT);
    for (size_t i = 0; i < visible.size(); ++i) {
        // Keep the guest's type/next.
        std::memcpy(props[i].extensionName, visible[i].extensionName, sizeof props[i].extensionName);
        props[i].extensionVersion = visible[i].extensionVersion;
    }
    return result(XR_SUCCESS);
}

uint64_t EnumerateApiLayerProperties(const uint64_t* a) {
    if (auto* count = p<uint32_t>(a[1])) *count = 0;
    return result(XR_SUCCESS);
}

uint64_t InitializeLoaderKHR(const uint64_t*) { return result(XR_SUCCESS); }
uint64_t Succeed(const uint64_t*) { return result(XR_SUCCESS); }

// Plays XR_FB_haptic_* effects (haptic_player.h). Never destroyed: its thread
// may run until the process ends.
xrmeta::HapticPlayer& haptics() {
    static auto& player = *new xrmeta::HapticPlayer([](const xrmeta::HapticTarget& target, float amplitude, XrDuration duration) {
        auto fn = XR_HOST(xrApplyHapticFeedback);
        if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action = reinterpret_cast<XrAction>(target.action);
        info.subactionPath = target.subaction_path;
        XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};
        vibration.amplitude = amplitude;
        vibration.duration = duration;
        vibration.frequency = XR_FREQUENCY_UNSPECIFIED;
        return fn(reinterpret_cast<XrSession>(target.session), &info, reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
    });
    return player;
}

// The layers of the current session (layers.h), if it has a graphics API they
// know. Frames of a session that ends elsewhere keep theirs until they are done.
std::mutex g_layers_lock;
std::shared_ptr<xrlayers::SessionLayers> g_layers;
XrSession g_layers_session = XR_NULL_HANDLE;
std::atomic<bool> g_have_layers{false};

std::shared_ptr<xrlayers::SessionLayers> session_layers() {
    if (!g_have_layers.load(std::memory_order_acquire)) return nullptr;
    std::lock_guard<std::mutex> held(g_layers_lock);
    return g_layers;
}
void set_layers(std::shared_ptr<xrlayers::SessionLayers> layers, XrSession session) {
    std::shared_ptr<xrlayers::SessionLayers> old;  // goes without the lock held
    std::lock_guard<std::mutex> held(g_layers_lock);
    old = std::move(g_layers);
    g_layers = std::move(layers);
    g_layers_session = session;
    g_have_layers.store(g_layers != nullptr, std::memory_order_release);
}

// The current session's OpenGL ES part, if that is what the app draws with.
std::shared_ptr<xrlayers::GlesSession> g_gles;  // under g_layers_lock
std::atomic<bool> g_have_gles{false};
std::shared_ptr<xrlayers::GlesSession> gles_session() {
    if (!g_have_gles.load(std::memory_order_acquire)) return nullptr;
    std::lock_guard<std::mutex> held(g_layers_lock);
    return g_gles;
}
void set_gles(std::shared_ptr<xrlayers::GlesSession> gles) {
    std::shared_ptr<xrlayers::GlesSession> old;
    std::lock_guard<std::mutex> held(g_layers_lock);
    old = std::move(g_gles);
    g_gles = std::move(gles);
    g_have_gles.store(g_gles != nullptr, std::memory_order_release);
}
// Held during calls of the PC's runtime that use the session's queue: ANGLE's
// threads share it. (Vulkan apps see to that themselves, as OpenXR asks of
// them.) No OpenGL ES and nothing else that locks may be called meanwhile:
// ANGLE takes this lock while it holds its own.
class QueueUse {
public:
    QueueUse() {
        if (g_have_gles.load(std::memory_order_acquire)) held_ = std::unique_lock<std::recursive_mutex>(angle_queue_lock());
    }

private:
    std::unique_lock<std::recursive_mutex> held_;
};
template <class F, class... A>
XrResult with_queue(F fn, A... a) {
    if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const QueueUse queue;
    return fn(a...);
}

uint64_t CreateInstance(const uint64_t* a) {
    auto* info = p<const XrInstanceCreateInfo>(a[0]);
    auto* out = p<XrInstance>(a[1]);
    auto create = reinterpret_cast<PFN_xrCreateInstance>(host_fn(XR_NULL_HANDLE, "xrCreateInstance"));
    if (!create) return result(XR_ERROR_RUNTIME_UNAVAILABLE);
    const auto host = host_extensions();
    const auto has = [&](const char* name) { return host_has(host, name); };
    // Of this call: becomes the instance's only if it is created.
    xrframe::Emulation emulation;
    bool timespec = false;
    std::vector<const char*> names;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const char* name = info->enabledExtensionNames[i];
        bool android = false;
        for (const char* n : kAndroidOnly) android |= std::strcmp(name, n) == 0;
        if (android) continue;
        if (std::strcmp(name, "XR_KHR_convert_timespec_time") == 0) {
            timespec = true;
            name = kTimeExtension;
        }
        if (xrframe::enable_emulated(name, has, emulation_offer(), &emulation)) continue;
        if (!host_has(host, name)) {
            LOGW("xr", "extension %s is not available in the PC's OpenXR runtime: not enabled", name);
            continue;
        }
        names.push_back(name);
    }
    if (std::find_if(names.begin(), names.end(), [](const char* n) { return std::strcmp(n, kTimeExtension) == 0; }) == names.end() &&
        host_has(host, kTimeExtension))
        names.push_back(kTimeExtension);
    if (emulation.gles && std::none_of(names.begin(), names.end(), [](const char* n) { return std::strcmp(n, "XR_KHR_vulkan_enable") == 0; }))
        names.push_back("XR_KHR_vulkan_enable");
    XrInstanceCreateInfo ci = *info;
    ci.enabledExtensionCount = static_cast<uint32_t>(names.size());
    ci.enabledExtensionNames = names.data();
    ci.enabledApiLayerCount = 0;
    ci.enabledApiLayerNames = nullptr;
    ChainFilter filter(&ci.next, {kInstanceCreateInfoAndroid, XR_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT});
    XrResult r = create(&ci, out);
    if (r == XR_ERROR_API_VERSION_UNSUPPORTED && XR_VERSION_MINOR(ci.applicationInfo.apiVersion) > 0) {
        ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
        r = create(&ci, out);
    }
    LOGI("xr", "xrCreateInstance(%s, %u extensions) = %d", info->applicationInfo.applicationName, ci.enabledExtensionCount, r);
    if (XR_SUCCEEDED(r)) {
        {
            std::lock_guard<std::mutex> held(g_app_name_lock);
            g_app_name = info->applicationInfo.applicationName;
        }
        std::lock_guard<std::mutex> held(g_lock);
        const uint64_t answers = xrmeta::answered_by_host([&](const char* extension) {
            return std::any_of(names.begin(), names.end(), [&](const char* n) { return std::strcmp(n, extension) == 0; });
        });
        set_current_instance(*out, emulation, timespec, answers);
    }
    if (XR_SUCCEEDED(r)) xrmixed::begin(*out, emulation.layer_resumed);
    return result(r);
}

// The end of an instance's lifetime: its commands and what was emulated for
// it must not reach the next instance (a game may create one with other
// extensions, and the runtime may give it the same handle).
uint64_t DestroyInstance(const uint64_t* a) {
    const auto instance = reinterpret_cast<XrInstance>(a[0]);
    if (instance == XR_NULL_HANDLE) return result(XR_ERROR_HANDLE_INVALID);
    const bool current = instance == g_instance.load(std::memory_order_acquire);
    auto destroy = current ? XR_HOST(xrDestroyInstance) : reinterpret_cast<PFN_xrDestroyInstance>(host_fn(instance, "xrDestroyInstance"));
    if (!destroy) return result(XR_ERROR_HANDLE_INVALID);
    haptics().clear();
    const auto gles = gles_session();
    const auto device = gles ? gles->share() : nullptr;  // the host's session still uses it
    if (current) {
        g_reference_spaces.clear();
        set_layers(nullptr, XR_NULL_HANDLE);
        set_gles(nullptr);
        xrmixed::begin(XR_NULL_HANDLE, false);
    }
    const XrResult r = destroy(instance);
    LOGI("xr", "xrDestroyInstance = %d", r);
    if (XR_SUCCEEDED(r)) {
        std::lock_guard<std::mutex> held(g_lock);
        // Not the current one (the game made another since): nothing here is its.
        if (instance == g_instance.load(std::memory_order_relaxed)) set_current_instance(XR_NULL_HANDLE, {}, false, 0);
    }
    return result(r);
}

uint64_t GetInstanceProperties(const uint64_t* a) {
    auto* props = p<XrInstanceProperties>(a[1]);
    auto get = XR_HOST(xrGetInstanceProperties);
    const XrResult r = get ? get(reinterpret_cast<XrInstance>(a[0]), props) : XR_ERROR_RUNTIME_FAILURE;
    if (XR_SUCCEEDED(r)) {
        LOGI("xr", "PC OpenXR runtime: %s", props->runtimeName);
        // Meta's SDKs enable their Quest paths for Meta's runtime.
        std::strncpy(props->runtimeName, "Oculus", XR_MAX_RUNTIME_NAME_SIZE - 1);
        props->runtimeVersion = XR_MAKE_VERSION(83, 0, 0);
    }
    return result(r);
}

uint64_t GetSystemProperties(const uint64_t* a) {
    auto* props = p<XrSystemProperties>(a[2]);
    auto get = XR_HOST(xrGetSystemProperties);
    XrSystemSpaceWarpPropertiesFB* warp = nullptr;
    for (auto* s = static_cast<XrBaseOutStructure*>(props ? props->next : nullptr); s; s = s->next)
        if (s->type == XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB) warp = reinterpret_cast<XrSystemSpaceWarpPropertiesFB*>(s);
    XrResult r;
    {
        std::optional<ChainFilter> filter;
        if (warp && emulate_space_warp()) filter.emplace(const_cast<const void**>(&props->next), std::initializer_list<XrStructureType>{XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB});
        r = get ? get(reinterpret_cast<XrInstance>(a[0]), static_cast<XrSystemId>(a[1]), props) : XR_ERROR_RUNTIME_FAILURE;
    }
    if (XR_SUCCEEDED(r) && props) {
        xrmeta::report_absent(props->next, g_system_answers.load(std::memory_order_relaxed));
        if (emulated<&xrframe::Emulation::passthrough>() || emulated<&xrframe::Emulation::anchors>())
            xrmixed::report(reinterpret_cast<XrInstance>(a[0]), static_cast<XrSystemId>(a[1]), props->next,
                            xrframe::emulation_from_bits(g_emulated.load(std::memory_order_relaxed)));
        if (emulated<&xrframe::Emulation::color_space>())
            for (auto* s = static_cast<XrBaseOutStructure*>(props->next); s; s = s->next)
                if (s->type == XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB)
                    reinterpret_cast<XrSystemColorSpacePropertiesFB*>(s)->colorSpace = xrmeta::kColorSpaces[0];
    }
    if (XR_SUCCEEDED(r) && warp && emulate_space_warp()) {
        // A quarter of the eye resolution in each direction, as on a Quest.
        auto views = XR_HOST(xrEnumerateViewConfigurationViews);
        XrViewConfigurationView view[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        uint32_t n = 0;
        if (views && XR_SUCCEEDED(views(reinterpret_cast<XrInstance>(a[0]), static_cast<XrSystemId>(a[1]),
                                        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, view)) && n > 0) {
            warp->recommendedMotionVectorImageRectWidth = std::max(1u, view[0].recommendedImageRectWidth / 4);
            warp->recommendedMotionVectorImageRectHeight = std::max(1u, view[0].recommendedImageRectHeight / 4);
        } else {
            warp->recommendedMotionVectorImageRectWidth = 464;
            warp->recommendedMotionVectorImageRectHeight = 512;
        }
    }
    if (XR_SUCCEEDED(r)) {
        LOGI("xr", "headset: %s (vendor %x)", props->systemName, props->vendorId);
        std::strncpy(props->systemName, "Meta Quest 3", XR_MAX_SYSTEM_NAME_SIZE - 1);
        props->vendorId = 0x2833;
    }
    return result(r);
}

int64_t qpc_now() { return os::ticks_now(); }
int64_t qpc_frequency() {
    static const int64_t f = os::ticks_per_second();
    return f;
}

XrResult time_of_counter(XrInstance instance, int64_t ticks, XrTime* out) {
#ifdef _WIN32
    auto convert = reinterpret_cast<PFN_xrConvertWin32PerformanceCounterToTimeKHR>(host_only(g_counter_to_time, instance));
    LARGE_INTEGER value;
    value.QuadPart = ticks;
#else
    auto convert = reinterpret_cast<PFN_xrConvertTimespecTimeToTimeKHR>(host_only(g_counter_to_time, instance));
    const struct timespec value{static_cast<time_t>(ticks / 1000000000), static_cast<long>(ticks % 1000000000)};
#endif
    return convert ? convert(instance, &value, out) : XR_ERROR_FUNCTION_UNSUPPORTED;
}
XrResult counter_of_time(XrInstance instance, XrTime time, int64_t* ticks) {
#ifdef _WIN32
    auto convert = reinterpret_cast<PFN_xrConvertTimeToWin32PerformanceCounterKHR>(host_only(g_time_to_counter, instance));
    LARGE_INTEGER value{};
#else
    auto convert = reinterpret_cast<PFN_xrConvertTimeToTimespecTimeKHR>(host_only(g_time_to_counter, instance));
    struct timespec value{};
#endif
    if (!convert) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const XrResult r = convert(instance, time, &value);
#ifdef _WIN32
    *ticks = value.QuadPart;
#else
    *ticks = static_cast<int64_t>(value.tv_sec) * 1000000000 + value.tv_nsec;
#endif
    return r;
}

// XR_KHR_convert_timespec_time: the guest's CLOCK_MONOTONIC is os::ticks_now's
// counter in nanoseconds.
uint64_t ConvertTimespecTimeToTimeKHR(const uint64_t* a) {
    const auto* ts = p<const int64_t>(a[1]);  // struct timespec (arm64): tv_sec, tv_nsec
    auto* time = p<XrTime>(a[2]);
    if (!ts || !time) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    // Seconds and nanoseconds separately: no product that can wrap.
    return result(time_of_counter(reinterpret_cast<XrInstance>(a[0]), xrframe::timespec_to_counter(ts[0], ts[1], qpc_frequency()), time));
}
uint64_t ConvertTimeToTimespecTimeKHR(const uint64_t* a) {
    auto* ts = p<int64_t>(a[2]);
    if (!ts) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    int64_t ticks = 0;
    const XrResult r = counter_of_time(reinterpret_cast<XrInstance>(a[0]), static_cast<XrTime>(a[1]), &ticks);
    if (XR_SUCCEEDED(r)) xrframe::counter_to_timespec(ticks, qpc_frequency(), &ts[0], &ts[1]);
    return result(r);
}

std::atomic<uint64_t> g_fake{0x41585242000};
uint64_t CreateDebugUtilsMessengerEXT(const uint64_t* a) {
    *p<uint64_t>(a[2]) = g_fake.fetch_add(1);
    return result(XR_SUCCESS);
}

// --- Vulkan enable2 ---------------------------------------------------------------

// The instance and device are made by the host's Vulkan before the PC's runtime
// sees the call, so what that runtime would refuse is refused here first: a
// system xrGetSystem did not give (as when no headset came), and missing
// create infos. An app that goes on after xrGetSystem failed would otherwise
// hand a null VkPhysicalDevice to the host's Vulkan, which crashes on it.
XrResult check_vulkan_create(XrInstance instance, XrSystemId system, const void* info, const void* vulkan_info, const void* out) {
    if (!info || !vulkan_info || !out) return XR_ERROR_VALIDATION_FAILURE;
    if (system == XR_NULL_SYSTEM_ID) return XR_ERROR_SYSTEM_INVALID;
    if (auto get = XR_HOST(xrGetSystemProperties)) {
        XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
        const XrResult r = get(instance, system, &properties);
        if (r == XR_ERROR_SYSTEM_INVALID || r == XR_ERROR_HANDLE_INVALID || r == XR_ERROR_INSTANCE_LOST) return r;
    }
    return XR_SUCCESS;
}

// XR_KHR_vulkan_enable2 has the runtime create both through the application's
// vkGetInstanceProcAddr, and an application may answer with functions of its
// own: Unity 6 gives back the instance and device it has already. While one of
// the two commands runs, these are the guest's functions for its thread, and
// app_instance_proc is the vkGetInstanceProcAddr the runtime gets. They end in
// libvulkan.so's, which translate the create infos.
// Only for our own runtime. A PC runtime gets the host's functions, as before.
struct AppVulkan {
    uint64_t create_instance = 0, create_device = 0;
};
thread_local AppVulkan t_app_vulkan;
struct AppVulkanScope {
    explicit AppVulkanScope(const AppVulkan& v) { t_app_vulkan = v; }
    ~AppVulkanScope() { t_app_vulkan = {}; }
};

VKAPI_ATTR VkResult VKAPI_CALL app_create_instance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks*, VkInstance* out) {
    return static_cast<VkResult>(call_guest(*current_thread(), t_app_vulkan.create_instance,
                                            {reinterpret_cast<uint64_t>(info), 0, reinterpret_cast<uint64_t>(out)}));
}
VKAPI_ATTR VkResult VKAPI_CALL app_create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info, const VkAllocationCallbacks*,
                                                 VkDevice* out) {
    return static_cast<VkResult>(call_guest(*current_thread(), t_app_vulkan.create_device,
                                            {reinterpret_cast<uint64_t>(physical), reinterpret_cast<uint64_t>(info), 0, reinterpret_cast<uint64_t>(out)}));
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL app_instance_proc(VkInstance instance, const char* name) {
    if (t_app_vulkan.create_instance && std::strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&app_create_instance);
    if (t_app_vulkan.create_device && std::strcmp(name, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&app_create_device);
    const auto host = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr());
    return host ? host(instance, name) : nullptr;
}

// The application's own function of that name; 0 if it is libvulkan.so's.
uint64_t app_function(PFN_vkGetInstanceProcAddr guest_gipa, VkInstance instance, const char* name) {
    if (!g_own_runtime || !guest_gipa) return 0;
    const uint64_t at = call_guest(*current_thread(), reinterpret_cast<uint64_t>(guest_gipa),
                                   {reinterpret_cast<uint64_t>(instance), reinterpret_cast<uint64_t>(name)});
    return at == host_library("libvulkan.so").lookup(name) ? 0 : at;
}

// The instance the application's functions made, for asking them for vkCreateDevice.
std::atomic<VkInstance> g_app_instance{VK_NULL_HANDLE};

uint64_t CreateVulkanInstanceKHR(const uint64_t* a) {
    auto* info = p<const XrVulkanInstanceCreateInfoKHR>(a[1]);
    auto* out = p<VkInstance>(a[2]);
    auto* vk_result = p<VkResult>(a[3]);
    auto create = XR_HOST(xrCreateVulkanInstanceKHR);
    if (!create) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    if (const XrResult refused = check_vulkan_create(reinterpret_cast<XrInstance>(a[0]), info ? info->systemId : XR_NULL_SYSTEM_ID, info,
                                                     info ? info->vulkanCreateInfo : nullptr, out); XR_FAILED(refused)) {
        if (vk_result) *vk_result = VK_ERROR_INITIALIZATION_FAILED;
        return result(refused);
    }
    XrResult xr = XR_SUCCESS;
    if (const uint64_t own = app_function(info->pfnGetInstanceProcAddr, VK_NULL_HANDLE, "vkCreateInstance")) {
        const AppVulkanScope scope({own, 0});
        XrVulkanInstanceCreateInfoKHR ci = *info;
        ci.pfnGetInstanceProcAddr = &app_instance_proc;
        ci.vulkanAllocator = nullptr;
        VkResult r = VK_ERROR_INITIALIZATION_FAILED;
        xr = create(reinterpret_cast<XrInstance>(a[0]), &ci, out, &r);
        if (XR_SUCCEEDED(xr) && r == VK_SUCCESS) g_app_instance = *out;
        LOGI("xr", "VkInstance from the application's vkCreateInstance: %d", static_cast<int>(r));
        if (vk_result) *vk_result = r;
        return result(xr);
    }
    const int32_t vr = vulkan_create_instance_with(info->vulkanCreateInfo, [&](const void* host_info) {
        XrVulkanInstanceCreateInfoKHR ci = *info;
        ci.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr());
        ci.vulkanCreateInfo = static_cast<const VkInstanceCreateInfo*>(host_info);
        ci.vulkanAllocator = nullptr;
        VkResult r = VK_SUCCESS;
        xr = create(reinterpret_cast<XrInstance>(a[0]), &ci, out, &r);
        return XR_SUCCEEDED(xr) ? static_cast<int32_t>(r) : static_cast<int32_t>(VK_ERROR_INITIALIZATION_FAILED);
    }, reinterpret_cast<uint64_t*>(out));
    if (vk_result) *vk_result = static_cast<VkResult>(vr);
    return result(xr);
}

// The commands that call the application's functions.
bool calls_guest(const char* name) {
    return std::strcmp(name, "xrCreateVulkanInstanceKHR") == 0 || std::strcmp(name, "xrCreateVulkanDeviceKHR") == 0;
}

uint64_t CreateVulkanDeviceKHR(const uint64_t* a) {
    auto* info = p<const XrVulkanDeviceCreateInfoKHR>(a[1]);
    auto* out = p<VkDevice>(a[2]);
    auto* vk_result = p<VkResult>(a[3]);
    auto create = XR_HOST(xrCreateVulkanDeviceKHR);
    if (!create) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    XrResult refused = check_vulkan_create(reinterpret_cast<XrInstance>(a[0]), info ? info->systemId : XR_NULL_SYSTEM_ID, info,
                                           info ? info->vulkanCreateInfo : nullptr, out);
    if (XR_SUCCEEDED(refused) && !info->vulkanPhysicalDevice) refused = XR_ERROR_VALIDATION_FAILURE;
    if (XR_FAILED(refused)) {
        if (vk_result) *vk_result = VK_ERROR_INITIALIZATION_FAILED;
        return result(refused);
    }
    XrResult xr = XR_SUCCESS;
    const VkInstance app_instance = g_app_instance;
    if (const uint64_t own = app_instance ? app_function(info->pfnGetInstanceProcAddr, app_instance, "vkCreateDevice") : 0) {
        const AppVulkanScope scope({0, own});
        XrVulkanDeviceCreateInfoKHR ci = *info;
        ci.pfnGetInstanceProcAddr = &app_instance_proc;
        ci.vulkanAllocator = nullptr;
        VkResult r = VK_ERROR_INITIALIZATION_FAILED;
        xr = create(reinterpret_cast<XrInstance>(a[0]), &ci, out, &r);
        LOGI("xr", "VkDevice from the application's vkCreateDevice: %d", static_cast<int>(r));
        if (vk_result) *vk_result = r;
        return result(xr);
    }
    const int32_t vr = vulkan_create_device_with(reinterpret_cast<uint64_t>(info->vulkanPhysicalDevice), info->vulkanCreateInfo,
                                                 [&](const void* host_info) {
        XrVulkanDeviceCreateInfoKHR ci = *info;
        ci.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr());
        ci.vulkanCreateInfo = static_cast<const VkDeviceCreateInfo*>(host_info);
        ci.vulkanAllocator = nullptr;
        VkResult r = VK_SUCCESS;
        xr = create(reinterpret_cast<XrInstance>(a[0]), &ci, out, &r);
        return XR_SUCCEEDED(xr) ? static_cast<int32_t>(r) : static_cast<int32_t>(VK_ERROR_INITIALIZATION_FAILED);
    }, reinterpret_cast<uint64_t*>(out));
    if (vk_result) *vk_result = static_cast<VkResult>(vr);
    return result(xr);
}

// Quest runtimes support LOCAL_FLOOR without XR_EXT_local_floor being
// enabled; PC runtimes that lack it get STAGE (the floor-level space) instead.
uint64_t CreateReferenceSpace(const uint64_t* a) {
    auto fn = XR_HOST(xrCreateReferenceSpace);
    auto* info = p<const XrReferenceSpaceCreateInfo>(a[1]);
    if (!fn || !info) return result(fn ? XR_ERROR_VALIDATION_FAILURE : XR_ERROR_FUNCTION_UNSUPPORTED);
    const auto session = reinterpret_cast<XrSession>(a[0]);
    auto* out = p<XrSpace>(a[2]);
    // Shift the floor's origin once. The host then locates eyes, controllers
    // and submitted layers in the same space, including during crouches.
    static const float lift = xrframe::floor_lift(std::getenv("AXRB_XR_FLOOR_LIFT_M"));
    auto adjusted = xrframe::adjust_floor(*info, lift);
    if (adjusted.poseInReferenceSpace.position.y != info->poseInReferenceSpace.position.y)
        LOGI("xr", "floor space %d: raising tracked height by %.3f m", int(info->referenceSpaceType), lift);
    XrResult r = fn(session, &adjusted, out);
    if (r == XR_ERROR_REFERENCE_SPACE_UNSUPPORTED) {
        XrReferenceSpaceCreateInfo fallback = *info;
        fallback.referenceSpaceType =
            info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE ? XR_REFERENCE_SPACE_TYPE_LOCAL : XR_REFERENCE_SPACE_TYPE_STAGE;
        auto shifted = xrframe::adjust_floor(fallback, lift);
        r = fn(session, &shifted, out);
        if (XR_FAILED(r) && fallback.referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL) {
            fallback.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            r = fn(session, &fallback, out);
        }
        LOGI("xr", "reference space %d unsupported by the runtime: using %d (%d)", static_cast<int>(info->referenceSpaceType),
             static_cast<int>(fallback.referenceSpaceType), static_cast<int>(r));
    }
    if (XR_SUCCEEDED(r) && out && *out && g_steamvr.load()) g_reference_spaces.add(session, *out);
    return result(r);
}

// --- emulated foveation (xrframe::kEmulatedExtensions) ------------------------------

uint64_t CreateFoveationProfileFB(const uint64_t* a) {
    if (!emulate_foveation()) {
        auto fn = XR_HOST(xrCreateFoveationProfileFB);
        return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), p<const XrFoveationProfileCreateInfoFB>(a[1]), p<XrFoveationProfileFB>(a[2]))
                         : XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    if (!a[1] || !a[2]) return result(XR_ERROR_VALIDATION_FAILURE);
    *p<uint64_t>(a[2]) = g_fake.fetch_add(1);
    return result(XR_SUCCESS);
}
uint64_t DestroyFoveationProfileFB(const uint64_t* a) {
    if (!emulate_foveation()) {
        auto fn = XR_HOST(xrDestroyFoveationProfileFB);
        return result(fn ? fn(reinterpret_cast<XrFoveationProfileFB>(a[0])) : XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    return result(XR_SUCCESS);
}
// XR_FB_swapchain_update_state: the only state the guest can set is the
// foveation profile of a swapchain (and with the PC runtime's own extension
// absent, nothing else exists to update).
uint64_t UpdateSwapchainFB(const uint64_t* a) {
    if (const auto layers = session_layers(); layers && layers->is_surface(reinterpret_cast<XrSwapchain>(a[0]))) {
        const auto* state = p<const XrSwapchainStateBaseHeaderFB>(a[1]);
        if (!state) return result(XR_ERROR_VALIDATION_FAILURE);
        if (state->type == kSurfaceDimensions) {
            const auto* size = reinterpret_cast<const SurfaceDimensions*>(state);
            layers->resize_surface(reinterpret_cast<XrSwapchain>(a[0]), size->width, size->height);
        }
        return result(XR_SUCCESS);
    }
    if (!emulate_swapchain_state()) {
        auto fn = XR_HOST(xrUpdateSwapchainFB);
        return result(fn ? fn(reinterpret_cast<XrSwapchain>(a[0]), p<const XrSwapchainStateBaseHeaderFB>(a[1])) : XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    return result(a[1] ? XR_SUCCESS : XR_ERROR_VALIDATION_FAILURE);
}
uint64_t GetSwapchainStateFB(const uint64_t* a) {
    if (!emulate_swapchain_state()) {
        auto fn = XR_HOST(xrGetSwapchainStateFB);
        return result(fn ? fn(reinterpret_cast<XrSwapchain>(a[0]), p<XrSwapchainStateBaseHeaderFB>(a[1])) : XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    auto* state = p<XrSwapchainStateBaseHeaderFB>(a[1]);
    if (!state) return result(XR_ERROR_VALIDATION_FAILURE);
    if (state->type == XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB) {
        auto* f = reinterpret_cast<XrSwapchainStateFoveationFB*>(state);
        f->flags = 0;
        f->profile = XR_NULL_HANDLE;
        return result(XR_SUCCESS);
    }
    if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB) {
        // The compositor's sampling of a layer, as a Quest's defaults.
        auto* v = reinterpret_cast<XrSwapchainStateSamplerVulkanFB*>(state);
        v->minFilter = v->magFilter = VK_FILTER_LINEAR;
        v->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        v->wrapModeS = v->wrapModeT = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        v->swizzleRed = v->swizzleGreen = v->swizzleBlue = v->swizzleAlpha = VK_COMPONENT_SWIZZLE_IDENTITY;
        v->maxAnisotropy = 1.0f;
        v->borderColor = {0.0f, 0.0f, 0.0f, 0.0f};
        return result(XR_SUCCESS);
    }
    return result(XR_ERROR_VALIDATION_FAILURE);
}
// --- emulated XR_META_recommended_layer_resolution -------------------------------------

uint64_t GetRecommendedLayerResolutionMETA(const uint64_t* a) {
    auto* info = p<const XrRecommendedLayerResolutionGetInfoMETA>(a[1]);
    auto* resolution = p<XrRecommendedLayerResolutionMETA>(a[2]);
    if (!emulated<&xrframe::Emulation::recommended_resolution>()) {
        // The PC runtime's own extension, if it has it and the game enabled it.
        auto fn = XR_HOST(xrGetRecommendedLayerResolutionMETA);
        return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), info, resolution) : XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    return result(xrframe::no_recommended_layer_resolution(info, resolution));
}

// --- emulated Meta extensions (meta_extensions.h) ----------------------------------------

xrmeta::HapticTarget haptic_target(const uint64_t* a) {
    const auto* info = p<const XrHapticActionInfo>(a[1]);
    return {a[0], reinterpret_cast<uint64_t>(info->action), info->subactionPath};
}
uint64_t ApplyHapticFeedback(const uint64_t* a) {
    auto fn = XR_HOST(xrApplyHapticFeedback);
    const auto* header = p<const XrHapticBaseHeader>(a[2]);
    if (!fn) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    if (!a[1] || !header) return result(XR_ERROR_VALIDATION_FAILURE);
    const xrmeta::HapticTarget target = haptic_target(a);
    if (header->type == XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB && emulated<&xrframe::Emulation::haptic_envelope>()) {
        const auto* e = reinterpret_cast<const XrHapticAmplitudeEnvelopeVibrationFB*>(header);
        if (!e->amplitudeCount || !e->amplitudes) return result(XR_ERROR_VALIDATION_FAILURE);
        return result(haptics().play(target, xrmeta::envelope_segments(e->amplitudes, e->amplitudeCount, e->duration), false));
    }
    if (header->type == XR_TYPE_HAPTIC_PCM_VIBRATION_FB && emulated<&xrframe::Emulation::haptic_pcm>()) {
        const auto* e = reinterpret_cast<const XrHapticPcmVibrationFB*>(header);
        if (!e->bufferSize || !e->buffer || !e->samplesConsumed || !(e->sampleRate > 0)) return result(XR_ERROR_VALIDATION_FAILURE);
        const uint32_t n = xrmeta::pcm_room(e->bufferSize, e->append ? haptics().pending(target) : 0, e->sampleRate);
        *e->samplesConsumed = n;
        return result(haptics().play(target, xrmeta::pcm_segments(e->buffer, n, e->sampleRate), e->append != XR_FALSE));
    }
    haptics().stop(target);  // a new effect replaces the one playing
    return result(fn(reinterpret_cast<XrSession>(a[0]), p<const XrHapticActionInfo>(a[1]), header));
}
uint64_t StopHapticFeedback(const uint64_t* a) {
    auto fn = XR_HOST(xrStopHapticFeedback);
    if (!fn) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    if (!a[1]) return result(XR_ERROR_VALIDATION_FAILURE);
    haptics().stop(haptic_target(a));
    return result(fn(reinterpret_cast<XrSession>(a[0]), p<const XrHapticActionInfo>(a[1])));
}
// 0 for an action that no device is bound to, as the extension asks.
uint64_t GetDeviceSampleRateFB(const uint64_t* a) {
    const auto* info = p<const XrHapticActionInfo>(a[1]);
    auto* state = p<XrDevicePcmSampleRateStateFB>(a[2]);
    if (!emulated<&xrframe::Emulation::haptic_pcm>()) {
        auto fn = XR_HOST(xrGetDeviceSampleRateFB);
        return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), info, state) : XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    if (!info || !state) return result(XR_ERROR_VALIDATION_FAILURE);
    auto sources = XR_HOST(xrEnumerateBoundSourcesForAction);
    XrBoundSourcesForActionEnumerateInfo which{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO};
    which.action = info->action;
    uint32_t n = 0;
    const XrResult r = sources ? sources(reinterpret_cast<XrSession>(a[0]), &which, 0, &n, nullptr) : XR_ERROR_FUNCTION_UNSUPPORTED;
    if (XR_FAILED(r)) return result(r);
    state->sampleRate = n ? xrmeta::kHapticSampleRate : 0.0f;
    return result(XR_SUCCESS);
}
uint64_t GetOpenGLESGraphicsRequirementsKHR(const uint64_t* a) {
    auto* requirements = p<xrlayers::GlesRequirements>(a[2]);
    if (!requirements) return result(XR_ERROR_VALIDATION_FAILURE);
    requirements->min = XR_MAKE_VERSION(3, 0, 0);
    requirements->max = XR_MAKE_VERSION(3, 2, 0);
    return result(XR_SUCCESS);
}

// The steps XR_KHR_vulkan_enable asks for before a session on ANGLE's device.
bool check_vulkan(XrInstance instance, XrSystemId system, const XrGraphicsBindingVulkanKHR& binding) {
    const auto requirements = reinterpret_cast<PFN_xrGetVulkanGraphicsRequirementsKHR>(host_fn(instance, "xrGetVulkanGraphicsRequirementsKHR"));
    const auto device = reinterpret_cast<PFN_xrGetVulkanGraphicsDeviceKHR>(host_fn(instance, "xrGetVulkanGraphicsDeviceKHR"));
    XrGraphicsRequirementsVulkanKHR r{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    if (!requirements || !device || XR_FAILED(requirements(instance, system, &r))) return false;
    VkPhysicalDevice wanted = VK_NULL_HANDLE;
    if (XR_FAILED(device(instance, system, binding.instance, &wanted))) return false;
    if (wanted != binding.physicalDevice) LOGW("xr", "the headset is on another GPU than the one OpenGL ES draws with");
    return true;
}

// What the host's runtime wants of a device made for the session.
xrlayers::VulkanWishes vulkan_wishes(XrInstance instance, XrSystemId system) {
    const auto names = [&](const char* function) {
        const auto fn = reinterpret_cast<PFN_xrGetVulkanDeviceExtensionsKHR>(host_fn(instance, function));
        uint32_t n = 0;
        if (!fn || XR_FAILED(fn(instance, system, 0, &n, nullptr)) || !n) return std::string();
        std::string text(n, 0);
        if (XR_FAILED(fn(instance, system, n, &n, text.data()))) return std::string();
        return std::string(text.c_str());
    };
    xrlayers::VulkanWishes w;
    w.instance_extensions = names("xrGetVulkanInstanceExtensionsKHR");
    w.device_extensions = names("xrGetVulkanDeviceExtensionsKHR");
    w.physical = [=](VkInstance vk) {
        const auto device = reinterpret_cast<PFN_xrGetVulkanGraphicsDeviceKHR>(host_fn(instance, "xrGetVulkanGraphicsDeviceKHR"));
        VkPhysicalDevice out = VK_NULL_HANDLE;
        return device && XR_SUCCEEDED(device(instance, system, vk, &out)) ? out : VK_NULL_HANDLE;
    };
    return w;
}

uint64_t CreateSession(const uint64_t* a) {
    auto fn = XR_HOST(xrCreateSession);
    auto* info = p<const XrSessionCreateInfo>(a[1]);
    auto* out = p<XrSession>(a[2]);
    if (!fn) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    const auto instance = reinterpret_cast<XrInstance>(a[0]);
    const xrframe::Emulation e = emulation_of(instance);
    XrSessionCreateInfo host = *info;
    XrGraphicsBindingVulkanKHR binding{};
    std::shared_ptr<xrlayers::GlesSession> gles;
    if (const xrlayers::GlesBinding* app = e.gles ? xrlayers::gles_binding(info->next) : nullptr) {
        gles = xrlayers::GlesSession::make(*app, vulkan_wishes(instance, info->systemId), &binding);
        if (!gles || !check_vulkan(instance, info->systemId, binding)) {
            LOGW("xr", "no OpenXR session for OpenGL ES: ANGLE shares no images with a Vulkan device");
            return result(XR_ERROR_GRAPHICS_DEVICE_INVALID);
        }
        host.next = &binding;
    } else {
        for (auto* s = static_cast<const XrBaseInStructure*>(info->next); s; s = s->next)
            if (s->type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) binding = *reinterpret_cast<const XrGraphicsBindingVulkanKHR*>(s);
    }
    XrResult r;
    {
        std::unique_lock<std::recursive_mutex> queue;
        if (gles) queue = std::unique_lock<std::recursive_mutex>(angle_queue_lock());
        r = fn(instance, &host, out);
    }
    if (XR_FAILED(r)) return result(r);
    xrlayers::Missing missing;
    missing.cylinder = e.layer_cylinder;
    missing.equirect = e.layer_equirect;
    missing.equirect2 = e.layer_equirect2;
    missing.cube = e.layer_cube;
    missing.colour = e.layer_colour;
    missing.blend = e.layer_blend;
    missing.flip = e.layer_flip;
    if (!e.surfaces && !missing.any() && !gles) return result(r);
    xrlayers::HostXr xr;
    xr.create_swapchain = [](XrSession s, const XrSwapchainCreateInfo* i, XrSwapchain* o) { return with_queue(XR_HOST(xrCreateSwapchain), s, i, o); };
    xr.destroy_swapchain = [](XrSwapchain s) { return with_queue(XR_HOST(xrDestroySwapchain), s); };
    xr.enumerate_images = XR_HOST(xrEnumerateSwapchainImages);
    xr.enumerate_formats = XR_HOST(xrEnumerateSwapchainFormats);
    xr.acquire = [](XrSwapchain s, const XrSwapchainImageAcquireInfo* i, uint32_t* o) { return with_queue(XR_HOST(xrAcquireSwapchainImage), s, i, o); };
    xr.wait = XR_HOST(xrWaitSwapchainImage);
    xr.release = [](XrSwapchain s, const XrSwapchainImageReleaseInfo* i) { return with_queue(XR_HOST(xrReleaseSwapchainImage), s, i); };
    xr.locate_views = XR_HOST(xrLocateViews);
    xr.enumerate_views = XR_HOST(xrEnumerateViewConfigurationViews);
    xr.create_space = XR_HOST(xrCreateReferenceSpace);
    xr.destroy_space = XR_HOST(xrDestroySpace);
    if (gles && xr.complete()) {
        gles->started(xr, *out);
        set_gles(gles);
        LOGI("xr", "the session's images are OpenGL ES textures");
    }
    auto graphics = xr.complete() && binding.device ? xrlayers::vulkan_device(binding, gles ? &angle_queue_lock() : nullptr) : nullptr;
    if (graphics) set_layers(std::make_shared<xrlayers::SessionLayers>(xr, std::move(graphics), instance, info->systemId, *out, missing), *out);
    else LOGW("xr", "no Surface swapchains and drawn layers for this session's graphics API");
    return result(r);
}

// The handles an effect in progress uses must not go while it plays.
uint64_t DestroySession(const uint64_t* a) {
    haptics().clear();
    if (session_layers() && reinterpret_cast<XrSession>(a[0]) == g_layers_session) set_layers(nullptr, XR_NULL_HANDLE);
    const auto gles = gles_session();
    const auto device = gles ? gles->share() : nullptr;  // the host's session still uses it
    set_gles(nullptr);
    xrmixed::session_ended();
    g_reference_spaces.forget(reinterpret_cast<XrSession>(a[0]));
    auto fn = XR_HOST(xrDestroySession);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t DestroyActionSet(const uint64_t* a) {
    haptics().clear();
    auto fn = XR_HOST(xrDestroyActionSet);
    return result(fn ? fn(reinterpret_cast<XrActionSet>(a[0])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t DestroyAction(const uint64_t* a) {
    haptics().stop_action(a[0]);
    auto fn = XR_HOST(xrDestroyAction);
    return result(fn ? fn(reinterpret_cast<XrAction>(a[0])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}

uint64_t PollEvent(const uint64_t* a) {
    if (xrmixed::poll(p<XrEventDataBuffer>(a[1]))) return result(XR_SUCCESS);
    auto fn = XR_HOST(xrPollEvent);
    return result(fn ? fn(reinterpret_cast<XrInstance>(a[0]), p<XrEventDataBuffer>(a[1])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t DestroySpace(const uint64_t* a) {
    auto fn = XR_HOST(xrDestroySpace);
    if (!fn) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    const auto space = reinterpret_cast<XrSpace>(a[0]);
    xrmixed::space_destroyed(space);
    return result(g_steamvr.load() ? g_reference_spaces.retire(space, fn) : fn(space));
}

// Which hand each tracker is of, for its mesh.
std::mutex g_trackers_lock;
std::map<XrHandTrackerEXT, bool> g_trackers;  // left

uint64_t CreateHandTrackerEXT(const uint64_t* a) {
    auto fn = XR_HOST(xrCreateHandTrackerEXT);
    const auto* info = p<const XrHandTrackerCreateInfoEXT>(a[1]);
    if (!fn || !info) return result(fn ? XR_ERROR_VALIDATION_FAILURE : XR_ERROR_FUNCTION_UNSUPPORTED);
    XrHandTrackerCreateInfoEXT ci = *info;
    std::optional<ChainFilter> filter;
    if (emulated<&xrframe::Emulation::hand_source>())
        filter.emplace(const_cast<const void**>(&ci.next), std::initializer_list<XrStructureType>{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT});
    const XrResult r = fn(reinterpret_cast<XrSession>(a[0]), &ci, p<XrHandTrackerEXT>(a[2]));
    if (XR_SUCCEEDED(r)) {
        std::lock_guard<std::mutex> held(g_trackers_lock);
        g_trackers[*p<XrHandTrackerEXT>(a[2])] = info->hand == XR_HAND_LEFT_EXT;
    }
    return result(r);
}
uint64_t GetHandMeshFB(const uint64_t* a) {
    const auto tracker = reinterpret_cast<XrHandTrackerEXT>(a[0]);
    auto* out = p<XrHandTrackingMeshFB>(a[1]);
    if (!emulated<&xrframe::Emulation::hand_mesh>()) {
        auto fn = XR_HOST(xrGetHandMeshFB);
        return result(fn ? fn(tracker, out) : XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    bool left;
    {
        std::lock_guard<std::mutex> held(g_trackers_lock);
        const auto it = g_trackers.find(tracker);
        if (it == g_trackers.end()) return result(XR_ERROR_HANDLE_INVALID);
        left = it->second;
    }
    static const std::unique_ptr<xrmeta::HandShape> hands[] = {xrmeta::hand_shape(false), xrmeta::hand_shape(true)};
    return result(xrmeta::get_hand_mesh(*hands[left], out));
}

uint64_t LocateHandJointsEXT(const uint64_t* a) {
    auto fn = XR_HOST(xrLocateHandJointsEXT);
    auto* locations = p<XrHandJointLocationsEXT>(a[2]);
    if (!fn) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    // What is chained to the locations and answered here.
    XrHandTrackingAimStateFB* aim = nullptr;
    XrHandTrackingScaleFB* scale = nullptr;
    XrHandTrackingCapsulesStateFB* capsules = nullptr;
    XrHandTrackingDataSourceStateEXT* source = nullptr;
    for (auto* s = static_cast<XrBaseOutStructure*>(locations ? locations->next : nullptr); s; s = s->next) {
        if (s->type == XR_TYPE_HAND_TRACKING_AIM_STATE_FB && emulated<&xrframe::Emulation::hand_aim>()) aim = reinterpret_cast<XrHandTrackingAimStateFB*>(s);
        if (s->type == XR_TYPE_HAND_TRACKING_SCALE_FB && emulated<&xrframe::Emulation::hand_mesh>()) scale = reinterpret_cast<XrHandTrackingScaleFB*>(s);
        if (s->type == XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB && emulated<&xrframe::Emulation::hand_capsules>())
            capsules = reinterpret_cast<XrHandTrackingCapsulesStateFB*>(s);
        if (s->type == XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT && emulated<&xrframe::Emulation::hand_source>())
            source = reinterpret_cast<XrHandTrackingDataSourceStateEXT*>(s);
    }
    XrResult r;
    {
        // A null type (0, XR_TYPE_UNKNOWN) stands for what is passed on.
        const auto drop = [](const void* given, XrStructureType type) { return given ? type : XR_TYPE_UNKNOWN; };
        std::optional<ChainFilter> filter;
        if (aim || scale || capsules || source)
            filter.emplace(const_cast<const void**>(&locations->next),
                           std::initializer_list<XrStructureType>{drop(aim, XR_TYPE_HAND_TRACKING_AIM_STATE_FB), drop(scale, XR_TYPE_HAND_TRACKING_SCALE_FB),
                                                                  drop(capsules, XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB),
                                                                  drop(source, XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT)});
        r = fn(reinterpret_cast<XrHandTrackerEXT>(a[0]), p<const XrHandJointsLocateInfoEXT>(a[1]), locations);
    }
    if (XR_FAILED(r)) return result(r);
    if (aim) xrmeta::aim_from_joints(*locations, *aim);
    if (scale) {  // the joints are as large as the hand is
        scale->sensorOutput = 1;
        scale->currentOutput = scale->overrideHandScale ? scale->overrideValueInput : 1;
    }
    if (capsules) xrmeta::capsules_from_joints(*locations, capsules);
    if (source) {
        source->isActive = locations->isActive;
        source->dataSource = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
    }
    return result(r);
}

uint64_t EnumerateColorSpacesFB(const uint64_t* a) {
    if (emulated<&xrframe::Emulation::color_space>())
        return result(xrmeta::enumerate(xrmeta::kColorSpaces, static_cast<uint32_t>(std::size(xrmeta::kColorSpaces)), static_cast<uint32_t>(a[1]),
                                        p<uint32_t>(a[2]), p<XrColorSpaceFB>(a[3])));
    auto fn = XR_HOST(xrEnumerateColorSpacesFB);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), static_cast<uint32_t>(a[1]), p<uint32_t>(a[2]), p<XrColorSpaceFB>(a[3]))
                     : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t SetColorSpaceFB(const uint64_t* a) {
    if (emulated<&xrframe::Emulation::color_space>()) return result(xrmeta::set_color_space(static_cast<XrColorSpaceFB>(a[1])));
    auto fn = XR_HOST(xrSetColorSpaceFB);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), static_cast<XrColorSpaceFB>(a[1])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t PerfSettingsSetPerformanceLevelEXT(const uint64_t* a) {
    if (emulated<&xrframe::Emulation::performance>())  // hints for a mobile chip's clocks
        return result(xrmeta::performance_hint(static_cast<uint32_t>(a[1]), static_cast<uint32_t>(a[2])));
    auto fn = XR_HOST(xrPerfSettingsSetPerformanceLevelEXT);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), static_cast<XrPerfSettingsDomainEXT>(a[1]), static_cast<XrPerfSettingsLevelEXT>(a[2]))
                     : XR_ERROR_FUNCTION_UNSUPPORTED);
}
// The PC's runtime has one rate, its display's. It is learnt from the frames
// and stays what the app was first told.
float the_refresh_rate() {
    float rate = g_refresh_rate.load(std::memory_order_relaxed);
    if (rate > 0) return rate;
    const float now = xrmeta::refresh_rate(g_frame_period.load(std::memory_order_relaxed), 90.0f);
    return g_refresh_rate.compare_exchange_strong(rate, now, std::memory_order_relaxed) ? now : rate;
}
uint64_t EnumerateDisplayRefreshRatesFB(const uint64_t* a) {
    if (emulated<&xrframe::Emulation::refresh_rate>()) {
        const float rate = the_refresh_rate();
        return result(xrmeta::enumerate(&rate, 1, static_cast<uint32_t>(a[1]), p<uint32_t>(a[2]), p<float>(a[3])));
    }
    auto fn = XR_HOST(xrEnumerateDisplayRefreshRatesFB);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), static_cast<uint32_t>(a[1]), p<uint32_t>(a[2]), p<float>(a[3]))
                     : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t GetDisplayRefreshRateFB(const uint64_t* a) {
    if (emulated<&xrframe::Emulation::refresh_rate>()) {
        if (!a[1]) return result(XR_ERROR_VALIDATION_FAILURE);
        *p<float>(a[1]) = the_refresh_rate();
        return result(XR_SUCCESS);
    }
    auto fn = XR_HOST(xrGetDisplayRefreshRateFB);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), p<float>(a[1])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}

uint64_t CreateSwapchain(const uint64_t* a) {
    auto fn = XR_HOST(xrCreateSwapchain);
    if (!fn) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    auto* info = p<XrSwapchainCreateInfo>(a[1]);
    if (!info) return result(XR_ERROR_VALIDATION_FAILURE);
    XrSwapchainCreateInfo ci = *info;
    // OVRPlugin asks for motion-vector swapchains of 0x0 when space warp is
    // unavailable; images of no size make the GPU fault. 1x1 ones are unused.
    if (!ci.width || !ci.height) {
        ci.width = std::max(ci.width, 1u);
        ci.height = std::max(ci.height, 1u);
    }
    std::optional<ChainFilter> filter;
    if (emulate_foveation()) filter.emplace(const_cast<const void**>(&ci.next), std::initializer_list<XrStructureType>{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB});
    const auto layers = session_layers();
    const bool track = layers && layers->tracks();
    if (track) ci.usageFlags |= XR_SWAPCHAIN_USAGE_SAMPLED_BIT;  // for the layers drawn here
    if (const auto gles = gles_session()) {
        XrSwapchainCreateInfo host;
        const XrResult made = gles->create(ci, &host, p<XrSwapchain>(a[2]));
        if (XR_SUCCEEDED(made) && track) layers->created(*p<XrSwapchain>(a[2]), host);
        return result(made);
    }
    XrResult r = fn(reinterpret_cast<XrSession>(a[0]), &ci, p<XrSwapchain>(a[2]));
    if (XR_FAILED(r) && ci.faceCount == 6 && emulated<&xrframe::Emulation::layer_cube>()) {
        // A runtime without cube layers may have no cube swapchains: the same
        // images as an array, which is what the drawing here reads them as.
        ci.faceCount = 1;
        ci.arraySize = std::max(ci.arraySize, 1u) * 6;
        r = fn(reinterpret_cast<XrSession>(a[0]), &ci, p<XrSwapchain>(a[2]));
    }
    if (XR_SUCCEEDED(r) && track) layers->created(*p<XrSwapchain>(a[2]), ci);
    return result(r);
}

uint64_t CreateSwapchainAndroidSurfaceKHR(const uint64_t* a) {
    const auto* info = p<const XrSwapchainCreateInfo>(a[1]);
    if (!info || !a[2] || !a[3]) return result(XR_ERROR_VALIDATION_FAILURE);
    const auto layers = session_layers();
    if (!layers) return result(XR_ERROR_RUNTIME_FAILURE);
    const XrResult r = layers->create_surface(*info, p<XrSwapchain>(a[2]), p<jobject>(a[3]));
    LOGI("xr", "a Surface swapchain of %ux%u = %d", info->width, info->height, r);
    return result(r);
}
uint64_t DestroySwapchain(const uint64_t* a) {
    const auto swapchain = reinterpret_cast<XrSwapchain>(a[0]);
    if (const auto layers = session_layers()) {
        if (layers->destroy_surface(swapchain)) return result(XR_SUCCESS);
        layers->destroying(swapchain);
    }
    if (const auto gles = gles_session()) gles->destroying(swapchain);
    return result(with_queue(XR_HOST(xrDestroySwapchain), swapchain));
}
uint64_t EnumerateSwapchainFormats(const uint64_t* a) {
    if (const auto gles = gles_session()) return result(gles->formats(static_cast<uint32_t>(a[1]), p<uint32_t>(a[2]), p<int64_t>(a[3])));
    auto fn = XR_HOST(xrEnumerateSwapchainFormats);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), static_cast<uint32_t>(a[1]), p<uint32_t>(a[2]), p<int64_t>(a[3])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t EnumerateSwapchainImages(const uint64_t* a) {
    const auto swapchain = reinterpret_cast<XrSwapchain>(a[0]);
    const auto capacity = static_cast<uint32_t>(a[1]);
    XrResult r = XR_SUCCESS;
    if (const auto gles = gles_session(); gles && gles->images(swapchain, capacity, p<uint32_t>(a[2]), p<xrlayers::GlesImage>(a[3]), &r)) return result(r);
    auto fn = XR_HOST(xrEnumerateSwapchainImages);
    return result(fn ? fn(swapchain, capacity, p<uint32_t>(a[2]), p<XrSwapchainImageBaseHeader>(a[3])) : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t AcquireSwapchainImage(const uint64_t* a) {
    const auto swapchain = reinterpret_cast<XrSwapchain>(a[0]);
    const XrResult r = with_queue(XR_HOST(xrAcquireSwapchainImage), swapchain, p<const XrSwapchainImageAcquireInfo>(a[1]), p<uint32_t>(a[2]));
    if (r == XR_SUCCESS)
        if (const auto layers = session_layers(); layers && layers->tracks()) layers->acquired(swapchain, *p<uint32_t>(a[2]));
    if (r == XR_SUCCESS)
        if (const auto gles = gles_session()) gles->acquired(swapchain, *p<uint32_t>(a[2]));
    return result(r);
}
uint64_t ReleaseSwapchainImage(const uint64_t* a) {
    const auto swapchain = reinterpret_cast<XrSwapchain>(a[0]);
    if (const auto gles = gles_session()) gles->releasing(swapchain);
    const XrResult r = with_queue(XR_HOST(xrReleaseSwapchainImage), swapchain, p<const XrSwapchainImageReleaseInfo>(a[1]));
    if (XR_SUCCEEDED(r))
        if (const auto layers = session_layers(); layers && layers->tracks()) layers->released(swapchain);
    return result(r);
}

// --- frame statistics and free-running frames -------------------------------------

// AXRB_XR_FREERUN=<hz>: the game's frames are paced here at <hz> instead of by
// the PC runtime and are not shown (xrWaitFrame/BeginFrame/EndFrame do not
// reach it) -- for measuring how fast a game runs, as the null HMD's
// compositor caps frames at ~32 Hz.
double freerun_hz() {
    static const double hz = [] {
        const char* v = std::getenv("AXRB_XR_FREERUN");
        const double value = v ? std::atof(v) : 0.0;
        // Not a rate (negative, infinite, not a number): frames go to the PC runtime.
        return xrframe::freerun_rate_valid(value) ? value : 0.0;
    }();
    return hz;
}
bool freerun() { return freerun_hz() > 0; }

// Every 5 s: the frame rate and the CPU time per frame of the busiest threads.
void count_frame() {
    static std::mutex lock;
    static int64_t window_start = 0;
    static int frames = 0;
    static std::map<int, int64_t> cpu_before;  // guest tid -> nanoseconds
    static std::map<int, uint64_t> calls_before;  // guest tid -> host calls
    struct Futex {
        uint64_t waits, sleeps, ticks, wakes, hits;
    };
    static std::map<int, Futex> futex_before;
    static int64_t process_before = 0;
    std::lock_guard<std::mutex> held(lock);
    const int64_t now = qpc_now();
    auto thread_cpu = [](os::Thread thread) -> int64_t {
        if (!thread) return 0;
        const os::CpuTimes used = os::thread_times(thread);
        return used.user_ns + used.kernel_ns;
    };
    if (!window_start) {
        window_start = now;
        process_before = os::process_cpu_ns();
        std::lock_guard<std::mutex> threads(process().threads_lock);
        for (auto& [tid, t] : process().threads) {
            cpu_before[tid] = thread_cpu(t->host_thread);
            calls_before[tid] = t->host_calls;
        }
        return;
    }
    ++frames;
    const double seconds = static_cast<double>(now - window_start) / static_cast<double>(qpc_frequency());
    if (seconds < 5.0) return;
    struct Busy {
        double ms;
        std::string name;
        double calls;
        Futex futex;
    };
    std::vector<Busy> busiest;
    double total = 0;
    {
        std::lock_guard<std::mutex> threads(process().threads_lock);
        std::map<int, int64_t> cpu_now;
        std::map<int, uint64_t> calls_now;
        for (auto& [tid, t] : process().threads) {
            const int64_t c = thread_cpu(t->host_thread);
            cpu_now[tid] = c;
            calls_now[tid] = t->host_calls;
            auto before = cpu_before.find(tid);
            const double ms = static_cast<double>(c - (before != cpu_before.end() ? before->second : 0)) / 1e6 / frames;
            auto calls = calls_before.find(tid);
            const double n = static_cast<double>(t->host_calls - (calls != calls_before.end() ? calls->second : 0)) / frames;
            total += ms;
            const Futex now_f{t->futex_waits, t->futex_sleeps, t->futex_sleep_ticks, t->futex_wakes, t->futex_wake_hits};
            const Futex old_f = futex_before[tid];
            futex_before[tid] = now_f;
            busiest.push_back({ms, t->name, n,
                               {now_f.waits - old_f.waits, now_f.sleeps - old_f.sleeps, now_f.ticks - old_f.ticks, now_f.wakes - old_f.wakes,
                                now_f.hits - old_f.hits}});
        }
        cpu_before.swap(cpu_now);
        calls_before.swap(calls_now);
    }
    std::sort(busiest.begin(), busiest.end(), [](const Busy& x, const Busy& y) { return x.ms > y.ms; });
    std::string top;
    char item[96];
    for (size_t i = 0; i < busiest.size() && i < 5; ++i) {
        std::snprintf(item, sizeof item, "%s%s %.2f (%.0f calls)", i ? ", " : "", busiest[i].name.c_str(), busiest[i].ms,
                      busiest[i].calls);
        top += item;
    }
    const int64_t process_now = os::process_cpu_ns();
    LOGI("xr", "%.1f fps (%d frames in %.1f s); CPU ms/frame: process %.2f, guest threads %.2f; %s", frames / seconds, frames,
         seconds, static_cast<double>(process_now - process_before) / 1e6 / frames, total, top.c_str());
    process_before = process_now;
    // AXRB_DIRECT_FUTEX_STATS=1: per frame, each busy thread's futex waits that
    // slept, the time slept, and its wakes (those that found a waiter).
    static const bool futex_stats = [] {
        const char* v = std::getenv("AXRB_DIRECT_FUTEX_STATS");
        return v && v[0] == '1';
    }();
    if (futex_stats) {
        std::string text;
        for (size_t i = 0; i < busiest.size() && i < 8; ++i) {
            const Futex& f = busiest[i].futex;
            std::snprintf(item, sizeof item, "%s%s sleeps %.1f (%.2f ms) wakes %.1f (%.1f hit)", i ? "; " : "", busiest[i].name.c_str(),
                          static_cast<double>(f.sleeps) / frames, static_cast<double>(f.ticks) * 1000.0 / static_cast<double>(qpc_frequency()) / frames,
                          static_cast<double>(f.wakes) / frames, static_cast<double>(f.hits) / frames);
            text += item;
        }
        LOGI("xr", "futex per frame: %s", text.c_str());
    }
    const std::string calls = host_call_stats(25, static_cast<uint64_t>(frames));
    if (!calls.empty()) LOGI("xr", "host calls per frame: %s", calls.c_str());
    window_start = now;
    frames = 0;
}

uint64_t WaitFrame(const uint64_t* a) {
    auto* state = p<XrFrameState>(a[2]);
    if (!freerun()) {
        auto fn = XR_HOST(xrWaitFrame);
        const XrResult r = fn ? fn(reinterpret_cast<XrSession>(a[0]), p<const XrFrameWaitInfo>(a[1]), state) : XR_ERROR_FUNCTION_UNSUPPORTED;
        if (XR_SUCCEEDED(r) && state) g_frame_period.store(state->predictedDisplayPeriod, std::memory_order_relaxed);
        return result(r);
    }
    if (!state) return result(XR_ERROR_VALIDATION_FAILURE);
    static std::mutex lock;
    static int64_t next = 0;
    static const int64_t period = xrframe::freerun_period(qpc_frequency(), freerun_hz());
    int64_t due;
    {
        std::lock_guard<std::mutex> held(lock);
        due = xrframe::freerun_advance(&next, qpc_now(), period);
    }
    // A timer: the wait costs no CPU (spinning would count as the game's).
    const int64_t remaining = due - qpc_now();
    if (remaining > 0) os::sleep_ns(xrframe::counter_to_timer_units(remaining, qpc_frequency()) * 100);
    const XrInstance instance = g_instance.load(std::memory_order_acquire);
    const int64_t display = add_time(due, period);
    XrTime t = 0;
    // Without the runtime's clock: the counter in nanoseconds (the product of
    // counter and 1e9 does not fit 64 bits after minutes of uptime).
    if (XR_FAILED(time_of_counter(instance, display, &t))) t = xrframe::counter_to_nanoseconds(display, qpc_frequency());
    state->predictedDisplayTime = t;
    state->predictedDisplayPeriod = static_cast<XrDuration>(xrframe::freerun_period_nanoseconds(freerun_hz()));
    state->shouldRender = XR_TRUE;
    return result(XR_SUCCESS);
}

uint64_t BeginFrame(const uint64_t* a) {
    if (freerun()) return result(XR_SUCCESS);
    return result(with_queue(XR_HOST(xrBeginFrame), reinterpret_cast<XrSession>(a[0]), p<const XrFrameBeginInfo>(a[1])));
}

void gl_flush() {
    static const auto flush = reinterpret_cast<void(__stdcall*)()>(gles_function("glFlush"));
    if (flush) flush();
}

// Space-warp data of the frame's projection layers is the guest's alone when
// the extension is emulated: the PC runtime would reject the frame. The host
// gets a copy of the layers without it (xr_frame.h); the guest's frame is
// never written, and after the first frames nothing is allocated.
uint64_t EndFrame(const uint64_t* a) {
    const auto session = reinterpret_cast<XrSession>(a[0]);
    if (freerun()) {  // not shown: nothing to submit
        if (g_steamvr.load()) g_reference_spaces.submitted(session, XR_HOST(xrDestroySpace));
        count_frame();
        return result(XR_SUCCESS);
    }
    auto fn = XR_HOST(xrEndFrame);
    if (!fn) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    auto* info = p<const XrFrameEndInfo>(a[1]);
    const XrFrameEndInfo* host_info = info;
    if (emulate_space_warp()) {
        thread_local xrframe::EndFrameRewrite rewrite;
        host_info = rewrite.prepare(info, XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB);
        if (rewrite.omitted()) {
            static std::atomic<bool> logged{false};
            if (!logged.exchange(true, std::memory_order_relaxed))
                LOGW("xr", "xrEndFrame: %zu structure(s) of unknown type in front of space-warp info are not passed to the PC runtime",
                     rewrite.omitted());
        }
    }
    bool backdrop = false;
    if (emulated<&xrframe::Emulation::passthrough>()) host_info = xrmixed::prepare(host_info, &backdrop);
    if (const auto gles = gles_session()) {
        gl_flush();
        host_info = gles->prepare(host_info);
    }
    const auto layers = session_layers();
    if (layers) host_info = layers->prepare(host_info);
    if (layers && backdrop) host_info = layers->put_behind(host_info, xrmixed::backdrop_color());
    const XrResult r = with_queue(fn, session, host_info);
    if (g_steamvr.load()) g_reference_spaces.submitted(session, XR_HOST(xrDestroySpace));
    count_frame();
    return result(r);
}

// Commands with float parameters (Windows passes them in xmm registers).
uint64_t RequestDisplayRefreshRateFB(const uint64_t* a) {
    auto fn = XR_HOST(xrRequestDisplayRefreshRateFB);
    float rate;
    const uint32_t bits = static_cast<uint32_t>(a[1]);
    std::memcpy(&rate, &bits, 4);
    if (emulated<&xrframe::Emulation::refresh_rate>()) return result(xrmeta::request_refresh_rate(rate, the_refresh_rate()));
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), rate) : XR_ERROR_FUNCTION_UNSUPPORTED);
}
uint64_t SetInputDeviceStateFloatEXT(const uint64_t* a) {
    auto fn = XR_HOST(xrSetInputDeviceStateFloatEXT);
    float value;
    const uint32_t bits = static_cast<uint32_t>(a[3]);
    std::memcpy(&value, &bits, 4);
    return result(fn ? fn(reinterpret_cast<XrSession>(a[0]), a[1], a[2], value) : XR_ERROR_FUNCTION_UNSUPPORTED);
}

uint64_t GetInstanceProcAddr(uint64_t instance, const char* name, uint64_t* out) {
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    *out = 0;
    if (!name) return result(XR_ERROR_VALIDATION_FAILURE);
    if (std::strcmp(name, "xrGetInstanceProcAddr") == 0) {
        *out = g_gipa_trampoline;
        return result(XR_SUCCESS);
    }
    const int id = command_id(name);
    if (id < 0) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    if (!instance) {
        static const char* const global[] = {"xrEnumerateInstanceExtensionProperties", "xrEnumerateApiLayerProperties",
                                             "xrCreateInstance", "xrInitializeLoaderKHR"};
        bool ok = false;
        for (const char* g : global) ok |= std::strcmp(name, g) == 0;
        if (!ok) return result(XR_ERROR_HANDLE_INVALID);
    } else {
        // A command of an extension that is emulated only when the PC's
        // runtime lacks it exists as that extension does for this instance:
        // here when emulated, otherwise if the host has it. Other overrides
        // are always there.
        const auto xr_instance = reinterpret_cast<XrInstance>(instance);
        const auto source = xrframe::emulated_command(name, emulation_of(xr_instance));
        const bool here = source == xrframe::CommandSource::Emulated ||
                          (source == xrframe::CommandSource::Other && g_overrides[static_cast<size_t>(id)]);
        if (!here && !host_fn(xr_instance, name)) return result(XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    *out = g_trampolines[static_cast<size_t>(id)];
    return result(XR_SUCCESS);
}

// The entry point of an OpenXR runtime (OpenXR loader specification, "Runtime
// Interface Negotiation"). An app whose loader is its own -- linked statically,
// or under another file name than the ones replaced here -- finds this library
// through the runtime broker (com.axrb.xr.OpenXrRuntimeBroker) and gets the
// same commands as through libopenxr_loader.so.
uint64_t NegotiateLoaderRuntimeInterface(const XrNegotiateLoaderInfo* loader, XrNegotiateRuntimeRequest* runtime) {
    if (!loader || !runtime || loader->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        loader->structVersion != XR_LOADER_INFO_STRUCT_VERSION || loader->structSize != sizeof(XrNegotiateLoaderInfo) ||
        runtime->structType != XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST || runtime->structVersion != XR_RUNTIME_INFO_STRUCT_VERSION ||
        runtime->structSize != sizeof(XrNegotiateRuntimeRequest) || loader->minInterfaceVersion > XR_CURRENT_LOADER_RUNTIME_VERSION ||
        loader->maxInterfaceVersion < XR_CURRENT_LOADER_RUNTIME_VERSION || loader->minApiVersion > XR_CURRENT_API_VERSION)
        return result(XR_ERROR_INITIALIZATION_FAILED);
    runtime->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    runtime->runtimeApiVersion = std::min<XrVersion>(XR_CURRENT_API_VERSION, loader->maxApiVersion);
    runtime->getInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(g_gipa_trampoline);  // guest code's to call
    LOGI("xr", "an OpenXR loader of the app's own uses this runtime");
    return result(XR_SUCCESS);
}

}  // namespace

uint64_t xr::run_command(uint32_t id, const uint64_t* slots) {
    const XrCommand& cmd = kXrCommands[id];
    TRACE("xr", "%s", cmd.name);
    uint64_t r;
    if (g_absent[id].bit & g_emulated.load(std::memory_order_relaxed)) {
        r = result(g_absent[id].result);
    } else if (g_mixed[id].bit & g_emulated.load(std::memory_order_relaxed)) {
        r = g_mixed[id].command(slots);
    } else if (g_overrides[id]) {
        r = g_overrides[id](slots);
    } else if (void* fn = resolve(id)) {
        r = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(call_host(fn, slots, cmd.arity))));
    } else {
        r = result(XR_ERROR_FUNCTION_UNSUPPORTED);
    }
    // Failures, except the expected ones of polling and of optional features.
    const auto code = static_cast<int32_t>(r);
    if (code < 0 && code != XR_ERROR_FUNCTION_UNSUPPORTED) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 200) LOGW("xr", "%s failed: %d", cmd.name, code);
    }
    return r;
}
uint32_t xr::find_command(const char* name) { return known_command(name); }

void xr::register_libopenxr() {
    HostLibrary& lib = host_library("libopenxr_loader.so");
    g_host_fns = std::make_unique<std::atomic<void*>[]>(kXrCount);
    g_trampolines.resize(kXrCount);
    g_overrides.resize(kXrCount);
    const std::pair<const char*, Override> overrides[] = {
        {"xrEnumerateInstanceExtensionProperties", EnumerateInstanceExtensionProperties},
        {"xrEnumerateApiLayerProperties", EnumerateApiLayerProperties},
        {"xrInitializeLoaderKHR", InitializeLoaderKHR},
        {"xrCreateInstance", CreateInstance},
        {"xrDestroyInstance", DestroyInstance},
        {"xrGetInstanceProperties", GetInstanceProperties},
        {"xrGetSystemProperties", GetSystemProperties},
        {"xrConvertTimespecTimeToTimeKHR", ConvertTimespecTimeToTimeKHR},
        {"xrConvertTimeToTimespecTimeKHR", ConvertTimeToTimespecTimeKHR},
        {"xrSetAndroidApplicationThreadKHR", Succeed},
        {"xrCreateDebugUtilsMessengerEXT", CreateDebugUtilsMessengerEXT},
        {"xrDestroyDebugUtilsMessengerEXT", Succeed},
        {"xrSubmitDebugUtilsMessageEXT", Succeed},
        {"xrSetDebugUtilsObjectNameEXT", Succeed},
        {"xrCreateVulkanInstanceKHR", CreateVulkanInstanceKHR},
        {"xrCreateVulkanDeviceKHR", CreateVulkanDeviceKHR},
        {"xrCreateReferenceSpace", CreateReferenceSpace},
        {"xrCreateSwapchain", CreateSwapchain},
        {"xrEndFrame", EndFrame},
        {"xrWaitFrame", WaitFrame},
        {"xrBeginFrame", BeginFrame},
        {"xrCreateFoveationProfileFB", CreateFoveationProfileFB},
        {"xrDestroyFoveationProfileFB", DestroyFoveationProfileFB},
        {"xrUpdateSwapchainFB", UpdateSwapchainFB},
        {"xrGetSwapchainStateFB", GetSwapchainStateFB},
        {"xrGetRecommendedLayerResolutionMETA", GetRecommendedLayerResolutionMETA},
        {"xrEnumerateDisplayRefreshRatesFB", EnumerateDisplayRefreshRatesFB},
        {"xrGetDisplayRefreshRateFB", GetDisplayRefreshRateFB},
        {"xrRequestDisplayRefreshRateFB", RequestDisplayRefreshRateFB},
        {"xrEnumerateColorSpacesFB", EnumerateColorSpacesFB},
        {"xrSetColorSpaceFB", SetColorSpaceFB},
        {"xrPerfSettingsSetPerformanceLevelEXT", PerfSettingsSetPerformanceLevelEXT},
        {"xrApplyHapticFeedback", ApplyHapticFeedback},
        {"xrStopHapticFeedback", StopHapticFeedback},
        {"xrGetDeviceSampleRateFB", GetDeviceSampleRateFB},
        {"xrLocateHandJointsEXT", LocateHandJointsEXT},
        {"xrCreateHandTrackerEXT", CreateHandTrackerEXT},
        {"xrGetHandMeshFB", GetHandMeshFB},
        {"xrGetOpenGLESGraphicsRequirementsKHR", GetOpenGLESGraphicsRequirementsKHR},
        {"xrCreateSession", CreateSession},
        {"xrEnumerateSwapchainFormats", EnumerateSwapchainFormats},
        {"xrEnumerateSwapchainImages", EnumerateSwapchainImages},
        {"xrDestroySession", DestroySession},
        {"xrCreateSwapchainAndroidSurfaceKHR", CreateSwapchainAndroidSurfaceKHR},
        {"xrDestroySwapchain", DestroySwapchain},
        {"xrAcquireSwapchainImage", AcquireSwapchainImage},
        {"xrReleaseSwapchainImage", ReleaseSwapchainImage},
        {"xrDestroyActionSet", DestroyActionSet},
        {"xrDestroyAction", DestroyAction},
        {"xrPollEvent", PollEvent},
        {"xrDestroySpace", DestroySpace},
        {"xrSetInputDeviceStateFloatEXT", SetInputDeviceStateFloatEXT},
    };
    for (const auto& [name, fn] : overrides) {
        const int id = command_id(name);
        if (id < 0) fatal("xr: override for unknown command %s", name);
        g_overrides[static_cast<size_t>(id)] = fn;
    }
    g_absent.resize(kXrCount);
    for (const auto& c : xrframe::kAbsentCommands) g_absent[known_command(c.name)] = {xrframe::emulation_bit(c.flag), c.result};
    g_mixed.resize(kXrCount);
    for (uint32_t id = 0; id < kXrCount; ++id)
        if (const auto flag = xrframe::mixed_flag(kXrCommands[id].name)) {
            g_mixed[id] = {xrframe::emulation_bit(flag), xrmixed::command(kXrCommands[id].name)};
            if (!g_mixed[id].command) fatal("xr: %s is not implemented", kXrCommands[id].name);
        }
    for (uint32_t id = 0; id < kXrCount; ++id) {
        const XrCommand& c = kXrCommands[id];
        if (std::strcmp(c.name, "xrGetInstanceProcAddr") == 0) continue;
        g_trampolines[id] = host_trampoline(std::string("xr:") + c.name, [id](HostCall& call) {
            const XrCommand& cmd = kXrCommands[id];
            Args args(call);
            uint64_t slots[16] = {};
            for (uint32_t i = 0; i < cmd.arity && i < 16; ++i) {
                if (cmd.floats & (1u << i)) {
                    const float f = args.next_float();
                    uint32_t bits;
                    std::memcpy(&bits, &f, 4);
                    slots[i] = bits;
                } else {
                    slots[i] = args.next_int();
                    if (cmd.narrow & (1u << i)) slots[i] &= 0xffffffffull;
                }
            }
            call.ret(run_command(id, slots));
        }, calls_guest(c.name) ? HostCallMode::RunLoop : HostCallMode::InJit);
        lib.alias(c.name, g_trampolines[id]);
    }
    lib.fn<&GetInstanceProcAddr>("xrGetInstanceProcAddr");
    g_gipa_trampoline = lib.lookup("xrGetInstanceProcAddr");
    // Meta's forward loader (libopenxr_forwardloader.so) has the same entry points.
    for (const char* alias : {"libopenxr_forwardloader.so"}) {
        HostLibrary& forward = host_library(alias);
        for (const auto& [name, at] : lib.symbols()) forward.alias(name, at);
    }
    host_library(kRuntimeLibrary).fn<&NegotiateLoaderRuntimeInterface>("xrNegotiateLoaderRuntimeInterface");
}

}  // namespace axrb::hle
