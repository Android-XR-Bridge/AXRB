// Host build of the emulator layer's texture substitution (see vk_texture.h).
// The wiring mirrors runtime/vulkan/android_vulkan_layer.cpp; "next" is the
// host loader's entry point instead of the next layer's.

#include "vk_texture.h"

#include "log.h"
#include "vk_cache.h"
#include "vk_host.h"
#include "props.h"

#include "texture/astc_substitution.h"
#include "texture/hle_textures.h"

#include <atomic>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <map>
#include <algorithm>
#include <memory>
#include <shared_mutex>
#include <string>

// --- android/log.h and sys/system_properties.h for the shared code -------------------------

int __android_log_print(int priority, const char* tag, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const auto level = priority >= ANDROID_LOG_ERROR  ? axrb::LogLevel::Error
                       : priority == ANDROID_LOG_WARN ? axrb::LogLevel::Warn
                       : priority == ANDROID_LOG_INFO ? axrb::LogLevel::Info
                                                      : axrb::LogLevel::Debug;
    axrb::log_writev(level, tag, format, args);
    va_end(args);
    return 0;
}

int __system_property_get(const char* name, char* value) {
    const std::string v = axrb::property_get(name);
    const size_t n = std::min<size_t>(v.size(), PROP_VALUE_MAX - 1);
    std::memcpy(value, v.data(), n);
    value[n] = 0;
    return static_cast<int>(n);
}

namespace axrb::vktex {
namespace {

using texture::AstcSubstitution;
using texture::DeviceCalls;

Lookup g_lookup = nullptr;

void* key(const void* handle) { return handle ? *reinterpret_cast<void* const*>(handle) : nullptr; }

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    std::shared_ptr<const DeviceCalls> calls;
};

std::shared_mutex g_lock;
std::map<void*, Device> g_devices;
// Changes (under g_lock) with every change of g_devices; never 0.
std::atomic<uint64_t> g_devices_generation{1};

// The substitution's calls of the device a dispatchable handle (device, queue,
// command buffer) belongs to; nullptr for a device without substitution.
//
// Every overridden command asks, on every render thread, so the answer is
// remembered per thread until the set of devices changes: no lock and no
// reference count shared between threads. The thread's reference keeps the
// calls alive; a caller's pointer stays valid as long as Vulkan lets it use
// the handle at all (a device is not destroyed while its objects are in use).
const DeviceCalls* calls_for(const void* handle) {
    void* const k = key(handle);
    thread_local vkcache::GenerationCache<void*, std::shared_ptr<const DeviceCalls>> last;
    if (last.hit(g_devices_generation.load(std::memory_order_acquire), k)) return last.value.get();
    std::shared_lock lock(g_lock);
    auto it = g_devices.find(k);
    last.set(g_devices_generation.load(std::memory_order_relaxed), k, it == g_devices.end() ? nullptr : it->second.calls);
    return last.value.get();
}

// Loader entry points (trampolines, valid for every device), resolved once per
// call site: used when a device has no substitution, and for physical devices.
// `name` must be a string literal (the cache is keyed by its address).
vkcache::LiteralCache<512> g_resolved;

template <typename F>
F host(const char* name) {
    if (void* cached = g_resolved.find(name)) return reinterpret_cast<F>(cached);
    PFN_vkVoidFunction fn = g_lookup(VK_NULL_HANDLE, name);
    if (fn) g_resolved.insert(name, reinterpret_cast<void*>(fn));
    return reinterpret_cast<F>(fn);
}

template <typename F>
F global(const char* name) {
    return host<F>(name);
}

template <typename T>
T a_(uint64_t v) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(static_cast<uintptr_t>(v));
    else return static_cast<T>(v);
}

uint64_t r_(VkResult r) { return static_cast<uint64_t>(static_cast<int64_t>(r)); }

AstcSubstitution& images() { return AstcSubstitution::instance(); }

// Like vkSetDeviceLoaderData: dispatchable objects created inside the
// substitution share the device's loader dispatch pointer.
VKAPI_ATTR VkResult VKAPI_CALL set_loader_data(VkDevice device, void* object) {
    *reinterpret_cast<void**>(object) = *reinterpret_cast<void**>(device);
    return VK_SUCCESS;
}

bool target_format(VkFormat format, VkFormat* target) {
    int bw = 0, bh = 0;
    bool srgb = false;
    texture::Codec codec = texture::Codec::None;
    return texture::compressed_format(format, bw, bh, srgb, codec, *target);
}

// Whether the device reads ASTC and ETC2 itself, as Apple Silicon does:
// nothing is substituted then. Desktop drivers that say so on Windows are
// not relied on.
bool native_formats(VkPhysicalDevice device) {
#ifdef __APPLE__
    static std::mutex lock;
    static std::map<VkPhysicalDevice, bool> known;
    std::lock_guard held(lock);
    auto [it, added] = known.try_emplace(device, false);
    if (added) {
        VkPhysicalDeviceFeatures features{};
        global<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures")(device, &features);
        it->second = features.textureCompressionASTC_LDR && features.textureCompressionETC2;
        if (it->second) LOGI("vulkan", "the GPU reads ASTC and ETC2 textures itself");
    }
    return it->second;
#else
    (void)device;
    return false;
#endif
}

