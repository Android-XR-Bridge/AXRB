// ANGLE's Vulkan device, shared with the OpenXR runtime (libgles.h).
//
// ANGLE loads vulkan-1.dll and asks it for vkGetInstanceProcAddr. It gets the
// one below: that of the loader the rest of this process uses (a handle must
// not wander between two copies of the loader), which adds the extensions PC
// OpenXR runtimes share images with, remembers the device, and holds a lock
// while the queue is used -- Vulkan leaves that to its callers, and the OpenXR
// runtime submits work to the same queue.
//
// It also has the GPU read ETC2 and EAC: "ETC2 and EAC textures" below.

#include "libgles.h"

#include "../log.h"
#include "../vk_host.h"
#include "../vk_texture.h"

#include <windows.h>
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>

#include "pipeline_data.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <tuple>
#include <type_traits>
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
        g_vulkan = {.serial = g_vulkan.serial};
        g_vulkan.instance = reinterpret_cast<uint64_t>(*out);
        vulkan_use_other_instance(g_vulkan.instance);
    }
    return r;
}
void VKAPI_CALL destroy_instance(VkInstance instance, const VkAllocationCallbacks* allocator) {
    vulkan_use_other_instance(0);
    reinterpret_cast<PFN_vkDestroyInstance>(gipa()(instance, "vkDestroyInstance"))(instance, allocator);
}

VkInstance the_instance() {
    std::lock_guard<std::mutex> held(g_lock);
    return reinterpret_cast<VkInstance>(g_vulkan.instance);
}

// --- ETC2 and EAC textures ---
//
// PC GPUs do not read these formats. ANGLE then decodes such a texture on the
// app's thread and keeps it uncompressed, at four to eight times the size.
// Instead it is told here that the GPU reads them, and its images and uploads
// go through ../vk_texture.cpp: the GPU decodes them, or it transcodes the
// blocks to BC ones, as for apps that use Vulkan themselves. Which of the two
// is the container's setting (Etc2Textures).
//
// Only the GPU does that as fast as an app may expect, so the formats are
// offered only if the shader for it is there when the device is made, and the
// GPU passes its test. The first start after an update of the driver or of AXRB
// has to build the shader: in that run ANGLE decodes. A GPU that reads the
// formats itself is left alone, and so is ASTC, which ANGLE decodes faster than
// a small GPU transcodes it.
//
// The transcoding runs in front of ANGLE's command buffer. Blocks that commands
// in there write would come too late, so libgles.cpp reads pixel buffer objects
// itself.

std::atomic<Etc2Textures> g_etc2_textures{Etc2Textures::kExact};  // the container's setting
std::atomic<bool> g_etc2{false};     // the formats are offered
bool g_etc2_exact = false;
bool g_etc2_device = false;          // the device is known to vk_texture.cpp

bool is_etc2(VkFormat format) { return format >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && format <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK; }

