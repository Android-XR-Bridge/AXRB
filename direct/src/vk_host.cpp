// Host side of the guest's libvulkan.so (direct/guest/proxy/libvulkan.cpp): the
// guest's Vulkan commands run on the host GPU through the system Vulkan loader.
//
// Guest and host share memory and structure layouts, so a command is the host
// driver's function called with the guest's arguments. What differs is the
// platform, and that is translated here:
//   - Android surfaces (ANativeWindow) become surfaces on a desktop window (Win32,
//     or a CAMetalLayer on macOS), and VK_KHR_android_surface is offered in place
//     of the host's surface extension;
//   - extensions of the host's platform are hidden, guest layers are not loaded;
//   - macOS: Vulkan is MoltenVK, which only reports itself to instances and
//     devices that know of VK_KHR_portability_subset. That is asked for here;
//   - guest allocation callbacks and debug callbacks (guest code) are dropped.

#include "vk_host.h"

#include "cpu.h"
#include "log.h"
#include "ndk.h"
#include "platform/os.h"
#include "window.h"

#define VK_NO_PROTOTYPES 1
#define VK_ENABLE_BETA_EXTENSIONS 1  // VK_KHR_portability_subset
#if defined(_WIN32)
#define VK_USE_PLATFORM_WIN32_KHR 1
#elif defined(__APPLE__)
#define VK_USE_PLATFORM_METAL_EXT 1
#endif
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>

#include "spirv_init.h"
#include "vk_pipelines.h"
#include "vk_texture.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace axrb {
namespace {

enum Level : uint32_t { kGlobal, kInstance, kDevice };

using Invoke = uint64_t (*)(void* fn, const uint64_t* args);

struct VkCommand {
    const char* name;
    Level level;
    Invoke invoke;
    uint32_t arity;   // parameters
    uint32_t floats;  // bit i: parameter i is a float (an s register in AAPCS64)
    uint32_t narrow;  // bit i: parameter i is a 32-bit integer
};

template <typename T>
T arg(uint64_t v) {
    if constexpr (std::is_same_v<T, const VkAllocationCallbacks*>) {
        return nullptr;  // guest code: the host driver allocates for itself
    } else if constexpr (std::is_pointer_v<T>) {
        return reinterpret_cast<T>(static_cast<uintptr_t>(v));
    } else if constexpr (std::is_same_v<T, float>) {
        float f;
        const uint32_t bits = static_cast<uint32_t>(v);
        std::memcpy(&f, &bits, sizeof f);
        return f;
    } else if constexpr (std::is_enum_v<T>) {
        return static_cast<T>(static_cast<std::underlying_type_t<T>>(v));
    } else {
        return static_cast<T>(v);
    }
}

template <typename R>
uint64_t result(R r) {
    if constexpr (std::is_pointer_v<R>) {
        return reinterpret_cast<uintptr_t>(r);
    } else {
        return static_cast<uint64_t>(static_cast<int64_t>(r));
    }
}

template <typename F>
struct Invoker;

template <typename R, typename... A>
struct Invoker<R(VKAPI_PTR*)(A...)> {
    static uint64_t call(void* fn, const uint64_t* a) { return call(fn, a, std::index_sequence_for<A...>{}); }