// --- physical-device queries --------------------------------------------------------------

// Linear compressed images are CPU staging buffers backed by optimal images.
// Advertise the operations implemented by that backing image, rather than the
// desktop driver's (usually empty) native linear compressed-image capabilities.
constexpr VkFormatFeatureFlags kLinearFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
    VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kLinearUsage = VK_IMAGE_USAGE_SAMPLED_BIT |
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

uint64_t GetPhysicalDeviceFeatures(const uint64_t* a) {
    auto pd = a_<VkPhysicalDevice>(a[0]);
    auto* out = a_<VkPhysicalDeviceFeatures*>(a[1]);
    global<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures")(pd, out);
    if (out->textureCompressionBC) out->textureCompressionASTC_LDR = out->textureCompressionETC2 = VK_TRUE;
    return 0;
}

uint64_t features2(const uint64_t* a, const char* name) {
    auto pd = a_<VkPhysicalDevice>(a[0]);
    auto* out = a_<VkPhysicalDeviceFeatures2*>(a[1]);
    auto next = global<PFN_vkGetPhysicalDeviceFeatures2>(name);
    if (!next) next = global<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2");
    next(pd, out);
    if (out->features.textureCompressionBC)
        out->features.textureCompressionASTC_LDR = out->features.textureCompressionETC2 = VK_TRUE;
    return 0;
}
uint64_t GetPhysicalDeviceFeatures2(const uint64_t* a) { return features2(a, "vkGetPhysicalDeviceFeatures2"); }
uint64_t GetPhysicalDeviceFeatures2KHR(const uint64_t* a) { return features2(a, "vkGetPhysicalDeviceFeatures2KHR"); }

uint64_t GetPhysicalDeviceFormatProperties(const uint64_t* a) {
    auto pd = a_<VkPhysicalDevice>(a[0]);
    auto format = static_cast<VkFormat>(a[1]);
    VkFormat target;
    const bool substituted = !native_formats(pd) && target_format(format, &target);
    if (substituted) format = target;
    global<PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties")(
        pd, format, a_<VkFormatProperties*>(a[2]));
    if (substituted) {
        auto* out = a_<VkFormatProperties*>(a[2]);
        out->linearTilingFeatures = out->optimalTilingFeatures & kLinearFeatures;
        out->bufferFeatures = 0;
    }
    return 0;
}

uint64_t format_properties2(const uint64_t* a, const char* name) {
    auto pd = a_<VkPhysicalDevice>(a[0]);
    auto format = static_cast<VkFormat>(a[1]);
    VkFormat target;
    const bool substituted = !native_formats(pd) && target_format(format, &target);
    if (substituted) format = target;
    auto next = global<PFN_vkGetPhysicalDeviceFormatProperties2>(name);
    if (!next) next = global<PFN_vkGetPhysicalDeviceFormatProperties2>("vkGetPhysicalDeviceFormatProperties2");
    next(pd, format, a_<VkFormatProperties2*>(a[2]));
    if (substituted) {
        auto* out = a_<VkFormatProperties2*>(a[2]);
        out->formatProperties.linearTilingFeatures = out->formatProperties.optimalTilingFeatures & kLinearFeatures;
        out->formatProperties.bufferFeatures = 0;
        for (auto* chain = static_cast<VkBaseOutStructure*>(out->pNext); chain; chain = chain->pNext)
            if (chain->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
                auto* props = reinterpret_cast<VkFormatProperties3*>(chain);
                props->linearTilingFeatures = props->optimalTilingFeatures & kLinearFeatures;
                props->bufferFeatures = 0;
            }
    }
    return 0;
}
uint64_t GetPhysicalDeviceFormatProperties2(const uint64_t* a) {
    return format_properties2(a, "vkGetPhysicalDeviceFormatProperties2");
}
uint64_t GetPhysicalDeviceFormatProperties2KHR(const uint64_t* a) {
    return format_properties2(a, "vkGetPhysicalDeviceFormatProperties2KHR");
}

uint64_t GetPhysicalDeviceImageFormatProperties(const uint64_t* a) {
    auto format = static_cast<VkFormat>(a[1]);
    auto tiling = static_cast<VkImageTiling>(a[3]);
    auto usage = static_cast<VkImageUsageFlags>(a[4]);
    VkFormat target;
    if (!native_formats(a_<VkPhysicalDevice>(a[0])) && target_format(format, &target)) {
        if (a[2] != VK_IMAGE_TYPE_2D && a[2] != VK_IMAGE_TYPE_3D)
            return r_(VK_ERROR_FORMAT_NOT_SUPPORTED);
        if (tiling == VK_IMAGE_TILING_LINEAR) {
            if (a[2] != VK_IMAGE_TYPE_2D || (usage & ~kLinearUsage)) return r_(VK_ERROR_FORMAT_NOT_SUPPORTED);
            tiling = VK_IMAGE_TILING_OPTIMAL;
            usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        } else if (tiling != VK_IMAGE_TILING_OPTIMAL) return r_(VK_ERROR_FORMAT_NOT_SUPPORTED);
        format = target;
    }
    return r_(global<PFN_vkGetPhysicalDeviceImageFormatProperties>("vkGetPhysicalDeviceImageFormatProperties")(
        a_<VkPhysicalDevice>(a[0]), format, static_cast<VkImageType>(a[2]), tiling,
        usage, static_cast<VkImageCreateFlags>(a[5]),
        a_<VkImageFormatProperties*>(a[6])));
}