struct Etc2Features {
    VkPhysicalDeviceFeatures plain{};
    VkPhysicalDevicePipelineCreationCacheControlFeatures cache_control{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES};
};
// Whether the device about to be made can have them; asks for what they need.
bool prepare_etc2(VkInstance instance, VkPhysicalDevice physical, VkDeviceCreateInfo& info, Etc2Features& added) {
    // AXRB_DIRECT_GLES_ETC2, for tests, goes before the setting; "0" is "off".
    // AXRB_DIRECT_GPU_ETC2=0 leaves these textures to ANGLE as well.
    const char *const asked = std::getenv("AXRB_DIRECT_GLES_ETC2"), *const gpu = std::getenv("AXRB_DIRECT_GPU_ETC2");
    Etc2Textures textures = g_etc2_textures;
    if (asked && !std::strcmp(asked, "0")) textures = Etc2Textures::kOff;
    else if (asked && *asked && !parse_etc2_textures(asked, textures)) LOGW("gles", "unknown AXRB_DIRECT_GLES_ETC2=%s (exact, small, off)", asked);
    if (!vktex::enabled() || textures == Etc2Textures::kOff || (gpu && !std::strcmp(gpu, "0"))) return false;
    if (!info.queueCreateInfoCount || info.pQueueCreateInfos[0].flags) return false;  // for the GPU's test
    g_etc2_exact = textures == Etc2Textures::kExact;
    VkPhysicalDeviceFeatures supported{};
    reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(gipa()(instance, "vkGetPhysicalDeviceFeatures"))(physical, &supported);
    if (supported.textureCompressionETC2 || !supported.textureCompressionBC || !info.pEnabledFeatures) return false;
    added.plain = *info.pEnabledFeatures;
    added.plain.textureCompressionBC = VK_TRUE;
    info.pEnabledFeatures = &added.plain;
    // Today's ANGLE asks for this feature itself; there must not be a second one.
    for (auto* s = static_cast<const VkBaseInStructure*>(info.pNext); s; s = s->pNext) {
        if (s->sType == added.cache_control.sType) return reinterpret_cast<const VkPhysicalDevicePipelineCreationCacheControlFeatures*>(s)->pipelineCreationCacheControl;
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) return reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(s)->pipelineCreationCacheControl;
    }
    const auto wanted = [](const char* name) { return std::strcmp(name, VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME) == 0; };
    if (std::none_of(info.ppEnabledExtensionNames, info.ppEnabledExtensionNames + info.enabledExtensionCount, wanted)) return false;
    added.cache_control.pipelineCreationCacheControl = VK_TRUE;
    added.cache_control.pNext = const_cast<void*>(info.pNext);
    info.pNext = &added.cache_control;
    return true;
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
                                             "VK_KHR_bind_memory2", "VK_KHR_timeline_semaphore",
                                             VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME});
    VkDeviceCreateInfo copy = *info;
    copy.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    copy.ppEnabledExtensionNames = extensions.data();
    Etc2Features added;
    bool etc2 = prepare_etc2(instance, physical, copy, added);
    VkResult r = create(physical, &copy, allocator, out);
    if (r != VK_SUCCESS) {
        etc2 = false;
        r = create(physical, info, allocator, out);
    }
    if (r == VK_SUCCESS) {
        g_etc2_device = etc2;
        g_etc2 = etc2 && vktex::add_etc2_device(instance, physical, *out, copy.pQueueCreateInfos[0].queueFamilyIndex, g_etc2_exact);
        if (g_etc2) LOGI("gles", "ETC2 and EAC textures are %s", g_etc2_exact ? "decoded by the GPU" : "stored as BC");
        else if (etc2) LOGI("gles", "ETC2 and EAC textures are decoded by ANGLE in this run: the GPU's shader for them is not built yet, or its test failed");
        std::lock_guard<std::mutex> held(g_lock);
        g_vulkan.physical = reinterpret_cast<uint64_t>(physical);
        g_vulkan.device = reinterpret_cast<uint64_t>(*out);
        g_vulkan.queue = 0;
        ++g_vulkan.serial;
    }
    return r;
}

// The commands ANGLE's ETC2 and EAC images need, by way of vk_texture.cpp: they
// make the images and their views, and keep track of the uploads' buffers, their
// memory and the command buffers they are recorded in.
#define AXRB_ETC2_COMMANDS(X)                                                                                                   \
    X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceFormatProperties2) X(vkGetPhysicalDeviceFormatProperties2KHR)   \
    X(vkGetPhysicalDeviceImageFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties2)                                    \
    X(vkGetPhysicalDeviceImageFormatProperties2KHR) X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView)                     \
    X(vkGetDeviceImageMemoryRequirements) X(vkGetDeviceImageMemoryRequirementsKHR) X(vkCreateBuffer) X(vkDestroyBuffer)         \
    X(vkBindBufferMemory) X(vkBindBufferMemory2) X(vkBindBufferMemory2KHR) X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory)   \
    X(vkUnmapMemory) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkResetCommandPool) X(vkAllocateCommandBuffers)           \
    X(vkFreeCommandBuffers) X(vkBeginCommandBuffer) X(vkResetCommandBuffer) X(vkCmdCopyBufferToImage)                           \
    X(vkCmdCopyBufferToImage2) X(vkCmdCopyBufferToImage2KHR) X(vkCmdCopyImage) X(vkCmdExecuteCommands) X(vkQueueSubmit)         \
    X(vkQueueSubmit2) X(vkQueueSubmit2KHR)

