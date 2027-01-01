#include "hardware_buffer_vulkan.h"

#include "hardware_buffer.h"

#include "../../log.h"
#include "../../vk_host.h"

#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
struct AHardwareBuffer;
struct ANativeWindow;
#include <vulkan/vulkan_android.h>

#include <atomic>
#include <map>
#include <set>
#include <string_view>
#include <shared_mutex>
#include <vector>

namespace axrb::hle {

namespace {

constexpr VkExternalMemoryHandleTypeFlags kBuffer = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
// The external format of pictures of video. Any number but 0 will do.
constexpr uint64_t kVideoFormat = 0x41585956;  // "AXYV"

// --- calls and chains --------------------------------------------------------------------

template <class T>
uint64_t slot(T v) {
    if constexpr (std::is_null_pointer_v<T>) return 0;
    else if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uint64_t>(v);
    else return static_cast<uint64_t>(v);
}
template <class T>
T to(uint64_t v) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(v);
    else return static_cast<T>(v);
}
// A command as the app would get it without this file.
template <class... A>
VkResult next(const char* name, A... args) {
    const uint64_t slots[] = {slot(args)..., 0};
    const int id = vulkan_command_id(name);
    return id < 0 ? VK_ERROR_EXTENSION_NOT_PRESENT : static_cast<VkResult>(vulkan_call(static_cast<uint32_t>(id), slots));
}
uint64_t code(VkResult r) { return static_cast<uint64_t>(static_cast<int64_t>(r)); }

template <class T>
T* find(const void* chain, VkStructureType type) {
    for (auto* s = static_cast<const VkBaseInStructure*>(chain); s; s = s->pNext)
        if (s->sType == type) return reinterpret_cast<T*>(const_cast<VkBaseInStructure*>(s));
    return nullptr;
}

// Takes one structure out of a chain until the end of the scope. `head`: the
// pNext of a copy, or of the app's own structure.
class Without {
public:
    Without(const void** head, const void* gone) {
        for (const void** link = head; *link; link = const_cast<const void**>(reinterpret_cast<const void* const*>(&static_cast<const VkBaseInStructure*>(*link)->pNext)))
            if (*link == gone) {
                link_ = link;
                saved_ = *link;
                *link = static_cast<const VkBaseInStructure*>(gone)->pNext;
                return;
            }
    }
    ~Without() {
        if (link_) *link_ = saved_;
    }
    Without(const Without&) = delete;
    Without& operator=(const Without&) = delete;

private:
    const void** link_ = nullptr;
    const void* saved_ = nullptr;
};

// --- formats -------------------------------------------------------------------------------

VkFormat vulkan_format(uint32_t format) {
    switch (format) {
        case kFormatRgba8: case kFormatRgbx8: return VK_FORMAT_R8G8B8A8_UNORM;
        case kFormatRgb8: return VK_FORMAT_R8G8B8_UNORM;
        case kFormatRgb565Buffer: return VK_FORMAT_R5G6B5_UNORM_PACK16;
        case kFormatRgbaF16: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case kFormatRgb10a2: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case kFormatD16: return VK_FORMAT_D16_UNORM;
        case kFormatD24: return VK_FORMAT_X8_D24_UNORM_PACK32;
        case kFormatD24S8: return VK_FORMAT_D24_UNORM_S8_UINT;
        case kFormatD32F: return VK_FORMAT_D32_SFLOAT;
        case kFormatD32FS8: return VK_FORMAT_D32_SFLOAT_S8_UINT;
        case kFormatS8: return VK_FORMAT_S8_UINT;
        case kFormatR8: return VK_FORMAT_R8_UNORM;
        default: return VK_FORMAT_UNDEFINED;
    }
}

// --- what was imported -----------------------------------------------------------------------

struct Image {
    VkFormat format;  // the host's
    uint32_t height;
    bool linear;
};
struct Memory {
    HardwareBufferHle* buffer;
    VkDevice device;
    uint8_t* mapped = nullptr;
    std::vector<int64_t> mirrors;
};

std::shared_mutex g_lock;  // what follows
auto& g_images = *new std::map<VkImage, Image>();
auto& g_memory = *new std::map<VkDeviceMemory, Memory>();
auto& g_conversions = *new std::set<VkSamplerYcbcrConversion>();  // of external formats: there is nothing behind them
// Whether any of that is of interest: most apps never import a buffer.
std::atomic<bool> g_used{false};

bool find_image(VkImage image, Image* out) {
    if (!g_used) return false;
    std::shared_lock<std::shared_mutex> held(g_lock);
    const auto it = g_images.find(image);
    if (it == g_images.end()) return false;
    *out = it->second;
    return true;
}

// The buffer's pixels in an image's memory. For mirrors: the buffer is locked.
void copy_pixels(HardwareBufferHle& buffer, uint8_t* out, size_t pitch, uint32_t height) {
    const HardwareBufferDesc& d = buffer.desc();
    const bool video = d.format == kFormatYuv420;
    if (const media::PicturePtr p = video || !buffer.stored() ? buffer.picture() : nullptr) {
        const uint32_t w = video ? p->width : p->crop_width, h = video ? p->height : p->crop_height;
        if (size_t{w} * 4 <= pitch && h <= height) media::picture_to_rgba(*p, out, pitch, false, video);
    } else if (const uint8_t* from = buffer.stored()) {
        const size_t row = std::min(buffer.row_bytes(), pitch);
        for (uint32_t y = 0; y < std::min(d.height, height); ++y) std::memcpy(out + pitch * y, from + buffer.row_bytes() * y, row);
    }
}

// --- the extension's commands --------------------------------------------------------------

VkImageCreateInfo linear_image(VkFormat format, uint32_t width, uint32_t height) {
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {width, height, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_LINEAR;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    return ci;
}

uint64_t GetAndroidHardwareBufferProperties(const uint64_t* a) {
    auto* device = to<VkDevice>(a[0]);
    auto* out = to<VkAndroidHardwareBufferPropertiesANDROID*>(a[2]);
    const auto* b = HardwareBufferHle::at(a[1]);
    if (!b || !out) return code(VK_ERROR_INVALID_EXTERNAL_HANDLE_KHR);
    const HardwareBufferDesc& d = b->desc();
    const bool video = d.format == kFormatYuv420;
    const VkFormat format = vulkan_format(d.format);
    out->allocationSize = d.format == kFormatBlob ? d.width : b->row_bytes() * d.height * d.layers;
    out->memoryTypeBits = ~0u;
    VkPhysicalDeviceMemoryProperties memory{};
    next("vkGetPhysicalDeviceMemoryProperties", to<VkPhysicalDevice>(vulkan_physical_device(a[0])), &memory);
    if (memory.memoryTypeCount) out->memoryTypeBits = static_cast<uint32_t>((uint64_t{1} << memory.memoryTypeCount) - 1);
    if (d.format != kFormatBlob) {
        const VkImageCreateInfo ci = linear_image(video ? VK_FORMAT_R8G8B8A8_UNORM : format, d.width, d.height);
        VkImage image = VK_NULL_HANDLE;
        if (next("vkCreateImage", device, &ci, nullptr, &image) == VK_SUCCESS) {
            VkMemoryRequirements need{};
            next("vkGetImageMemoryRequirements", device, image, &need);
            out->allocationSize = std::max<VkDeviceSize>(need.size, 1);
            next("vkDestroyImage", device, image, nullptr);
        }
    }
    VkFormatProperties features{};
    next("vkGetPhysicalDeviceFormatProperties", to<VkPhysicalDevice>(vulkan_physical_device(a[0])), video ? VK_FORMAT_R8G8B8A8_UNORM : format, &features);
    // Drawn or sampled; pictures of video have their colours' positions between the pixels.
    VkFormatFeatureFlags all = features.optimalTilingFeatures | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (video)
        all = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
              VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT | VK_FORMAT_FEATURE_COSITED_CHROMA_SAMPLES_BIT |
              VK_FORMAT_FEATURE_SAMPLED_IMAGE_YCBCR_CONVERSION_LINEAR_FILTER_BIT;
    const auto fill = [&](auto* f) {
        f->format = format;
        f->externalFormat = video ? kVideoFormat : static_cast<uint64_t>(format);
        f->formatFeatures = all;
        f->samplerYcbcrConversionComponents = {};
        f->suggestedYcbcrModel = video ? (d.height >= 720 ? VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709 : VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601)
                                       : VK_SAMPLER_YCBCR_MODEL_CONVERSION_RGB_IDENTITY;
        f->suggestedYcbcrRange = video ? VK_SAMPLER_YCBCR_RANGE_ITU_NARROW : VK_SAMPLER_YCBCR_RANGE_ITU_FULL;
        f->suggestedXChromaOffset = f->suggestedYChromaOffset = VK_CHROMA_LOCATION_MIDPOINT;
    };
    if (auto* f = find<VkAndroidHardwareBufferFormatPropertiesANDROID>(out->pNext, VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID)) fill(f);
    if (auto* f = find<VkAndroidHardwareBufferFormatProperties2ANDROID>(out->pNext, VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_2_ANDROID)) fill(f);
    return code(VK_SUCCESS);
}

uint64_t GetMemoryAndroidHardwareBuffer(const uint64_t* a) {
    const auto* info = to<const VkMemoryGetAndroidHardwareBufferInfoANDROID*>(a[1]);
    std::shared_lock<std::shared_mutex> held(g_lock);
    const auto it = g_memory.find(info->memory);
    if (it == g_memory.end()) {
        LOGW("vulkan", "memory of the app's own as an AHardwareBuffer is not supported");
        return code(VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    it->second.buffer->acquire();
    *to<uint64_t*>(a[2]) = reinterpret_cast<uint64_t>(it->second.buffer);
    return code(VK_SUCCESS);
}

// --- images -----------------------------------------------------------------------------------

uint64_t CreateImage(const uint64_t* a) {
    const auto* info = to<const VkImageCreateInfo*>(a[1]);
    auto* external = find<VkExternalMemoryImageCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
    auto* format = find<VkExternalFormatANDROID>(info->pNext, VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID);
    if (!format && !(external && external->handleTypes & kBuffer)) return code(next("vkCreateImage", a[0], a[1], a[2], a[3]));
    VkImageCreateInfo ci = *info;
    const Without no_external(&ci.pNext, external), no_format(&ci.pNext, format);
    if (ci.format == VK_FORMAT_UNDEFINED) ci.format = format && format->externalFormat != kVideoFormat ? static_cast<VkFormat>(format->externalFormat) : VK_FORMAT_R8G8B8A8_UNORM;
    VkImageFormatProperties limits{};
    const bool linear = next("vkGetPhysicalDeviceImageFormatProperties", to<VkPhysicalDevice>(vulkan_physical_device(a[0])), ci.format, ci.imageType, VK_IMAGE_TILING_LINEAR,
                             ci.usage, ci.flags, &limits) == VK_SUCCESS &&
                        limits.maxExtent.width >= ci.extent.width && limits.maxExtent.height >= ci.extent.height && limits.maxArrayLayers >= ci.arrayLayers &&
                        limits.maxMipLevels >= ci.mipLevels && limits.sampleCounts & ci.samples;
    if (linear) {
        ci.tiling = VK_IMAGE_TILING_LINEAR;
        ci.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    } else {
        LOGW("vulkan", "an image of an AHardwareBuffer (format %d, usage 0x%x, %u layers) does not share its pixels", ci.format, ci.usage, ci.arrayLayers);
    }
    const VkResult r = next("vkCreateImage", a[0], &ci, a[2], a[3]);
    if (r == VK_SUCCESS) {
        std::unique_lock<std::shared_mutex> held(g_lock);
        g_images[*to<VkImage*>(a[3])] = {ci.format, ci.extent.height, linear};
        g_used = true;
    }
    return code(r);
}

uint64_t DestroyImage(const uint64_t* a) {
    if (g_used) {
        std::unique_lock<std::shared_mutex> held(g_lock);
        g_images.erase(to<VkImage>(a[1]));
    }
    next("vkDestroyImage", a[0], a[1], a[2]);
    return 0;
}

uint64_t CreateImageView(const uint64_t* a) {
    const auto* info = to<const VkImageViewCreateInfo*>(a[1]);
    Image image;
    if (!find_image(info->image, &image)) return code(next("vkCreateImageView", a[0], a[1], a[2], a[3]));
    VkImageViewCreateInfo ci = *info;
    const auto* conversion = find<VkSamplerYcbcrConversionInfo>(ci.pNext, VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO);
    const Without none(&ci.pNext, conversion);
    if (ci.format == VK_FORMAT_UNDEFINED) ci.format = image.format;
    return code(next("vkCreateImageView", a[0], &ci, a[2], a[3]));
}

// --- the conversion of external formats ----------------------------------------------------------

uint64_t create_conversion(const uint64_t* a, const char* name) {
    const auto* info = to<const VkSamplerYcbcrConversionCreateInfo*>(a[1]);
    const auto* external = find<VkExternalFormatANDROID>(info->pNext, VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID);
    if (!external) return code(next(name, a[0], a[1], a[2], a[3]));
    if (!external->externalFormat) {
        VkSamplerYcbcrConversionCreateInfo ci = *info;
        const Without none(&ci.pNext, external);
        return code(next(name, a[0], &ci, a[2], a[3]));
    }
    static std::atomic<uint64_t> last{0x0a0c0000};
    const auto made = to<VkSamplerYcbcrConversion>(++last);
    std::unique_lock<std::shared_mutex> held(g_lock);
    g_conversions.insert(made);
    g_used = true;
    *to<VkSamplerYcbcrConversion*>(a[3]) = made;
    return code(VK_SUCCESS);
}
uint64_t CreateConversion(const uint64_t* a) { return create_conversion(a, "vkCreateSamplerYcbcrConversion"); }
uint64_t CreateConversionKHR(const uint64_t* a) { return create_conversion(a, "vkCreateSamplerYcbcrConversionKHR"); }

uint64_t destroy_conversion(const uint64_t* a, const char* name) {
    {
        std::unique_lock<std::shared_mutex> held(g_lock);
        if (g_conversions.erase(to<VkSamplerYcbcrConversion>(a[1]))) return 0;
    }
    next(name, a[0], a[1], a[2]);
    return 0;
}
uint64_t DestroyConversion(const uint64_t* a) { return destroy_conversion(a, "vkDestroySamplerYcbcrConversion"); }
uint64_t DestroyConversionKHR(const uint64_t* a) { return destroy_conversion(a, "vkDestroySamplerYcbcrConversionKHR"); }

uint64_t CreateSampler(const uint64_t* a) {
    const auto* info = to<const VkSamplerCreateInfo*>(a[1]);
    const auto* conversion = g_used ? find<VkSamplerYcbcrConversionInfo>(info->pNext, VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO) : nullptr;
    if (conversion) {
        std::shared_lock<std::shared_mutex> held(g_lock);
        if (!g_conversions.count(conversion->conversion)) conversion = nullptr;
    }
    if (!conversion) return code(next("vkCreateSampler", a[0], a[1], a[2], a[3]));
    VkSamplerCreateInfo ci = *info;
    const Without none(&ci.pNext, conversion);
    return code(next("vkCreateSampler", a[0], &ci, a[2], a[3]));
}

// --- memory -----------------------------------------------------------------------------------------

uint64_t AllocateMemory(const uint64_t* a) {
    const auto* info = to<const VkMemoryAllocateInfo*>(a[1]);
    const auto* import = find<VkImportAndroidHardwareBufferInfoANDROID>(info->pNext, VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID);
    if (!import) {
        // Without the kind of handle it is ordinary memory (see GetMemoryAndroidHardwareBuffer).
        const auto* exported = find<VkExportMemoryAllocateInfo>(info->pNext, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO);
        if (!exported || !(exported->handleTypes & kBuffer)) return code(next("vkAllocateMemory", a[0], a[1], a[2], a[3]));
        VkMemoryAllocateInfo ci = *info;
        const Without none(&ci.pNext, exported);
        return code(next("vkAllocateMemory", a[0], &ci, a[2], a[3]));
    }
    auto* buffer = HardwareBufferHle::at(reinterpret_cast<uint64_t>(import->buffer));
    if (!buffer) return code(VK_ERROR_INVALID_EXTERNAL_HANDLE_KHR);
    VkMemoryAllocateInfo ci = *info;
    const Without none(&ci.pNext, import);
    const auto* dedicated = find<VkMemoryDedicatedAllocateInfo>(ci.pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
    VkMemoryRequirements need{ci.allocationSize, 1, ~0u};
    Image image{VK_FORMAT_UNDEFINED, 0, true};
    if (dedicated && dedicated->image) {
        next("vkGetImageMemoryRequirements", a[0], dedicated->image, &need);
        find_image(dedicated->image, &image);
    } else if (dedicated && dedicated->buffer) {
        next("vkGetBufferMemoryRequirements", a[0], dedicated->buffer, &need);
    }
    ci.allocationSize = std::max(need.size, ci.allocationSize);
    VkPhysicalDeviceMemoryProperties memory{};
    next("vkGetPhysicalDeviceMemoryProperties", to<VkPhysicalDevice>(vulkan_physical_device(a[0])), &memory);
    constexpr VkMemoryPropertyFlags kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, kLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkResult r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    for (const VkMemoryPropertyFlags flags : {image.linear ? kSeen | kLocal : kLocal, image.linear ? kSeen : 0u})
        for (uint32_t i = 0; r != VK_SUCCESS && i < memory.memoryTypeCount; ++i) {
            if (!(need.memoryTypeBits & 1u << i) || (memory.memoryTypes[i].propertyFlags & flags) != flags) continue;
            ci.memoryTypeIndex = i;
            r = next("vkAllocateMemory", a[0], &ci, a[2], a[3]);
        }
    if (r != VK_SUCCESS) {
        LOGW("vulkan", "no memory for an AHardwareBuffer (%d)", r);
        return code(r);
    }
    const VkDeviceMemory made = *to<VkDeviceMemory*>(a[3]);
    Memory record{buffer, to<VkDevice>(a[0])};
    void* mapped = nullptr;
    if (image.linear && next("vkMapMemory", a[0], made, uint64_t{0}, VK_WHOLE_SIZE, 0u, &mapped) == VK_SUCCESS) record.mapped = static_cast<uint8_t*>(mapped);
    buffer->acquire_import();
    if (record.mapped && buffer->desc().format == kFormatBlob)
        record.mirrors.push_back(buffer->add_mirror([out = record.mapped](HardwareBufferHle& b) { std::memcpy(out, b.stored(), b.desc().width); }));
    std::unique_lock<std::shared_mutex> held(g_lock);
    g_memory[made] = std::move(record);
    g_used = true;
    return code(r);
}

uint64_t FreeMemory(const uint64_t* a) {
    if (g_used) {
        Memory gone{};
        {
            std::unique_lock<std::shared_mutex> held(g_lock);
            const auto it = g_memory.find(to<VkDeviceMemory>(a[1]));
            if (it != g_memory.end()) {
                gone = std::move(it->second);
                g_memory.erase(it);
            }
        }
        if (gone.buffer) {
            for (const int64_t m : gone.mirrors) gone.buffer->remove_mirror(m);
            if (gone.mapped) next("vkUnmapMemory", a[0], a[1]);
            gone.buffer->release_import();
        }
    }
    next("vkFreeMemory", a[0], a[1], a[2]);
    return 0;
}

void bound(uint64_t device, VkImage handle, VkDeviceMemory memory, VkDeviceSize offset) {
    Image image;
    if (!find_image(handle, &image) || !image.linear) return;
    const VkImageSubresource part{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout layout{};
    next("vkGetImageSubresourceLayout", device, handle, &part, &layout);
    std::unique_lock<std::shared_mutex> held(g_lock);
    const auto it = g_memory.find(memory);
    if (it == g_memory.end() || !it->second.mapped) return;
    it->second.mirrors.push_back(it->second.buffer->add_mirror(
        [out = it->second.mapped + offset + layout.offset, pitch = static_cast<size_t>(layout.rowPitch), height = image.height](HardwareBufferHle& b) { copy_pixels(b, out, pitch, height); }));
}
uint64_t BindImageMemory(const uint64_t* a) {
    const VkResult r = next("vkBindImageMemory", a[0], a[1], a[2], a[3]);
    if (r == VK_SUCCESS && g_used) bound(a[0], to<VkImage>(a[1]), to<VkDeviceMemory>(a[2]), a[3]);
    return code(r);
}
uint64_t bind2(const uint64_t* a, const char* name) {
    const VkResult r = next(name, a[0], a[1], a[2]);
    if (r == VK_SUCCESS && g_used)
        for (uint32_t i = 0; i < static_cast<uint32_t>(a[1]); ++i) {
            const VkBindImageMemoryInfo& b = to<const VkBindImageMemoryInfo*>(a[2])[i];
            bound(a[0], b.image, b.memory, b.memoryOffset);
        }
    return code(r);
}
uint64_t BindImageMemory2(const uint64_t* a) { return bind2(a, "vkBindImageMemory2"); }
uint64_t BindImageMemory2KHR(const uint64_t* a) { return bind2(a, "vkBindImageMemory2KHR"); }

// --- barriers: there is no other owner of the images, and what the CPU wrote stays ------------------

bool foreign(uint32_t family) { return family == VK_QUEUE_FAMILY_FOREIGN_EXT || family == VK_QUEUE_FAMILY_EXTERNAL; }

template <class B>
bool adjust(uint32_t count, const B* barriers, std::vector<B>* out) {
    bool changed = false;
    out->assign(barriers, barriers + count);
    for (B& b : *out) {
        Image image;
        const bool ours = find_image(b.image, &image);
        if (foreign(b.srcQueueFamilyIndex) || foreign(b.dstQueueFamilyIndex)) {
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            changed = true;
        }
        if (ours && image.linear && b.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
            b.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
            changed = true;
        }
    }
    return changed;
}
uint64_t CmdPipelineBarrier(const uint64_t* a) {
    static const auto id = static_cast<uint32_t>(vulkan_command_id("vkCmdPipelineBarrier"));
    std::vector<VkImageMemoryBarrier> images;
    if (!g_used || !a[8] || !adjust(static_cast<uint32_t>(a[8]), to<const VkImageMemoryBarrier*>(a[9]), &images)) return vulkan_call(id, a);
    uint64_t b[10];
    std::copy(a, a + 10, b);
    b[9] = slot(images.data());
    return vulkan_call(id, b);
}
uint64_t barrier2(const uint64_t* a, uint32_t id) {
    std::vector<VkImageMemoryBarrier2> images;
    const auto* info = to<const VkDependencyInfo*>(a[1]);
    if (!g_used || !info->imageMemoryBarrierCount || !adjust(info->imageMemoryBarrierCount, info->pImageMemoryBarriers, &images)) return vulkan_call(id, a);
    VkDependencyInfo changed = *info;
    changed.pImageMemoryBarriers = images.data();
    const uint64_t b[] = {a[0], slot(&changed)};
    return vulkan_call(id, b);
}
uint64_t CmdPipelineBarrier2(const uint64_t* a) {
    static const auto id = static_cast<uint32_t>(vulkan_command_id("vkCmdPipelineBarrier2"));
    return barrier2(a, id);
}
uint64_t CmdPipelineBarrier2KHR(const uint64_t* a) {
    static const auto id = static_cast<uint32_t>(vulkan_command_id("vkCmdPipelineBarrier2KHR"));
    return barrier2(a, id);
}

// --- what a device can do ------------------------------------------------------------------------------

uint64_t image_format(const uint64_t* a, const char* name) {
    const auto* info = to<const VkPhysicalDeviceImageFormatInfo2*>(a[1]);
    auto* out = to<VkImageFormatProperties2*>(a[2]);
    const auto* external = find<VkPhysicalDeviceExternalImageFormatInfo>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);
    if (!external || external->handleType != static_cast<VkExternalMemoryHandleTypeFlagBits>(kBuffer)) return code(next(name, a[0], a[1], a[2]));
    VkPhysicalDeviceImageFormatInfo2 query = *info;
    const Without none(&query.pNext, external);
    auto* properties = find<VkExternalImageFormatProperties>(out->pNext, VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES);
    auto* usage = find<VkAndroidHardwareBufferUsageANDROID>(out->pNext, VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_USAGE_ANDROID);
    VkResult r;
    {
        const auto head = const_cast<const void**>(static_cast<void* const*>(&out->pNext));
        const Without one(head, properties), two(head, usage);
        r = next(name, a[0], &query, out);
    }
    if (properties)
        properties->externalMemoryProperties = {VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT, 0, kBuffer};
    if (usage) usage->androidHardwareBufferUsage = 0x100;  // AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE
    return code(r);
}
uint64_t GetPhysicalDeviceImageFormatProperties2(const uint64_t* a) { return image_format(a, "vkGetPhysicalDeviceImageFormatProperties2"); }
uint64_t GetPhysicalDeviceImageFormatProperties2KHR(const uint64_t* a) { return image_format(a, "vkGetPhysicalDeviceImageFormatProperties2KHR"); }

uint64_t external_buffer(const uint64_t* a, const char* name) {
    const auto* info = to<const VkPhysicalDeviceExternalBufferInfo*>(a[1]);
    if (info->handleType != static_cast<VkExternalMemoryHandleTypeFlagBits>(kBuffer)) {
        next(name, a[0], a[1], a[2]);
        return 0;
    }
    to<VkExternalBufferProperties*>(a[2])->externalMemoryProperties = {VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT, 0, kBuffer};
    return 0;
}
uint64_t GetPhysicalDeviceExternalBufferProperties(const uint64_t* a) { return external_buffer(a, "vkGetPhysicalDeviceExternalBufferProperties"); }
uint64_t GetPhysicalDeviceExternalBufferPropertiesKHR(const uint64_t* a) { return external_buffer(a, "vkGetPhysicalDeviceExternalBufferPropertiesKHR"); }

uint64_t CreateBuffer(const uint64_t* a) {
    const auto* info = to<const VkBufferCreateInfo*>(a[1]);
    const auto* external = find<VkExternalMemoryBufferCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO);
    if (!external || !(external->handleTypes & kBuffer)) return code(next("vkCreateBuffer", a[0], a[1], a[2], a[3]));
    VkBufferCreateInfo ci = *info;
    const Without none(&ci.pNext, external);
    return code(next("vkCreateBuffer", a[0], &ci, a[2], a[3]));
}

}  // namespace

void offer_hardware_buffers_in_vulkan() {
    emulate_vulkan_device_extension(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_SPEC_VERSION);
    emulate_vulkan_device_extension(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_SPEC_VERSION);
}

VulkanHook hardware_buffer_hook(const char* command) {
    static const std::map<std::string_view, VulkanHook> hooks = {
        {"vkGetAndroidHardwareBufferPropertiesANDROID", GetAndroidHardwareBufferProperties},
        {"vkGetMemoryAndroidHardwareBufferANDROID", GetMemoryAndroidHardwareBuffer},
        {"vkCreateImage", CreateImage},
        {"vkDestroyImage", DestroyImage},
        {"vkCreateImageView", CreateImageView},
        {"vkCreateBuffer", CreateBuffer},
        {"vkCreateSamplerYcbcrConversion", CreateConversion},
        {"vkCreateSamplerYcbcrConversionKHR", CreateConversionKHR},
        {"vkDestroySamplerYcbcrConversion", DestroyConversion},
        {"vkDestroySamplerYcbcrConversionKHR", DestroyConversionKHR},
        {"vkCreateSampler", CreateSampler},
        {"vkAllocateMemory", AllocateMemory},
        {"vkFreeMemory", FreeMemory},
        {"vkBindImageMemory", BindImageMemory},
        {"vkBindImageMemory2", BindImageMemory2},
        {"vkBindImageMemory2KHR", BindImageMemory2KHR},
        {"vkCmdPipelineBarrier", CmdPipelineBarrier},
        {"vkCmdPipelineBarrier2", CmdPipelineBarrier2},
        {"vkCmdPipelineBarrier2KHR", CmdPipelineBarrier2KHR},
        {"vkGetPhysicalDeviceImageFormatProperties2", GetPhysicalDeviceImageFormatProperties2},
        {"vkGetPhysicalDeviceImageFormatProperties2KHR", GetPhysicalDeviceImageFormatProperties2KHR},
        {"vkGetPhysicalDeviceExternalBufferProperties", GetPhysicalDeviceExternalBufferProperties},
        {"vkGetPhysicalDeviceExternalBufferPropertiesKHR", GetPhysicalDeviceExternalBufferPropertiesKHR},
    };
    const auto it = hooks.find(command);
    return it == hooks.end() ? nullptr : it->second;
}

}  // namespace axrb::hle