uint64_t image_format_properties2(const uint64_t* a, const char* name) {
    auto info = *a_<const VkPhysicalDeviceImageFormatInfo2*>(a[1]);
    VkFormat target;
    if (!native_formats(a_<VkPhysicalDevice>(a[0])) && target_format(info.format, &target)) {
        if (info.type != VK_IMAGE_TYPE_2D && info.type != VK_IMAGE_TYPE_3D)
            return r_(VK_ERROR_FORMAT_NOT_SUPPORTED);
        if (info.tiling == VK_IMAGE_TILING_LINEAR) {
            if (info.type != VK_IMAGE_TYPE_2D || (info.usage & ~kLinearUsage)) return r_(VK_ERROR_FORMAT_NOT_SUPPORTED);
            info.tiling = VK_IMAGE_TILING_OPTIMAL;
            info.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        } else if (info.tiling != VK_IMAGE_TILING_OPTIMAL) return r_(VK_ERROR_FORMAT_NOT_SUPPORTED);
        info.format = target;
    }
    auto next = global<PFN_vkGetPhysicalDeviceImageFormatProperties2>(name);
    if (!next) next = global<PFN_vkGetPhysicalDeviceImageFormatProperties2>("vkGetPhysicalDeviceImageFormatProperties2");
    return r_(next(a_<VkPhysicalDevice>(a[0]), &info, a_<VkImageFormatProperties2*>(a[2])));
}
uint64_t GetPhysicalDeviceImageFormatProperties2(const uint64_t* a) {
    return image_format_properties2(a, "vkGetPhysicalDeviceImageFormatProperties2");
}
uint64_t GetPhysicalDeviceImageFormatProperties2KHR(const uint64_t* a) {
    return image_format_properties2(a, "vkGetPhysicalDeviceImageFormatProperties2KHR");
}

// --- device commands ----------------------------------------------------------------------

#define NEXT(field, name) (c ? c->field : host<decltype(DeviceCalls::field)>(name))

#include "vk_linear.inc"

uint64_t DestroyDevice(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    if (!device) return 0;
    if (calls_for(device)) {
        std::vector<VkImage> linearImages;
        {
            std::lock_guard lock(g_linear_lock);
            for (const auto& [image, linear] : g_linear)
                if (linear->device == device) linearImages.push_back(image);
        }
        for (VkImage image : linearImages) {
            images().destroy_image(device, image, nullptr);
            destroy_linear(device, image);
        }
        images().remove_device(device);
        std::unique_lock lock(g_lock);
        g_devices.erase(key(device));
        g_devices_generation.fetch_add(1, std::memory_order_release);
    }
    host<PFN_vkDestroyDevice>("vkDestroyDevice")(device, nullptr);
    return 0;
}

uint64_t CreateImage(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto* info = a_<const VkImageCreateInfo*>(a[1]);
    auto* out = a_<VkImage*>(a[3]);
    for (auto* next = static_cast<const VkBaseInStructure*>(info->pNext); next; next = next->pNext)
        TRACE("vkimage", "image extension sType=%u", next->sType);
    TRACE("vkimage", "create image format=%u type=%u extent=%ux%ux%u mips=%u layers=%u samples=%u flags=0x%x usage=0x%x next=%p",
         info->format, info->imageType, info->extent.width, info->extent.height, info->extent.depth,
         info->mipLevels, info->arrayLayers, info->samples, info->flags, info->usage, info->pNext);
    if (!calls_for(device)) return r_(host<PFN_vkCreateImage>("vkCreateImage")(device, info, nullptr, out));
    VkFormat substituted;
    if (info->tiling == VK_IMAGE_TILING_LINEAR && target_format(info->format, &substituted))
        return r_(create_linear(device, info, out));
    const VkResult result = images().create_image(device, info, nullptr, out);
    TRACE("vkimage", "created image=%p result=%d usage=0x%x", result == VK_SUCCESS ? *out : VK_NULL_HANDLE, result, info->usage);
    if (result != VK_SUCCESS) LOGW("vulkan", "image creation failed %d format=%u tiling=%u", result, info->format, info->tiling);
    return r_(result);
}

uint64_t DestroyImage(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto image = a_<VkImage>(a[1]);
    if (!calls_for(device)) host<PFN_vkDestroyImage>("vkDestroyImage")(device, image, nullptr);
    else images().destroy_image(device, image, nullptr);
    destroy_linear(device, image);
    return 0;
}

uint64_t CreateImageView(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto* info = a_<const VkImageViewCreateInfo*>(a[1]);
    auto* out = a_<VkImageView*>(a[3]);
    if (!calls_for(device)) return r_(host<PFN_vkCreateImageView>("vkCreateImageView")(device, info, nullptr, out));
    return r_(images().create_image_view(device, info, nullptr, out));
}

