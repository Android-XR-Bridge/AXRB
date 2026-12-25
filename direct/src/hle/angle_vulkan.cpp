// ANGLE's Vulkan device, shared with the OpenXR runtime (libgles.h).
//
// ANGLE loads vulkan-1.dll and asks it for vkGetInstanceProcAddr. It gets the
// one below: that of the loader the rest of this process uses (a handle must
// not wander between two copies of the loader), which adds the extensions PC
// OpenXR runtimes share images with, remembers the device, and holds a lock
// while the queue is used -- Vulkan leaves that to its callers, and the OpenXR
// runtime submits work to the same queue.

#include "libgles.h"

#include "../log.h"
#include "../vk_host.h"

#include <windows.h>
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>

#include "pipeline_data.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace axrb::hle {

namespace {

std::mutex g_lock;
AngleVulkan g_vulkan;
VkPhysicalDevice g_physical = VK_NULL_HANDLE;

PFN_vkGetInstanceProcAddr gipa() { return reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr()); }

// The enabled extensions and those of `wanted` that are offered.
std::vector<const char*> with_extensions(const char* const* enabled, uint32_t count, const std::vector<VkExtensionProperties>& offered,
                                         std::initializer_list<const char*> wanted) {
    std::vector<const char*> out(enabled, enabled + count);
    for (const char* name : wanted) {
        const auto same = [&](const char* other) { return std::strcmp(name, other) == 0; };
        if (std::any_of(out.begin(), out.end(), same)) continue;
        if (std::any_of(offered.begin(), offered.end(), [&](const VkExtensionProperties& e) { return same(e.extensionName); })) out.push_back(name);
    }
    return out;
}

VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator, VkInstance* out) {
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa()(nullptr, "vkCreateInstance"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(gipa()(nullptr, "vkEnumerateInstanceExtensionProperties"));
    std::vector<VkExtensionProperties> offered;
    uint32_t n = 0;
    if (enumerate && enumerate(nullptr, &n, nullptr) == VK_SUCCESS) {
        offered.resize(n);
        enumerate(nullptr, &n, offered.data());
    }
    const auto extensions = with_extensions(info->ppEnabledExtensionNames, info->enabledExtensionCount, offered,
                                            {"VK_KHR_get_physical_device_properties2", "VK_KHR_external_memory_capabilities",
                                             "VK_KHR_external_semaphore_capabilities", "VK_KHR_external_fence_capabilities"});
    VkInstanceCreateInfo copy = *info;
    copy.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    copy.ppEnabledExtensionNames = extensions.data();
    const VkResult r = create(&copy, allocator, out);
    if (r == VK_SUCCESS) {
        std::lock_guard<std::mutex> held(g_lock);
        g_vulkan = {};
        g_vulkan.instance = reinterpret_cast<uint64_t>(*out);
    }
    return r;
}

VkInstance the_instance() {
    std::lock_guard<std::mutex> held(g_lock);
    return reinterpret_cast<VkInstance>(g_vulkan.instance);
}

VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info, const VkAllocationCallbacks* allocator, VkDevice* out) {
    const VkInstance instance = the_instance();
    const auto create = reinterpret_cast<PFN_vkCreateDevice>(gipa()(instance, "vkCreateDevice"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gipa()(instance, "vkEnumerateDeviceExtensionProperties"));
    std::vector<VkExtensionProperties> offered;
    uint32_t n = 0;
    if (enumerate(physical, nullptr, &n, nullptr) == VK_SUCCESS) {
        offered.resize(n);
        enumerate(physical, nullptr, &n, offered.data());
    }
    const auto extensions = with_extensions(info->ppEnabledExtensionNames, info->enabledExtensionCount, offered,
                                            {"VK_KHR_external_memory", "VK_KHR_external_memory_win32", "VK_KHR_external_semaphore",
                                             "VK_KHR_external_semaphore_win32", "VK_KHR_external_fence", "VK_KHR_external_fence_win32",
                                             "VK_KHR_win32_keyed_mutex", "VK_KHR_dedicated_allocation", "VK_KHR_get_memory_requirements2",
                                             "VK_KHR_bind_memory2", "VK_KHR_timeline_semaphore"});
    VkDeviceCreateInfo copy = *info;
    copy.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    copy.ppEnabledExtensionNames = extensions.data();
    VkResult r = create(physical, &copy, allocator, out);
    if (r != VK_SUCCESS) r = create(physical, info, allocator, out);
    if (r == VK_SUCCESS) {
        std::lock_guard<std::mutex> held(g_lock);
        g_vulkan.physical = reinterpret_cast<uint64_t>(physical);
        g_vulkan.device = reinterpret_cast<uint64_t>(*out);
        g_vulkan.queue = 0;
    }
    return r;
}

// The device's functions behind the wrappers, for the one device there is.
struct Next {
    PFN_vkGetDeviceQueue get_queue;
    PFN_vkGetDeviceQueue2 get_queue2;
    PFN_vkQueueSubmit submit;
    PFN_vkQueueSubmit2 submit2;
    PFN_vkQueuePresentKHR present;
    PFN_vkQueueWaitIdle queue_idle;
    PFN_vkQueueBindSparse bind_sparse;
    PFN_vkDeviceWaitIdle device_idle;
    PFN_vkDestroyDevice destroy_device;
    PFN_vkGetPipelineCacheData cache_data;
} g_next;

void found_queue(uint32_t family, VkQueue queue) {
    std::lock_guard<std::mutex> held(g_lock);
    if (g_vulkan.queue || !queue) return;
    g_vulkan.queue = reinterpret_cast<uint64_t>(queue);
    g_vulkan.family = family;
}
void VKAPI_CALL get_queue(VkDevice device, uint32_t family, uint32_t index, VkQueue* out) {
    g_next.get_queue(device, family, index, out);
    if (index == 0) found_queue(family, *out);
}
void VKAPI_CALL get_queue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* out) {
    g_next.get_queue2(device, info, out);
    if (info->queueIndex == 0 && !info->flags) found_queue(info->queueFamilyIndex, *out);
}
template <auto Member, class... A>
VkResult VKAPI_CALL locked(A... a) {
    std::lock_guard<std::recursive_mutex> held(angle_queue_lock());
    return (g_next.*Member)(a...);
}
void VKAPI_CALL destroy_device(VkDevice device, const VkAllocationCallbacks* allocator) {
    {
        std::lock_guard<std::mutex> held(g_lock);
        if (g_vulkan.device == reinterpret_cast<uint64_t>(device)) g_vulkan.device = g_vulkan.queue = 0;
    }
    g_next.destroy_device(device, allocator);
}