    template <size_t... I>
    static uint64_t call(void* fn, [[maybe_unused]] const uint64_t* a, std::index_sequence<I...>) {
        auto f = reinterpret_cast<R(VKAPI_PTR*)(A...)>(fn);
        if constexpr (std::is_void_v<R>) {
            f(arg<A>(a[I])...);
            return 0;
        } else {
            return result(f(arg<A>(a[I])...));
        }
    }
};

#include "vk_entries.inc"

constexpr uint32_t kCount = sizeof kCommands / sizeof kCommands[0];

using Override = uint64_t (*)(const uint64_t* args);

std::once_flag g_load_once;
PFN_vkGetInstanceProcAddr g_gipa = nullptr;
std::atomic<void*> g_fns[kCount];
Override g_overrides[kCount];
// Overrides of commands the host may lack (vk_pipelines.h): the app is told
// that such a command exists only if the host has it.
bool g_host_has_to_know[kCount];
// Pipelines compiled in the background: -1 off, else how many threads (0: vk_pipelines.cpp decides).
int g_background_pipelines = -1;
Override g_destroy_device = nullptr;  // the override below ours, if there is one
// Live instances, oldest first. Commands are resolved through any of them: the
// loader's trampolines dispatch on the handle, whichever instance they came from.
std::mutex g_instances_lock;
std::vector<VkInstance> g_instances;
VkInstance g_other_instance = VK_NULL_HANDLE;  // vulkan_use_other_instance
std::atomic<bool> g_android_surface{false};
std::atomic<uint64_t> g_fake_handles{0x0a0b0000};
std::mutex g_devices_lock;
std::map<uint64_t, uint64_t> g_physical_devices;
std::map<uint64_t, std::vector<std::pair<uint32_t, uint32_t>>> g_queue_families;  // of each device: family, queues
std::vector<VkExtensionProperties> g_emulated;
bool (*g_window_lookup)(uint64_t, int32_t*, int32_t*) = nullptr;
void* (*g_window_host)(uint64_t, int32_t, int32_t) = nullptr;

// What the host's window surfaces are made with.
#if defined(_WIN32)
constexpr const char* kHostSurfaceExtension = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
#elif defined(__APPLE__)
constexpr const char* kHostSurfaceExtension = VK_EXT_METAL_SURFACE_EXTENSION_NAME;
#else
constexpr const char* kHostSurfaceExtension = VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME;
#endif
#if defined(__APPLE__)
constexpr bool kPortability = true;
#else
constexpr bool kPortability = false;
#endif

// Where the host's Vulkan may be, in the order it is looked for.
// AXRB_VULKAN_LIBRARY names another one.
std::vector<std::wstring> vulkan_libraries() {
    std::vector<std::wstring> out;
    if (const std::wstring own = os::environment(L"AXRB_VULKAN_LIBRARY"); !own.empty()) out.push_back(own);
#if defined(_WIN32)
    out.push_back(L"vulkan-1.dll");
#elif defined(__APPLE__)
    const std::wstring program = os::program_directory(), sdk = os::environment(L"VULKAN_SDK");
    std::vector<std::wstring> directories{program, program + L"../Frameworks/"};
    if (!sdk.empty()) directories.push_back(sdk + L"/lib/");
    directories.push_back(L"/opt/homebrew/lib/");
    directories.push_back(L"/usr/local/lib/");
    // The Android emulator's MoltenVK, for whoever has the SDK (with ANGLE, see hle/libgles.cpp).
    for (const wchar_t* variable : {L"ANDROID_SDK_ROOT", L"ANDROID_HOME"})
        if (const std::wstring android = os::environment(variable); !android.empty()) directories.push_back(android + L"/emulator/lib64/vulkan/");
    directories.push_back(os::environment(L"HOME") + L"/Library/Android/sdk/emulator/lib64/vulkan/");
    // MoltenVK itself needs no manifest of an installed driver, as the loader does.
    for (const wchar_t* name : {L"libMoltenVK.dylib", L"libvulkan.1.dylib"})
        for (const std::wstring& directory : directories) out.push_back(directory + name);
#else
    out.push_back(L"libvulkan.so.1");
#endif
    return out;
}

bool load_loader() {
    std::call_once(g_load_once, [] {
        std::string error;
        for (const std::wstring& path : vulkan_libraries()) {
            void* library = os::library_open(path, &error);
            if (!library) continue;
            g_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(os::library_symbol(library, "vkGetInstanceProcAddr"));
            if (!g_gipa) continue;
            LOGI("vulkan", "host Vulkan loader ready (%ls, %u guest commands)", path.c_str(), kCount);
            return;
        }
#if defined(__APPLE__)
        LOGE("vulkan", "no Vulkan: install MoltenVK (brew install molten-vk) or the Android emulator, which has one, or name it with AXRB_VULKAN_LIBRARY");
#else
        LOGE("vulkan", "no Vulkan is installed: the guest has no GPU (%s)", error.c_str());
#endif
    });
    return g_gipa != nullptr;
}

template <typename F>
F host_proc(VkInstance instance, const char* name) {
    return load_loader() ? reinterpret_cast<F>(g_gipa(instance, name)) : nullptr;
}

VkInstance any_instance() {
    std::lock_guard<std::mutex> lock(g_instances_lock);
    return g_instances.empty() ? g_other_instance : g_instances.front();
}

void* resolve(uint32_t id) {
    void* fn = g_fns[id].load(std::memory_order_acquire);
    if (fn) return fn;
    const VkInstance instance = kCommands[id].level == kGlobal ? VK_NULL_HANDLE : any_instance();
    if (kCommands[id].level != kGlobal && instance == VK_NULL_HANDLE) return nullptr;
    fn = host_proc<void*>(instance, kCommands[id].name);
    if (fn) g_fns[id].store(fn, std::memory_order_release);
    return fn;
}

// kCount if the guest's headers do not have the command.
uint32_t command_index(const char* name) {
    for (uint32_t i = 0; i < kCount; ++i) {
        if (std::strcmp(kCommands[i].name, name) == 0) return i;
    }
    return kCount;
}

// By name: a search of the whole table. Commands called while a game renders
// or loads keep their index instead (see CreateShaderModule).
template <typename F>
F command(const char* name) {
    const uint32_t id = command_index(name);
    if (id < kCount) return reinterpret_cast<F>(resolve(id));
    return host_proc<F>(any_instance(), name);
}

// Unlinks structures from a pNext chain for the duration of a call (the chain is
// guest memory, so it is relinked afterwards).
class ChainFilter {
public:
    ChainFilter(const void** head, std::initializer_list<VkStructureType> drop) {
        const void** link = head;
        while (*link) {
            auto* s = static_cast<const VkBaseInStructure*>(*link);
            if (std::find(drop.begin(), drop.end(), s->sType) != drop.end()) {
                saved_.emplace_back(link, *link);
                *link = s->pNext;
            } else {
                link = reinterpret_cast<const void**>(const_cast<const VkBaseInStructure**>(&s->pNext));
            }
        }
    }
    ~ChainFilter() {
        for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) *it->first = it->second;
    }

private:
    std::vector<std::pair<const void**, const void*>> saved_;
};