uint64_t device_image_memory_requirements(const uint64_t* a, const char* name) {
    const auto* info = a_<const VkDeviceImageMemoryRequirements*>(a[1]);
    VkFormat target;
    if (!calls_for(a_<VkDevice>(a[0])) || !target_format(info->pCreateInfo->format, &target)) {
        host<PFN_vkGetDeviceImageMemoryRequirements>(name)(
            a_<VkDevice>(a[0]), info, a_<VkMemoryRequirements2*>(a[2]));
        return 0;
    }
    // Maintenance4 queries must use the same substitution and linear staging
    // requirements as normal image creation, never the unsupported ASTC ICD path.
    VkImage image{};
    const uint64_t create[] = {a[0], reinterpret_cast<uint64_t>(info->pCreateInfo), 0, reinterpret_cast<uint64_t>(&image)};
    if (static_cast<int64_t>(CreateImage(create)) != VK_SUCCESS) {
        a_<VkMemoryRequirements2*>(a[2])->memoryRequirements = {};
        return 0;
    }
    VkImageMemoryRequirementsInfo2 query{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
    query.image = image;
    const uint64_t requirements[] = {a[0], reinterpret_cast<uint64_t>(&query), a[2]};
    GetImageMemoryRequirements2(requirements);
    const uint64_t destroy[] = {a[0], reinterpret_cast<uint64_t>(image), 0};
    DestroyImage(destroy);
    return 0;
}
uint64_t GetDeviceImageMemoryRequirements(const uint64_t* a) {
    return device_image_memory_requirements(a, "vkGetDeviceImageMemoryRequirements");
}
uint64_t GetDeviceImageMemoryRequirementsKHR(const uint64_t* a) {
    return device_image_memory_requirements(a, "vkGetDeviceImageMemoryRequirementsKHR");
}

uint64_t CreateBuffer(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto* info = a_<const VkBufferCreateInfo*>(a[1]);
    auto* out = a_<VkBuffer*>(a[3]);
    auto c = calls_for(device);
    const VkResult r = NEXT(createBuffer, "vkCreateBuffer")(device, info, nullptr, out);
    if (r == VK_SUCCESS && c) images().created_buffer(*out, info->size);
    return r_(r);
}

uint64_t DestroyBuffer(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto buffer = a_<VkBuffer>(a[1]);
    auto c = calls_for(device);
    if (c) images().destroyed_buffer(buffer);
    NEXT(destroyBuffer, "vkDestroyBuffer")(device, buffer, nullptr);
    return 0;
}

uint64_t BindBufferMemory(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto buffer = a_<VkBuffer>(a[1]);
    auto memory = a_<VkDeviceMemory>(a[2]);
    auto c = calls_for(device);
    const VkResult r = NEXT(bindBufferMemory, "vkBindBufferMemory")(device, buffer, memory, a[3]);
    if (r == VK_SUCCESS && c) images().bound_buffer(buffer, memory, a[3]);
    return r_(r);
}

uint64_t bind_buffer_memory2(const uint64_t* a, const char* name) {
    auto device = a_<VkDevice>(a[0]);
    const auto count = static_cast<uint32_t>(a[1]);
    auto* infos = a_<const VkBindBufferMemoryInfo*>(a[2]);
    auto c = calls_for(device);
    auto next = host<PFN_vkBindBufferMemory2>(name);
    const VkResult r = next(device, count, infos);
    if (r == VK_SUCCESS && c)
        for (uint32_t i = 0; i < count; ++i) images().bound_buffer(infos[i].buffer, infos[i].memory, infos[i].memoryOffset);
    return r_(r);
}
uint64_t BindBufferMemory2(const uint64_t* a) { return bind_buffer_memory2(a, "vkBindBufferMemory2"); }
uint64_t BindBufferMemory2KHR(const uint64_t* a) { return bind_buffer_memory2(a, "vkBindBufferMemory2KHR"); }

uint64_t AllocateMemory(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto* info = a_<const VkMemoryAllocateInfo*>(a[1]);
    auto* out = a_<VkDeviceMemory*>(a[3]);
    auto c = calls_for(device);
    const VkResult r = NEXT(allocateMemory, "vkAllocateMemory")(device, info, nullptr, out);
    if (r == VK_SUCCESS && c) images().allocated_memory(device, info, *out);
    return r_(r);
}

uint64_t FreeMemory(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto memory = a_<VkDeviceMemory>(a[1]);
    auto c = calls_for(device);
    if (c) images().free_memory(memory);
    NEXT(freeMemory, "vkFreeMemory")(device, memory, nullptr);
    return 0;
}

uint64_t MapMemory(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto memory = a_<VkDeviceMemory>(a[1]);
    auto** out = a_<void**>(a[5]);
    auto c = calls_for(device);
    const VkResult r = NEXT(mapMemory, "vkMapMemory")(device, memory, a[2], a[3], static_cast<VkMemoryMapFlags>(a[4]), out);
    if (r == VK_SUCCESS && c) images().mapped(memory, a[2], *out);
    return r_(r);
}

uint64_t UnmapMemory(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto memory = a_<VkDeviceMemory>(a[1]);
    auto c = calls_for(device);
    if (c) images().unmapped(memory);
    NEXT(unmapMemory, "vkUnmapMemory")(device, memory);
    return 0;
}

uint64_t CreateCommandPool(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto* info = a_<const VkCommandPoolCreateInfo*>(a[1]);
    auto* out = a_<VkCommandPool*>(a[3]);
    const VkResult r = host<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, info, nullptr, out);
    if (r == VK_SUCCESS && calls_for(device)) images().created_pool(*out, info->queueFamilyIndex);
    return r_(r);
}