vktex::Override texture_override(const char* name) {
    static const auto all = vktex::overrides();
    const auto at = std::find_if(all.begin(), all.end(), [&](const auto& o) { return std::strcmp(o.first, name) == 0; });
    return at == all.end() ? nullptr : at->second;
}

// Whether the substitution has to see this call; most only if they are about
// one of its formats. What it does not do is refused here: images the CPU
// writes, by a linear layout or by host image copies.
enum class Etc2 { kSee, kSkip, kRefuse };
constexpr VkImageUsageFlags kEtc2Usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr VkFormatFeatureFlags kEtc2Features = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
    VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
template <typename... A>
Etc2 etc2_call(A...) { return Etc2::kSee; }
Etc2 etc2_format(VkFormat format, VkImageTiling tiling, VkImageUsageFlags usage) {
    if (!is_etc2(format)) return Etc2::kSkip;
    return tiling != VK_IMAGE_TILING_OPTIMAL || usage & ~kEtc2Usage ? Etc2::kRefuse : Etc2::kSee;
}
Etc2 etc2_call(VkPhysicalDevice, VkFormat format, VkFormatProperties*) { return is_etc2(format) ? Etc2::kSee : Etc2::kSkip; }
Etc2 etc2_call(VkPhysicalDevice, VkFormat format, VkFormatProperties2*) { return is_etc2(format) ? Etc2::kSee : Etc2::kSkip; }
Etc2 etc2_call(VkPhysicalDevice, VkFormat format, VkImageType, VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags, VkImageFormatProperties*) {
    return etc2_format(format, tiling, usage);
}
Etc2 etc2_call(VkPhysicalDevice, const VkPhysicalDeviceImageFormatInfo2* info, VkImageFormatProperties2*) { return etc2_format(info->format, info->tiling, info->usage); }
Etc2 etc2_call(VkDevice, const VkImageCreateInfo* info, const VkAllocationCallbacks*, VkImage*) { return etc2_format(info->format, info->tiling, info->usage); }
Etc2 etc2_call(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView*) { return is_etc2(info->format) ? Etc2::kSee : Etc2::kSkip; }
Etc2 etc2_call(VkDevice, const VkDeviceImageMemoryRequirements* info, VkMemoryRequirements2*) { return is_etc2(info->pCreateInfo->format) ? Etc2::kSee : Etc2::kSkip; }
// The blocks of a substituted image are others than the app knows. A copy to or
// from an image of integers, which could tell, is left out. (ANGLE refuses it
// when it decodes these formats.)
Etc2 etc2_call(VkCommandBuffer, VkImage from, VkImageLayout, VkImage to, VkImageLayout, uint32_t, const VkImageCopy*) {
    if (vktex::substituted(from) == vktex::substituted(to)) return Etc2::kSkip;
    static std::once_flag once;
    std::call_once(once, [] { LOGW("gles", "a copy between an ETC2 texture and one of another format is not possible: left out"); });
    return Etc2::kRefuse;
}
// What of the answer is not so.
template <typename... A>
void etc2_answer(A...) {}
void etc2_answer(VkPhysicalDevice, VkFormat, VkFormatProperties* out) { *out = {0, out->optimalTilingFeatures & kEtc2Features, 0}; }
void etc2_answer(VkPhysicalDevice device, VkFormat format, VkFormatProperties2* out) {
    etc2_answer(device, format, &out->formatProperties);
    for (auto* s = static_cast<VkBaseOutStructure*>(out->pNext); s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
            auto* more = reinterpret_cast<VkFormatProperties3*>(s);
            more->linearTilingFeatures = more->bufferFeatures = 0;
            more->optimalTilingFeatures &= kEtc2Features;
        }
}
// "exact": a question about a format is asked about the one its pixels are stored in.
template <typename T>
T etc2_stored(T v, VkPhysicalDeviceImageFormatInfo2&) { return v; }
VkFormat etc2_stored(VkFormat format, VkPhysicalDeviceImageFormatInfo2&) { return vktex::pixel_format(format); }
const VkPhysicalDeviceImageFormatInfo2* etc2_stored(const VkPhysicalDeviceImageFormatInfo2* info, VkPhysicalDeviceImageFormatInfo2& copy) {
    copy = *info;
    copy.format = vktex::pixel_format(info->format);
    return &copy;
}