template <typename T>
VkResult fill(const std::vector<T>& items, uint32_t* count, T* out) {
    if (out == nullptr) {
        *count = static_cast<uint32_t>(items.size());
        return VK_SUCCESS;
    }
    const uint32_t n = std::min<uint32_t>(*count, static_cast<uint32_t>(items.size()));
    std::memcpy(out, items.data(), n * sizeof(T));
    *count = n;
    return n < items.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

// Extensions no Android app knows what to do with: the host platform's.
bool host_only(const char* name) {
    if (std::strcmp(name, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) return true;
#if defined(_WIN32)
    return std::strstr(name, "win32") != nullptr || std::strstr(name, "WIN32") != nullptr ||
           std::strcmp(name, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME) == 0 ||
           std::strcmp(name, "VK_NV_acquire_winrt_display") == 0;
#else
    for (const char* part : {"metal", "MVK", "portability", "xcb", "xlib", "wayland", "headless", "VK_KHR_display", "direct_mode_display", "acquire_"})
        if (std::strstr(name, part)) return true;
    return false;
#endif
}

std::vector<VkExtensionProperties> host_instance_extensions() {
    std::vector<VkExtensionProperties> out;
    auto enumerate = host_proc<PFN_vkEnumerateInstanceExtensionProperties>(VK_NULL_HANDLE,
                                                                           "vkEnumerateInstanceExtensionProperties");
    uint32_t n = 0;
    if (!enumerate || enumerate(nullptr, &n, nullptr) != VK_SUCCESS) return out;
    out.resize(n);
    enumerate(nullptr, &n, out.data());
    out.resize(n);
    return out;
}

std::vector<VkExtensionProperties> host_device_extensions(VkPhysicalDevice pd) {
    std::vector<VkExtensionProperties> out;
    auto enumerate = command<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    if (!enumerate || enumerate(pd, nullptr, &n, nullptr) != VK_SUCCESS) return out;
    out.resize(n);
    enumerate(pd, nullptr, &n, out.data());
    out.resize(n);
    return out;
}

bool has_extension(const std::vector<VkExtensionProperties>& list, const char* name) {
    for (const auto& e : list) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

// An XR runtime that creates through libvulkan.so has added some already.
void add_once(std::vector<const char*>& names, const char* name) {
    if (std::none_of(names.begin(), names.end(), [&](const char* n) { return std::strcmp(n, name) == 0; })) names.push_back(name);
}

// --- overrides ------------------------------------------------------------------------

uint64_t EnumerateInstanceExtensionProperties(const uint64_t* a) {
    auto* layer = arg<const char*>(a[0]);
    auto* count = arg<uint32_t*>(a[1]);
    auto* props = arg<VkExtensionProperties*>(a[2]);
    if (layer != nullptr) return result(VK_ERROR_LAYER_NOT_PRESENT);
    std::vector<VkExtensionProperties> visible;
    for (const auto& e : host_instance_extensions()) {
        if (std::strcmp(e.extensionName, kHostSurfaceExtension) == 0) {
            VkExtensionProperties android{};
            std::strcpy(android.extensionName, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
            android.specVersion = VK_KHR_ANDROID_SURFACE_SPEC_VERSION;
            visible.push_back(android);
        } else if (!host_only(e.extensionName)) {
            visible.push_back(e);
        }
    }
    return result(fill(visible, count, props));
}

uint64_t EnumerateLayerProperties(const uint64_t* a, int count_index) {
    *arg<uint32_t*>(a[count_index]) = 0;
    return result(VK_SUCCESS);
}

uint64_t EnumerateInstanceLayerProperties(const uint64_t* a) { return EnumerateLayerProperties(a, 0); }
uint64_t EnumerateDeviceLayerProperties(const uint64_t* a) { return EnumerateLayerProperties(a, 1); }

// The guest's instance create info for the host (Android surface -> the host's,
// extensions the host lacks dropped, no layers or debug callbacks), created
// through `create`: the host vkCreateInstance, or an XR runtime's.
VkResult create_instance_with(const VkInstanceCreateInfo* info, const std::function<VkResult(const VkInstanceCreateInfo*)>& create,
                              VkInstance* out) {
    const auto available = host_instance_extensions();
    VkInstanceCreateInfo ci = *info;
    std::vector<const char*> extensions;
    bool android_surface = false;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const char* name = info->ppEnabledExtensionNames[i];
        if (std::strcmp(name, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME) == 0) {
            android_surface = true;
            name = kHostSurfaceExtension;
        }
        if (!has_extension(available, name)) {
            LOGW("vulkan", "instance extension %s is not available on the host GPU: not enabled", name);
            continue;
        }
        if (std::find_if(extensions.begin(), extensions.end(), [&](const char* e) { return std::strcmp(e, name) == 0; }) == extensions.end())
            extensions.push_back(name);
    }
    for (uint32_t i = 0; i < info->enabledLayerCount; ++i) {
        LOGI("vulkan", "guest layer %s is not loaded", info->ppEnabledLayerNames[i]);
    }
    // Without it a loader keeps MoltenVK's devices to itself.
    if (has_extension(available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) && kPortability) {
        add_once(extensions, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        ci.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
    ci.enabledLayerCount = 0;
    ci.ppEnabledLayerNames = nullptr;
    ChainFilter filter(&ci.pNext, {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                                   VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT});
    const VkApplicationInfo* app = info->pApplicationInfo;
    const VkResult r = create(&ci);
    LOGI("vulkan", "vkCreateInstance(%s, api %u.%u, %u extensions) = %d", app && app->pApplicationName ? app->pApplicationName : "?",
         app ? VK_API_VERSION_MAJOR(app->apiVersion) : 1, app ? VK_API_VERSION_MINOR(app->apiVersion) : 0,
         ci.enabledExtensionCount, r);
    if (r == VK_SUCCESS) {
        {
            std::lock_guard<std::mutex> lock(g_instances_lock);
            g_instances.push_back(*out);
        }
        if (android_surface) g_android_surface.store(true);
    }
    return r;
}

uint64_t CreateInstance(const uint64_t* a) {
    auto* info = arg<const VkInstanceCreateInfo*>(a[0]);
    auto* out = arg<VkInstance*>(a[2]);
    auto create = host_proc<PFN_vkCreateInstance>(VK_NULL_HANDLE, "vkCreateInstance");
    if (!create) return result(VK_ERROR_INITIALIZATION_FAILED);
    return result(create_instance_with(info, [&](const VkInstanceCreateInfo* ci) { return create(ci, nullptr, out); }, out));
}

uint64_t DestroyInstance(const uint64_t* a) {
    auto instance = arg<VkInstance>(a[0]);
    if (instance == VK_NULL_HANDLE) return 0;
    auto destroy = command<PFN_vkDestroyInstance>("vkDestroyInstance");
    if (destroy) destroy(instance, nullptr);
    std::lock_guard<std::mutex> lock(g_instances_lock);
    g_instances.erase(std::remove(g_instances.begin(), g_instances.end(), instance), g_instances.end());
    return 0;
}

uint64_t EnumerateDeviceExtensionProperties(const uint64_t* a) {
    auto pd = arg<VkPhysicalDevice>(a[0]);
    auto* layer = arg<const char*>(a[1]);
    auto* count = arg<uint32_t*>(a[2]);
    auto* props = arg<VkExtensionProperties*>(a[3]);
    if (layer != nullptr) return result(VK_ERROR_LAYER_NOT_PRESENT);
    std::vector<VkExtensionProperties> visible;
    for (const auto& e : host_device_extensions(pd)) {
        if (!host_only(e.extensionName)) visible.push_back(e);
    }
    for (const auto& e : g_emulated)
        if (!has_extension(visible, e.extensionName)) visible.push_back(e);
    return result(fill(visible, count, props));
}

VkResult create_device_with(VkPhysicalDevice pd, const VkDeviceCreateInfo* info,
                            const std::function<VkResult(const VkDeviceCreateInfo*)>& create, VkDevice* out) {
    const auto available = host_device_extensions(pd);
    VkDeviceCreateInfo ci = *info;
    std::vector<const char*> extensions;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const char* name = info->ppEnabledExtensionNames[i];
        if (!has_extension(available, name) && has_extension(g_emulated, name)) continue;
        if (!has_extension(available, name)) {
            LOGW("vulkan", "device extension %s is not available on the host GPU: not enabled", name);
            continue;
        }
        extensions.push_back(name);
        TRACE("vulkan", "device extension %s", name);
    }
    ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
    ci.enabledLayerCount = 0;
    ci.ppEnabledLayerNames = nullptr;
    const VkInstance instance = any_instance();
    // Required of whoever uses a device that lists it. What the device lacks
    // of Vulkan the guest is not told; what it can do of the rest is enabled.
    VkPhysicalDevicePortabilitySubsetFeaturesKHR portability{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR};
    if (kPortability && has_extension(available, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME)) {
        add_once(extensions, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME);
        ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        ci.ppEnabledExtensionNames = extensions.data();
        if (auto query = command<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2")) {
            VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &portability};
            query(pd, &all);
            portability.pNext = const_cast<void*>(ci.pNext);
            ci.pNext = &portability;
        }
    }
    vktex::DeviceFeatures features;
    vktex::prepare_device(instance, pd, ci, features);
    vkpipe::DeviceFeatures background;
    if (g_background_pipelines >= 0) vkpipe::prepare_device(instance, pd, ci, extensions, background);
    VkResult r = create(&ci);
    if (r != VK_SUCCESS && vkpipe::withdraw(ci, extensions, background)) r = create(&ci);
    vkpipe::finish_device(background, r, r == VK_SUCCESS ? *out : VK_NULL_HANDLE);
    vktex::finish_device(instance, pd, ci, features, r, r == VK_SUCCESS ? *out : VK_NULL_HANDLE);
    if (r == VK_SUCCESS) {
        std::lock_guard<std::mutex> lock(g_devices_lock);
        g_physical_devices[reinterpret_cast<uint64_t>(*out)] = reinterpret_cast<uint64_t>(pd);
        auto& families = g_queue_families[reinterpret_cast<uint64_t>(*out)];
        families.clear();
        for (uint32_t i = 0; i < info->queueCreateInfoCount; ++i)
            if (!info->pQueueCreateInfos[i].flags) families.emplace_back(info->pQueueCreateInfos[i].queueFamilyIndex, info->pQueueCreateInfos[i].queueCount);
    }
    LOGI("vulkan", "vkCreateDevice(%u queue families, %u extensions) = %d", ci.queueCreateInfoCount,
         ci.enabledExtensionCount, r);
    return r;
}

uint64_t CreateDevice(const uint64_t* a) {
    auto pd = arg<VkPhysicalDevice>(a[0]);
    auto* info = arg<const VkDeviceCreateInfo*>(a[1]);
    auto* out = arg<VkDevice*>(a[3]);
    auto create = command<PFN_vkCreateDevice>("vkCreateDevice");
    if (!create) return result(VK_ERROR_INITIALIZATION_FAILED);
    return result(create_device_with(pd, info, [&](const VkDeviceCreateInfo* ci) { return create(pd, ci, nullptr, out); }, out));
}

uint64_t CreateAndroidSurfaceKHR(const uint64_t* a) {
    auto instance = arg<VkInstance>(a[0]);
    auto* info = arg<const VkAndroidSurfaceCreateInfoKHR*>(a[1]);
    auto* out = arg<VkSurfaceKHR*>(a[3]);
    const uint64_t address = reinterpret_cast<uintptr_t>(info->window);
    int32_t width = 0, height = 0;
    if (g_window_lookup) {
        if (!g_window_lookup(address, &width, &height)) {
            LOGE("vulkan", "vkCreateAndroidSurfaceKHR: %llx is not an ANativeWindow", static_cast<unsigned long long>(address));
            return result(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
        }
    } else {
#ifdef _WIN32  // the ART mode's windows
        NativeWindow* window = native_window(address);
        if (window == nullptr) {
            LOGE("vulkan", "vkCreateAndroidSurfaceKHR: %llx is not an ANativeWindow", static_cast<unsigned long long>(address));
            return result(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
        }
        native_window_size(window, &width, &height);
#endif
    }
    void* const window = g_window_host ? g_window_host(address, width, height) : host_window_for(address, width, height);
#if defined(_WIN32)
    auto create = host_proc<PFN_vkCreateWin32SurfaceKHR>(instance, "vkCreateWin32SurfaceKHR");
    if (!window || !create) return result(VK_ERROR_INITIALIZATION_FAILED);
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance = GetModuleHandleW(nullptr);
    ci.hwnd = static_cast<HWND>(window);
#elif defined(__APPLE__)
    auto create = host_proc<PFN_vkCreateMetalSurfaceEXT>(instance, "vkCreateMetalSurfaceEXT");
    if (!window || !create) return result(VK_ERROR_INITIALIZATION_FAILED);
    VkMetalSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    ci.pLayer = static_cast<const CAMetalLayer*>(window);
#else  // no desktop
    (void)window;
    auto create = host_proc<PFN_vkCreateHeadlessSurfaceEXT>(instance, "vkCreateHeadlessSurfaceEXT");
    if (!create) return result(VK_ERROR_INITIALIZATION_FAILED);
    VkHeadlessSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
#endif
    const VkResult r = create(instance, &ci, nullptr, out);
    LOGI("vulkan", "android surface %dx%d -> host surface: %d", width, height, r);
    return result(r);
}

uint64_t CreateFakeHandle(const uint64_t* a, int out_index) {
    *arg<uint64_t*>(a[out_index]) = g_fake_handles.fetch_add(1);
    return result(VK_SUCCESS);
}

uint64_t CreateDebugUtilsMessengerEXT(const uint64_t* a) { return CreateFakeHandle(a, 3); }
uint64_t CreateDebugReportCallbackEXT(const uint64_t* a) { return CreateFakeHandle(a, 3); }

// Gives the shader's uninitialized variables a zero initializer (spirv_init.h).
uint64_t CreateShaderModule(const uint64_t* a) {
    auto device = arg<VkDevice>(a[0]);
    auto* info = arg<const VkShaderModuleCreateInfo*>(a[1]);
    auto* out = arg<VkShaderModule*>(a[3]);
    // Thousands of modules while a game loads: the command's index is found once.
    static const uint32_t id = command_index("vkCreateShaderModule");
    auto create = reinterpret_cast<PFN_vkCreateShaderModule>(id < kCount ? resolve(id) : nullptr);
    if (!create) return result(VK_ERROR_INITIALIZATION_FAILED);
    const std::vector<uint32_t> code = spirv::zero_initialize(info->pCode, info->codeSize / 4);
    if (code.empty()) return result(create(device, info, nullptr, out));
    VkShaderModuleCreateInfo ci = *info;
    ci.codeSize = code.size() * 4;
    ci.pCode = code.data();
    static std::atomic<uint32_t> patched{0};
    if (patched.fetch_add(1) < 8) LOGI("vulkan", "shader module: zero-initialized its undefined values");
    return result(create(device, &ci, nullptr, out));
}

// With background pipelines: their threads must be done with the device.
uint64_t DestroyDevice(const uint64_t* a) {
    vkpipe::remove_device(arg<VkDevice>(a[0]));
    if (g_destroy_device) return g_destroy_device(a);
    if (auto destroy = command<PFN_vkDestroyDevice>("vkDestroyDevice")) destroy(arg<VkDevice>(a[0]), nullptr);
    return 0;
}

uint64_t Nothing(const uint64_t*) { return 0; }
uint64_t ExtensionNotPresent(const uint64_t*) { return result(VK_ERROR_EXTENSION_NOT_PRESENT); }

void install_overrides() {
    const std::pair<const char*, Override> table[] = {
        {"vkEnumerateInstanceExtensionProperties", EnumerateInstanceExtensionProperties},
        {"vkEnumerateInstanceLayerProperties", EnumerateInstanceLayerProperties},
        {"vkEnumerateDeviceLayerProperties", EnumerateDeviceLayerProperties},
        {"vkCreateInstance", CreateInstance},
        {"vkDestroyInstance", DestroyInstance},
        {"vkEnumerateDeviceExtensionProperties", EnumerateDeviceExtensionProperties},
        {"vkCreateDevice", CreateDevice},
        {"vkCreateAndroidSurfaceKHR", CreateAndroidSurfaceKHR},
        {"vkCreateShaderModule", CreateShaderModule},
        {"vkCreateDebugUtilsMessengerEXT", CreateDebugUtilsMessengerEXT},
        {"vkDestroyDebugUtilsMessengerEXT", Nothing},
        {"vkSubmitDebugUtilsMessageEXT", Nothing},
        {"vkCreateDebugReportCallbackEXT", CreateDebugReportCallbackEXT},
        {"vkDestroyDebugReportCallbackEXT", Nothing},
        {"vkDebugReportMessageEXT", Nothing},
        {"vkGetAndroidHardwareBufferPropertiesANDROID", ExtensionNotPresent},
        {"vkGetMemoryAndroidHardwareBufferANDROID", ExtensionNotPresent},
    };
    auto install = [](const char* name, Override fn) {
        for (uint32_t i = 0; i < kCount; ++i) {
            if (std::strcmp(kCommands[i].name, name) == 0) {
                g_overrides[i] = fn;
                return true;
            }
        }
        return false;
    };
    for (const auto& [name, fn] : table) {
        if (!install(name, fn)) fatal("vulkan: override for unknown command %s", name);
    }
    // Texture substitution (vk_texture.h); commands newer than the guest
    // headers are simply never called.
    for (const auto& [name, fn] : vktex::overrides()) install(name, fn);
    if (g_background_pipelines < 0) return;
    for (const auto& [name, fn] : vkpipe::overrides())
        if (install(name, fn)) g_host_has_to_know[command_index(name)] = true;
    g_destroy_device = g_overrides[command_index("vkDestroyDevice")];
    install("vkDestroyDevice", DestroyDevice);
}

PFN_vkVoidFunction texture_lookup(VkInstance instance, const char* name) {
    if (instance) return host_proc<PFN_vkVoidFunction>(instance, name);
    return command<PFN_vkVoidFunction>(name);
}

bool supported(uint32_t id, uint64_t handle, uint32_t level) {
    const char* name = kCommands[id].name;
    if (std::strcmp(name, "vkCreateAndroidSurfaceKHR") == 0) return g_android_surface.load();
    if (std::strstr(name, "AndroidHardwareBuffer") != nullptr) return has_extension(g_emulated, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
    if (g_overrides[id] && level == kInstance && !g_host_has_to_know[id]) return true;
    if (level == kInstance) {
        return host_proc<void*>(reinterpret_cast<VkInstance>(handle), name) != nullptr;
    }
    auto gdpa = host_proc<PFN_vkGetDeviceProcAddr>(any_instance(), "vkGetDeviceProcAddr");
    return gdpa && gdpa(reinterpret_cast<VkDevice>(handle), name) != nullptr;
}

}  // namespace

#if !defined(_WIN32)
bool vulkan_prepare_gpu_share() { return false; }  // eye images are IOSurfaces
#else
bool vulkan_prepare_gpu_share() {
    wchar_t value[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"AXRB_GPU_SHARE", value, MAX_PATH) && std::wcscmp(value, L"0") == 0) return false;
    std::wstring dir;
    if (GetEnvironmentVariableW(L"AXRB_GPU_LAYER_DIR", value, MAX_PATH)) {
        dir = value;
    } else {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        dir = exe;
        dir = dir.substr(0, dir.find_last_of(L'\\')) + L"\\gpu";
    }
    if (GetFileAttributesW((dir + L"\\axrb_gpu_layer.json").c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOGI("vulkan", "GPU-share layer not found in %ls: eye images use pixel transfer", dir.c_str());
        return false;
    }
    auto prepend = [](const wchar_t* name, const std::wstring& item, wchar_t separator) {
        wchar_t old[4096]{};
        std::wstring v = item;
        if (GetEnvironmentVariableW(name, old, 4096) && old[0]) v += separator + std::wstring(old);
        SetEnvironmentVariableW(name, v.c_str());
    };
    prepend(L"VK_LAYER_PATH", dir, L';');
    prepend(L"VK_INSTANCE_LAYERS", L"VK_LAYER_AXRB_gpu_share", L';');
    LOGI("vulkan", "GPU-share layer from %ls", dir.c_str());
    return true;
}
#endif

uint32_t vulkan_command_count() { return kCount; }
const char* vulkan_command_name(uint32_t id) { return id < kCount ? kCommands[id].name : nullptr; }
uint32_t vulkan_command_arity(uint32_t id) { return id < kCount ? kCommands[id].arity : 0; }
uint32_t vulkan_command_floats(uint32_t id) { return id < kCount ? kCommands[id].floats : 0; }
uint32_t vulkan_command_narrow(uint32_t id) { return id < kCount ? kCommands[id].narrow : 0; }
int vulkan_command_id(const char* name) {
    const uint32_t id = command_index(name);
    return id < kCount ? static_cast<int>(id) : -1;
}
uint64_t vulkan_call(uint32_t id, const uint64_t* args) {
    if (id >= kCount) return result(VK_ERROR_INITIALIZATION_FAILED);
    TRACE("vulkan", "%s", kCommands[id].name);
    if (g_overrides[id]) return g_overrides[id](args);
    void* fn = resolve(id);
    if (!fn) {
        LOGE("vulkan", "%s is not available on the host", kCommands[id].name);
        return result(VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    return kCommands[id].invoke(fn, args);
}
bool vulkan_supported(uint32_t id, uint64_t handle, uint32_t level) { return id < kCount && supported(id, handle, level); }
void set_android_window_lookup(bool (*lookup)(uint64_t, int32_t*, int32_t*)) { g_window_lookup = lookup; }
void set_android_window_host(void* (*host)(uint64_t, int32_t, int32_t)) { g_window_host = host; }

int32_t vulkan_create_instance_with(const void* guest_info, const std::function<int32_t(const void*)>& create, uint64_t* out) {
    return create_instance_with(static_cast<const VkInstanceCreateInfo*>(guest_info),
                                [&](const VkInstanceCreateInfo* ci) { return static_cast<VkResult>(create(ci)); },
                                reinterpret_cast<VkInstance*>(out));
}
int32_t vulkan_create_device_with(uint64_t physical_device, const void* guest_info, const std::function<int32_t(const void*)>& create,
                                  uint64_t* out) {
    return create_device_with(reinterpret_cast<VkPhysicalDevice>(physical_device), static_cast<const VkDeviceCreateInfo*>(guest_info),
                              [&](const VkDeviceCreateInfo* ci) { return static_cast<VkResult>(create(ci)); },
                              reinterpret_cast<VkDevice*>(out));
}
uint64_t vulkan_physical_device(uint64_t device) {
    std::lock_guard<std::mutex> lock(g_devices_lock);
    const auto it = g_physical_devices.find(device);
    return it == g_physical_devices.end() ? 0 : it->second;
}
void use_background_astc_shader() {
#ifndef __APPLE__  // a std::thread has a stack of 512 KB there: not tried with MoltenVK
    if (os::environment(L"AXRB_DIRECT_BACKGROUND_ASTC_SHADER") != L"0") vktex::compile_astc_shader_on_a_thread();
#endif
}
bool vulkan_find_queue(uint64_t device, uint64_t queue, uint32_t* family, uint32_t* index) {
    const auto get = command<PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
    std::lock_guard<std::mutex> lock(g_devices_lock);
    const auto it = g_queue_families.find(device);
    if (!get || it == g_queue_families.end()) return false;
    for (const auto& [f, count] : it->second)
        for (uint32_t i = 0; i < count; ++i) {
            VkQueue found = VK_NULL_HANDLE;
            get(reinterpret_cast<VkDevice>(device), f, i, &found);
            if (queue && reinterpret_cast<uint64_t>(found) != queue) continue;
            *family = f, *index = i;
            return true;
        }
    return false;
}
void emulate_vulkan_device_extension(const char* name, uint32_t version) {
    VkExtensionProperties e{};
    std::strncpy(e.extensionName, name, sizeof e.extensionName - 1);
    e.specVersion = version;
    if (!has_extension(g_emulated, name)) g_emulated.push_back(e);
}
void use_background_pipelines() {
    const std::wstring value = os::environment(L"AXRB_DIRECT_BACKGROUND_PIPELINES");
    if (value == L"0") return;
    g_background_pipelines = std::clamp(static_cast<int>(std::wcstol(value.c_str(), nullptr, 10)), 0, 64);
}
void* vulkan_host_get_instance_proc_addr() { return load_loader() ? reinterpret_cast<void*>(g_gipa) : nullptr; }
void vulkan_use_other_instance(uint64_t instance) {
    std::lock_guard<std::mutex> lock(g_instances_lock);
    g_other_instance = reinterpret_cast<VkInstance>(instance);
}

void vulkan_init() {
    vktex::init(texture_lookup);
    if (g_background_pipelines >= 0) vkpipe::init(texture_lookup, g_background_pipelines);
    install_overrides();
    register_named_function("vk.call", [](HostCall& c) {
        const uint32_t id = static_cast<uint32_t>(c.x(0));
        if (id >= kCount) return c.ret(result(VK_ERROR_INITIALIZATION_FAILED));
        const auto* args = reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(c.x(1)));
        TRACE("vulkan", "%s", kCommands[id].name);
        if (g_overrides[id]) return c.ret(g_overrides[id](args));
        void* fn = resolve(id);
        if (!fn) {
            LOGE("vulkan", "%s is not available on the host", kCommands[id].name);
            return c.ret(result(VK_ERROR_EXTENSION_NOT_PRESENT));
        }
        c.ret(kCommands[id].invoke(fn, args));
    });
    register_named_function("vk.query", [](HostCall& c) {
        const uint32_t id = static_cast<uint32_t>(c.x(0));
        c.ret(id < kCount && supported(id, c.x(1), static_cast<uint32_t>(c.x(2))) ? 1 : 0);
    });
}

}  // namespace axrb