uint64_t AllocateCommandBuffers(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto* info = a_<const VkCommandBufferAllocateInfo*>(a[1]);
    auto* out = a_<VkCommandBuffer*>(a[2]);
    // Through the loader's trampoline, which sets up the new handles' dispatch.
    const VkResult r = host<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, info, out);
    if (r == VK_SUCCESS && calls_for(device))
        images().allocated_command_buffers(device, info->commandPool, info->commandBufferCount, out,
                                           info->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    return r_(r);
}

uint64_t FreeCommandBuffers(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto pool = a_<VkCommandPool>(a[1]);
    const auto count = static_cast<uint32_t>(a[2]);
    auto* buffers = a_<const VkCommandBuffer*>(a[3]);
    if (calls_for(device)) images().freed_command_buffers(count, buffers);
    host<PFN_vkFreeCommandBuffers>("vkFreeCommandBuffers")(device, pool, count, buffers);
    return 0;
}

uint64_t ResetCommandPool(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto pool = a_<VkCommandPool>(a[1]);
    auto c = calls_for(device);
    if (c) images().reset_pool(pool, false);
    return r_(NEXT(resetCommandPool, "vkResetCommandPool")(device, pool, static_cast<VkCommandPoolResetFlags>(a[2])));
}

uint64_t DestroyCommandPool(const uint64_t* a) {
    auto device = a_<VkDevice>(a[0]);
    auto pool = a_<VkCommandPool>(a[1]);
    auto c = calls_for(device);
    if (c) images().reset_pool(pool, true);
    NEXT(destroyCommandPool, "vkDestroyCommandPool")(device, pool, nullptr);
    return 0;
}

uint64_t BeginCommandBuffer(const uint64_t* a) {
    auto command = a_<VkCommandBuffer>(a[0]);
    auto* info = a_<const VkCommandBufferBeginInfo*>(a[1]);
    auto c = calls_for(command);
    if (c) images().reset_command_buffer(command);
    const VkResult r = NEXT(beginCommandBuffer, "vkBeginCommandBuffer")(command, info);
    if (r == VK_SUCCESS && c) images().began(command, info->flags);
    return r_(r);
}

uint64_t ResetCommandBuffer(const uint64_t* a) {
    auto command = a_<VkCommandBuffer>(a[0]);
    auto c = calls_for(command);
    if (c) images().reset_command_buffer(command);
    return r_(NEXT(resetCommandBuffer, "vkResetCommandBuffer")(command, static_cast<VkCommandBufferResetFlags>(a[1])));
}

uint64_t CmdCopyBufferToImage(const uint64_t* a) {
    auto command = a_<VkCommandBuffer>(a[0]);
    auto source = a_<VkBuffer>(a[1]);
    auto target = a_<VkImage>(a[2]);
    auto layout = static_cast<VkImageLayout>(a[3]);
    const auto count = static_cast<uint32_t>(a[4]);
    auto* regions = a_<const VkBufferImageCopy*>(a[5]);
    auto c = calls_for(command);
    if (c && images().copy_buffer_to_image(command, c->device, source, target, layout, count, regions)) return 0;
    NEXT(copyBufferToImage, "vkCmdCopyBufferToImage")(command, source, target, layout, count, regions);
    return 0;
}

uint64_t copy_buffer_to_image2(const uint64_t* a, const char* name) {
    auto command = a_<VkCommandBuffer>(a[0]);
    auto* info = a_<const VkCopyBufferToImageInfo2*>(a[1]);
    auto c = calls_for(command);
    if (c) {
        std::vector<VkBufferImageCopy> regions(info->regionCount);
        for (uint32_t i = 0; i < info->regionCount; ++i) {
            const auto& r = info->pRegions[i];
            regions[i] = {r.bufferOffset, r.bufferRowLength, r.bufferImageHeight, r.imageSubresource, r.imageOffset, r.imageExtent};
        }
        if (images().copy_buffer_to_image(command, c->device, info->srcBuffer, info->dstImage, info->dstImageLayout,
                                          info->regionCount, regions.data()))
            return 0;
    }
    auto next = host<PFN_vkCmdCopyBufferToImage2>(name);
    next(command, info);
    return 0;
}
uint64_t CmdCopyBufferToImage2(const uint64_t* a) { return copy_buffer_to_image2(a, "vkCmdCopyBufferToImage2"); }
uint64_t CmdCopyBufferToImage2KHR(const uint64_t* a) { return copy_buffer_to_image2(a, "vkCmdCopyBufferToImage2KHR"); }

uint64_t CmdExecuteCommands(const uint64_t* a) {
    auto command = a_<VkCommandBuffer>(a[0]);
    const auto count = static_cast<uint32_t>(a[1]);
    auto* secondaries = a_<const VkCommandBuffer*>(a[2]);
    auto c = calls_for(command);
    if (c) images().executed(command, count, secondaries);
    NEXT(executeCommands, "vkCmdExecuteCommands")(command, count, secondaries);
    return 0;
}