// Without the 2 MB of its own a driver may add for every program: pipeline_data.h.
VkResult VKAPI_CALL cache_data(VkDevice device, VkPipelineCache cache, size_t* size, void* data) {
    static const size_t most = kept_pipeline_data(std::getenv("AXRB_DIRECT_GLES_TRIM_BINARIES"));
    size_t left_out = 0;
    const VkResult r = pipeline_data(g_next.cache_data, most, device, cache, size, data, &left_out);
    static std::atomic<bool> told{false};
    if (left_out && !told.exchange(true)) LOGI("gles", "program binaries without the driver's %zu KB per pipeline cache", left_out >> 10);
    return r;
}

PFN_vkVoidFunction wrap(const char* name, PFN_vkVoidFunction found) {
    if (!found) return found;
    const auto with = [&](auto& next, auto* wrapper) {
        next = reinterpret_cast<std::remove_reference_t<decltype(next)>>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(wrapper);
    };
    const std::string n = name;
    if (n == "vkGetDeviceQueue") return with(g_next.get_queue, &get_queue);
    if (n == "vkGetDeviceQueue2") return with(g_next.get_queue2, &get_queue2);
    if (n == "vkQueueSubmit") return with(g_next.submit, &locked<&Next::submit, VkQueue, uint32_t, const VkSubmitInfo*, VkFence>);
    if (n == "vkQueueSubmit2" || n == "vkQueueSubmit2KHR") return with(g_next.submit2, &locked<&Next::submit2, VkQueue, uint32_t, const VkSubmitInfo2*, VkFence>);
    if (n == "vkQueuePresentKHR") return with(g_next.present, &locked<&Next::present, VkQueue, const VkPresentInfoKHR*>);
    if (n == "vkQueueWaitIdle") return with(g_next.queue_idle, &locked<&Next::queue_idle, VkQueue>);
    if (n == "vkQueueBindSparse") return with(g_next.bind_sparse, &locked<&Next::bind_sparse, VkQueue, uint32_t, const VkBindSparseInfo*, VkFence>);
    if (n == "vkDeviceWaitIdle") return with(g_next.device_idle, &locked<&Next::device_idle, VkDevice>);
    if (n == "vkDestroyDevice") return with(g_next.destroy_device, &destroy_device);
    if (n == "vkGetPipelineCacheData") return with(g_next.cache_data, &cache_data);
    return found;
}

PFN_vkVoidFunction VKAPI_CALL get_device_proc(VkDevice device, const char* name) {
    static const auto next = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa()(the_instance(), "vkGetDeviceProcAddr"));
    return wrap(name, next(device, name));
}
PFN_vkVoidFunction VKAPI_CALL get_instance_proc(VkInstance instance, const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&get_instance_proc);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&get_device_proc);
    if (std::strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&create_instance);
    if (std::strcmp(name, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&create_device);
    return wrap(name, gipa()(instance, name));
}

FARPROC WINAPI module_function(HMODULE module, LPCSTR name) {
    if (reinterpret_cast<uintptr_t>(name) > 0xffff && std::strcmp(name, "vkGetInstanceProcAddr") == 0) return reinterpret_cast<FARPROC>(&get_instance_proc);
    return GetProcAddress(module, name);
}

}  // namespace

std::recursive_mutex& angle_queue_lock() {
    static auto& lock = *new std::recursive_mutex();
    return lock;
}

// Through the module's import of GetProcAddress.
bool angle_hook_vulkan(void* gles_module) {
    auto* base = static_cast<uint8_t*>(gles_module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!gipa() || !imports.VirtualAddress) return false;
    for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress); d->Name; ++d) {
        if (!d->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + d->OriginalFirstThunk);
        auto* functions = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++functions) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const auto* import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(import->Name, "GetProcAddress") != 0) continue;
            DWORD before = 0;
            if (!VirtualProtect(&functions->u1.Function, sizeof functions->u1.Function, PAGE_READWRITE, &before)) return false;
            functions->u1.Function = reinterpret_cast<ULONGLONG>(&module_function);
            VirtualProtect(&functions->u1.Function, sizeof functions->u1.Function, before, &before);
            return true;
        }
    }
    return false;
}

bool angle_vulkan(AngleVulkan* out) {
    std::lock_guard<std::mutex> held(g_lock);
    *out = g_vulkan;
    return g_vulkan.device && g_vulkan.queue;
}

}  // namespace axrb::hle