template <typename T>
uint64_t slot(T v) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uint64_t>(v);
    else return static_cast<uint64_t>(v);
}
template <typename F, typename Name>
struct Etc2Command;
template <typename R, typename... A, typename Name>
struct Etc2Command<R(VKAPI_PTR*)(A...), Name> {
    static inline R(VKAPI_PTR* next)(A...) = nullptr;
    static inline vktex::Override run = nullptr;
    static R VKAPI_CALL call(A... a) {
        const Etc2 what = g_etc2.load(std::memory_order_relaxed) ? etc2_call(a...) : Etc2::kSkip;
        if (what == Etc2::kSkip) return next(a...);
        if constexpr (std::is_void_v<R>) {
            if (what == Etc2::kRefuse) return;
        } else {
            if (what == Etc2::kRefuse) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        }
        if constexpr (std::is_same_v<std::tuple_element_t<0, std::tuple<A...>>, VkPhysicalDevice>)
            if (g_etc2_exact) {
                VkPhysicalDeviceImageFormatInfo2 copy;
                if constexpr (std::is_void_v<R>) {
                    next(etc2_stored(a, copy)...);
                    return etc2_answer(a...);
                } else return next(etc2_stored(a, copy)...);
            }
        std::unique_lock<std::recursive_mutex> held;
        if constexpr (std::is_same_v<std::tuple_element_t<0, std::tuple<A...>>, VkQueue>) held = std::unique_lock(angle_queue_lock());
        const uint64_t slots[] = {slot(a)...};
        const uint64_t result = run(slots);
        etc2_answer(a...);
        if constexpr (!std::is_void_v<R>) return static_cast<R>(static_cast<int64_t>(result));
    }
};
PFN_vkVoidFunction wrap_etc2(const char* name, PFN_vkVoidFunction found) {
    if (!found) return found;
#define X(command)                                                                                          \
    if (std::strcmp(name, #command) == 0) {                                                                 \
        struct Name;                                                                                        \
        using Command = Etc2Command<PFN_##command, Name>;                                                   \
        Command::next = reinterpret_cast<PFN_##command>(found);                                             \
        Command::run = texture_override(#command);                                                          \
        return reinterpret_cast<PFN_vkVoidFunction>(&Command::call);                                        \
    }
    AXRB_ETC2_COMMANDS(X)
#undef X
    return found;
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
    if (g_etc2_device) {
        g_etc2 = g_etc2_device = false;
        const uint64_t slots[] = {slot(device), 0};
        texture_override("vkDestroyDevice")(slots);
        return;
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
    return wrap_etc2(name, wrap(name, next(device, name)));
}
PFN_vkVoidFunction VKAPI_CALL get_instance_proc(VkInstance instance, const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&get_instance_proc);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&get_device_proc);
    if (std::strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&create_instance);
    if (std::strcmp(name, "vkDestroyInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&destroy_instance);
    if (std::strcmp(name, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&create_device);
    return wrap_etc2(name, wrap(name, gipa()(instance, name)));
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

void angle_etc2_textures(Etc2Textures textures) { g_etc2_textures = textures; }
bool angle_etc2_on_gpu() { return g_etc2.load(std::memory_order_relaxed); }

bool angle_vulkan(AngleVulkan* out) {
    std::lock_guard<std::mutex> held(g_lock);
    *out = g_vulkan;
    return g_vulkan.device && g_vulkan.queue;
}

}  // namespace axrb::hle