uint64_t QueueSubmit(const uint64_t* a) {
    auto queue = a_<VkQueue>(a[0]);
    const auto count = static_cast<uint32_t>(a[1]);
    auto* submits = a_<const VkSubmitInfo*>(a[2]);
    auto fence = a_<VkFence>(a[3]);
    auto c = calls_for(queue);
    auto next = NEXT(queueSubmit, "vkQueueSubmit");
    if (!c) return r_(next(queue, count, submits, fence));
    for (uint32_t i = 0; i < count; ++i) images().before_submit(submits[i].commandBufferCount, submits[i].pCommandBuffers);
    if (!c->computeFamilies) return r_(next(queue, count, submits, fence));
    // GPU transcode commands go in front of the command buffer that uses their
    // images. Almost every submit has none: nothing is allocated for those.
    std::vector<VkSubmitInfo> modified;
    std::vector<std::vector<VkCommandBuffer>> lists;
    std::vector<VkCommandBuffer> extra;
    for (uint32_t i = 0; i < count; ++i) {
        std::vector<VkCommandBuffer>* list = nullptr;
        const VkCommandBuffer* buffers = submits[i].pCommandBuffers;
        for (uint32_t j = 0; j < submits[i].commandBufferCount; ++j) {
            extra.clear();
            images().gpu_commands(buffers[j], extra, queue);
            if (!list) {
                if (extra.empty()) continue;
                if (lists.empty()) lists.resize(count);
                list = &lists[i];
                list->assign(buffers, buffers + j);
            }
            list->insert(list->end(), extra.begin(), extra.end());
            list->push_back(buffers[j]);
        }
        if (list) {
            if (modified.empty()) modified.assign(submits, submits + count);
            modified[i].commandBufferCount = static_cast<uint32_t>(list->size());
            modified[i].pCommandBuffers = list->data();
        }
    }
    return r_(next(queue, count, modified.empty() ? submits : modified.data(), fence));
}

uint64_t queue_submit2(const uint64_t* a, const char* name) {
    auto queue = a_<VkQueue>(a[0]);
    const auto count = static_cast<uint32_t>(a[1]);
    auto* submits = a_<const VkSubmitInfo2*>(a[2]);
    auto fence = a_<VkFence>(a[3]);
    auto c = calls_for(queue);
    auto next = host<PFN_vkQueueSubmit2>(name);
    if (!c) return r_(next(queue, count, submits, fence));
    {
        VkCommandBuffer few[32];
        std::vector<VkCommandBuffer> many;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t n = submits[i].commandBufferInfoCount;
            VkCommandBuffer* buffers = few;
            if (n > sizeof few / sizeof few[0]) {
                many.resize(n);
                buffers = many.data();
            }
            for (uint32_t j = 0; j < n; ++j) buffers[j] = submits[i].pCommandBufferInfos[j].commandBuffer;
            images().before_submit(n, buffers);
        }
    }
    if (!c->computeFamilies) return r_(next(queue, count, submits, fence));
    // As in QueueSubmit: nothing is allocated for a submit without GPU transcodes.
    std::vector<VkSubmitInfo2> modified;
    std::vector<std::vector<VkCommandBufferSubmitInfo>> lists;
    std::vector<VkCommandBuffer> extra;
    for (uint32_t i = 0; i < count; ++i) {
        std::vector<VkCommandBufferSubmitInfo>* list = nullptr;
        const VkCommandBufferSubmitInfo* infos = submits[i].pCommandBufferInfos;
        for (uint32_t j = 0; j < submits[i].commandBufferInfoCount; ++j) {
            const auto& original = infos[j];
            extra.clear();
            images().gpu_commands(original.commandBuffer, extra, queue);
            if (!list) {
                if (extra.empty()) continue;
                if (lists.empty()) lists.resize(count);
                list = &lists[i];
                list->assign(infos, infos + j);
            }
            for (auto command : extra) {
                VkCommandBufferSubmitInfo item{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
                item.commandBuffer = command;
                item.deviceMask = original.deviceMask;
                list->push_back(item);
            }
            list->push_back(original);
        }
        if (list) {
            if (modified.empty()) modified.assign(submits, submits + count);
            modified[i].commandBufferInfoCount = static_cast<uint32_t>(list->size());
            modified[i].pCommandBufferInfos = list->data();
        }
    }
    return r_(next(queue, count, modified.empty() ? submits : modified.data(), fence));
}
uint64_t QueueSubmit2(const uint64_t* a) { return queue_submit2(a, "vkQueueSubmit2"); }
uint64_t QueueSubmit2KHR(const uint64_t* a) { return queue_submit2(a, "vkQueueSubmit2KHR"); }

#undef NEXT

}  // namespace

void init(Lookup lookup) { g_lookup = lookup; }

bool enabled() { return texture::astc_to_bc7_enabled(); }

void compile_astc_shader_on_a_thread() {
    texture::GpuAstc::on_a_thread = [](bool compiled, double milliseconds) {
        if (compiled) LOGI("vulkan", "ASTC shader ready after %.0f ms in the background", milliseconds);
        else LOGW("vulkan", "the ASTC shader could not be made; the CPU transcodes these textures");
    };
}

std::vector<std::pair<const char*, Override>> overrides() {
    if (!enabled()) return {};
    return {
        {"vkGetPhysicalDeviceFeatures", GetPhysicalDeviceFeatures},
        {"vkGetPhysicalDeviceFeatures2", GetPhysicalDeviceFeatures2},
        {"vkGetPhysicalDeviceFeatures2KHR", GetPhysicalDeviceFeatures2KHR},
        {"vkGetPhysicalDeviceFormatProperties", GetPhysicalDeviceFormatProperties},
        {"vkGetPhysicalDeviceFormatProperties2", GetPhysicalDeviceFormatProperties2},
        {"vkGetPhysicalDeviceFormatProperties2KHR", GetPhysicalDeviceFormatProperties2KHR},
        {"vkGetPhysicalDeviceImageFormatProperties", GetPhysicalDeviceImageFormatProperties},
        {"vkGetPhysicalDeviceImageFormatProperties2", GetPhysicalDeviceImageFormatProperties2},
        {"vkGetPhysicalDeviceImageFormatProperties2KHR", GetPhysicalDeviceImageFormatProperties2KHR},
        {"vkDestroyDevice", DestroyDevice},
        {"vkCreateImage", CreateImage},
        {"vkDestroyImage", DestroyImage},
        {"vkCreateImageView", CreateImageView},
        {"vkGetImageMemoryRequirements", GetImageMemoryRequirements},
        {"vkGetImageMemoryRequirements2", GetImageMemoryRequirements2},
        {"vkGetImageMemoryRequirements2KHR", GetImageMemoryRequirements2KHR},
        {"vkGetDeviceImageMemoryRequirements", GetDeviceImageMemoryRequirements},
        {"vkGetDeviceImageMemoryRequirementsKHR", GetDeviceImageMemoryRequirementsKHR},
        {"vkBindImageMemory", BindImageMemory},
        {"vkBindImageMemory2", BindImageMemory2},
        {"vkBindImageMemory2KHR", BindImageMemory2KHR},
        {"vkGetImageSubresourceLayout", GetImageSubresourceLayout},
        {"vkCmdPipelineBarrier", CmdPipelineBarrier},
        {"vkCmdPipelineBarrier2", CmdPipelineBarrier2},
        {"vkCmdPipelineBarrier2KHR", CmdPipelineBarrier2KHR},
        {"vkCreateBuffer", CreateBuffer},
        {"vkDestroyBuffer", DestroyBuffer},
        {"vkBindBufferMemory", BindBufferMemory},
        {"vkBindBufferMemory2", BindBufferMemory2},
        {"vkBindBufferMemory2KHR", BindBufferMemory2KHR},
        {"vkAllocateMemory", AllocateMemory},
        {"vkFreeMemory", FreeMemory},
        {"vkMapMemory", MapMemory},
        {"vkUnmapMemory", UnmapMemory},
        {"vkCreateCommandPool", CreateCommandPool},
        {"vkAllocateCommandBuffers", AllocateCommandBuffers},
        {"vkFreeCommandBuffers", FreeCommandBuffers},
        {"vkResetCommandPool", ResetCommandPool},
        {"vkDestroyCommandPool", DestroyCommandPool},
        {"vkBeginCommandBuffer", BeginCommandBuffer},
        {"vkResetCommandBuffer", ResetCommandBuffer},
        {"vkCmdCopyBufferToImage", CmdCopyBufferToImage},
        {"vkCmdCopyBufferToImage2", CmdCopyBufferToImage2},
        {"vkCmdCopyBufferToImage2KHR", CmdCopyBufferToImage2KHR},
        {"vkCmdExecuteCommands", CmdExecuteCommands},
        {"vkQueueSubmit", QueueSubmit},
        {"vkQueueSubmit2", QueueSubmit2},
        {"vkQueueSubmit2KHR", QueueSubmit2KHR},
    };
}

void prepare_device(VkInstance instance, VkPhysicalDevice physical, VkDeviceCreateInfo& info, DeviceFeatures& state) {
    if (!enabled()) return;
    VkPhysicalDeviceFeatures supported{};
    reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(g_lookup(instance, "vkGetPhysicalDeviceFeatures"))(physical, &supported);
    if (!supported.textureCompressionBC || native_formats(physical)) return;
    state.active = true;
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node; node = node->pNext)
        if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
            state.features2 = reinterpret_cast<VkPhysicalDeviceFeatures2*>(const_cast<VkBaseInStructure*>(node));
    auto adjust = [](VkPhysicalDeviceFeatures& f) {
        f.textureCompressionBC = VK_TRUE;
        f.textureCompressionASTC_LDR = VK_FALSE;
        f.textureCompressionETC2 = VK_FALSE;
    };
    if (state.features2) {
        // Guest memory: restored in finish_device.
        state.saved2 = state.features2->features;
        adjust(state.features2->features);
    } else {
        if (info.pEnabledFeatures) state.plain = *info.pEnabledFeatures;
        adjust(state.plain);
        info.pEnabledFeatures = &state.plain;
    }
}

void finish_device(VkInstance instance, VkPhysicalDevice physical, const VkDeviceCreateInfo&, DeviceFeatures& state,
                   VkResult result, VkDevice device) {
    if (state.features2) state.features2->features = state.saved2;
    if (!state.active || result != VK_SUCCESS) return;
    auto gipa = [&](const char* name) { return g_lookup(instance, name); };
    DeviceCalls calls;
    calls.device = device;
    calls.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa("vkGetDeviceProcAddr"));
    calls.loader = set_loader_data;
    calls.astc = !state.etc2_only;
    calls.etc2Pixels = state.etc2_pixels;
    if (property_get("debug.axrb.astc_gpu") != "0") {
        auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            gipa("vkGetPhysicalDeviceQueueFamilyProperties"));
        uint32_t n = 0;
        query(physical, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        query(physical, &n, families.data());
        for (uint32_t i = 0; i < n && i < 32; ++i)
            if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) calls.computeFamilies |= 1u << i;
        VkPhysicalDeviceProperties props{};
        reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa("vkGetPhysicalDeviceProperties"))(physical, &props);
        calls.maxStorageRange = props.limits.maxStorageBufferRange;
        // With an integrated GPU the last of many textures is ready sooner if
        // the CPU does its share.
        if (texture::hle_textures() && props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            const char* setting = std::getenv("AXRB_DIRECT_ASTC_BLOCKS");
            calls.astcBlocks = !setting || std::strcmp(setting, "0");
        }
    }
    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa("vkGetPhysicalDeviceMemoryProperties"))(physical,
                                                                                                          &calls.memory);
    auto fn = [&](const char* name) { return calls.gdpa(device, name); };
#define AXRB_CALL(field, name) calls.field = reinterpret_cast<decltype(calls.field)>(fn(#name))
    AXRB_CALL(createImage, vkCreateImage);
    AXRB_CALL(destroyImage, vkDestroyImage);
    AXRB_CALL(createImageView, vkCreateImageView);
    AXRB_CALL(createBuffer, vkCreateBuffer);
    AXRB_CALL(destroyBuffer, vkDestroyBuffer);
    AXRB_CALL(bufferRequirements, vkGetBufferMemoryRequirements);
    AXRB_CALL(bindBufferMemory, vkBindBufferMemory);
    AXRB_CALL(bindBufferMemory2, vkBindBufferMemory2);
    AXRB_CALL(allocateMemory, vkAllocateMemory);
    AXRB_CALL(freeMemory, vkFreeMemory);
    AXRB_CALL(mapMemory, vkMapMemory);
    AXRB_CALL(unmapMemory, vkUnmapMemory);
    AXRB_CALL(allocateCommandBuffers, vkAllocateCommandBuffers);
    AXRB_CALL(freeCommandBuffers, vkFreeCommandBuffers);
    AXRB_CALL(resetCommandPool, vkResetCommandPool);
    AXRB_CALL(destroyCommandPool, vkDestroyCommandPool);
    AXRB_CALL(beginCommandBuffer, vkBeginCommandBuffer);
    AXRB_CALL(resetCommandBuffer, vkResetCommandBuffer);
    AXRB_CALL(copyBufferToImage, vkCmdCopyBufferToImage);
    AXRB_CALL(copyBufferToImage2, vkCmdCopyBufferToImage2);
    AXRB_CALL(copyImageToBuffer, vkCmdCopyImageToBuffer);
    AXRB_CALL(executeCommands, vkCmdExecuteCommands);
    AXRB_CALL(queueSubmit, vkQueueSubmit);
    AXRB_CALL(queueSubmit2, vkQueueSubmit2);
#undef AXRB_CALL
    if (!calls.bindBufferMemory2) calls.bindBufferMemory2 = reinterpret_cast<PFN_vkBindBufferMemory2>(fn("vkBindBufferMemory2KHR"));
    if (!calls.copyBufferToImage2)
        calls.copyBufferToImage2 = reinterpret_cast<PFN_vkCmdCopyBufferToImage2>(fn("vkCmdCopyBufferToImage2KHR"));
    if (!calls.queueSubmit2) calls.queueSubmit2 = reinterpret_cast<PFN_vkQueueSubmit2>(fn("vkQueueSubmit2KHR"));
    auto shared = std::make_shared<const DeviceCalls>(calls);
    {
        std::unique_lock lock(g_lock);
        g_devices[key(device)] = {device, shared};
        g_devices_generation.fetch_add(1, std::memory_order_release);
    }
    images().add_device(calls);
}

bool add_etc2_device(VkInstance instance, VkPhysicalDevice physical, VkDevice device, uint32_t family, bool pixels) {
    if (!enabled()) return false;
    DeviceFeatures state;
    state.active = state.etc2_only = true;
    state.etc2_pixels = pixels;
    finish_device(instance, physical, {}, state, VK_SUCCESS, device);
    VkQueue queue = VK_NULL_HANDLE;
    host<PFN_vkGetDeviceQueue>("vkGetDeviceQueue")(device, family, 0, &queue);
    return images().etc2_at_once(device, queue, family);
}
VkFormat pixel_format(VkFormat format) {
    int bw = 0, bh = 0;
    bool srgb = false;
    texture::Codec codec = texture::Codec::None;
    VkFormat target;
    return texture::compressed_format(format, bw, bh, srgb, codec, target) && codec != texture::Codec::Astc ? texture::pixel_format(codec, srgb) : format;
}
bool substituted(VkImage image) { return images().substituted(image); }

}  // namespace axrb::vktex

void axrb::configure_hle_textures() { texture::configure_hle_textures(); }
