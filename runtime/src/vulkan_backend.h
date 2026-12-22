#pragma once
#if defined(__ANDROID__)
#include "openxr_dispatch/openxr_minimal.h"
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <android/hardware_buffer.h>
#include <array>
#include <vector>
#include <map>
#include "windows_gpu_frame.h"
#include "frame_publisher.h"
#include <memory>

struct XrGraphicsBindingVulkanKHR {
    XrStructureType type; const void* next;
    VkInstance instance; VkPhysicalDevice physicalDevice; VkDevice device;
    uint32_t queueFamilyIndex; uint32_t queueIndex;
};
struct XrVulkanInstanceCreateInfoKHR {
    XrStructureType type; const void* next; XrSystemId systemId; XrFlags64 createFlags;
    PFN_vkGetInstanceProcAddr pfnGetInstanceProcAddr;
    const VkInstanceCreateInfo* vulkanCreateInfo; const VkAllocationCallbacks* vulkanAllocator;
};
struct XrVulkanDeviceCreateInfoKHR {
    XrStructureType type; const void* next; XrSystemId systemId; XrFlags64 createFlags;
    PFN_vkGetInstanceProcAddr pfnGetInstanceProcAddr; VkPhysicalDevice vulkanPhysicalDevice;
    const VkDeviceCreateInfo* vulkanCreateInfo; const VkAllocationCallbacks* vulkanAllocator;
};
struct XrVulkanGraphicsDeviceGetInfoKHR {
    XrStructureType type; const void* next; XrSystemId systemId; VkInstance vulkanInstance;
};
namespace axrb::runtime {
struct VulkanSwapchain {
    std::array<VkImage, 3> images{};
    std::array<VkDeviceMemory, 3> memory{};
    // One 2D image per array layer instead of a layered image (OpenGL ES on
    // ANGLE: an imported Vulkan image is a GL texture of one layer).
    bool perLayer = false;
    std::array<std::array<VkImage, 4>, 3> layerImages{};
    std::array<std::array<VkDeviceMemory, 4>, 3> layerMemory{};
    // The layout each image (layer) is in between frames: color attachment,
    // or what ANGLE left it in when the application released it.
    mutable std::array<std::array<VkImageLayout, 4>, 3> layouts{};
    // OpenGL ES content: row 0 is the bottom row of the image.
    bool bottomUp = false;
    VkImageCreateInfo createInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkImage image(uint32_t index, uint32_t layer) const { return perLayer ? layerImages[index][layer] : images[index]; }
    uint32_t base_layer(uint32_t layer) const { return perLayer ? 0 : layer; }
    uint32_t barrier_layers() const { return perLayer ? 1 : layers; }
    VkImageLayout& layout(uint32_t index, uint32_t layer) const { return layouts[index][perLayer ? layer : 0]; }
    VkImage surfaceImage = VK_NULL_HANDLE;
    VkDeviceMemory surfaceMemory = VK_NULL_HANDLE;
    // CPU-produced surface frames (no Android hardware buffers): RGBA staging.
    VkBuffer surfaceBuffer = VK_NULL_HANDLE;
    VkDeviceMemory surfaceBufferMemory = VK_NULL_HANDLE;
    void* surfaceMapped = nullptr;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t layers = 0;
};
struct VulkanExportRequest {
    const VulkanSwapchain* swapchains[2]{};
    uint32_t indices[2]{};
    XrSwapchainSubImage subimages[2]{};
    uint32_t width = 0, height = 0;
    bool verticalFlip[2]{};
    bool mono() const {
        const auto& a = subimages[0]; const auto& b = subimages[1];
        return swapchains[0] == swapchains[1] && indices[0] == indices[1] &&
            a.imageArrayIndex == b.imageArrayIndex && verticalFlip[0] == verticalFlip[1] &&
            a.imageRect.offset.x == b.imageRect.offset.x && a.imageRect.offset.y == b.imageRect.offset.y &&
            a.imageRect.extent.width == b.imageRect.extent.width && a.imageRect.extent.height == b.imageRect.extent.height;
    }
};
class VulkanBackend {
public:
    const axrb::protocol::WindowsGpuMarker& gpu_marker() const { return gpuMarker_; }
    bool release_batch();
    bool gpu_export_enabled() const { return gpuExportEnabled_; }
    bool export_batch(const std::vector<VulkanExportRequest>& requests, std::vector<axrb::protocol::WindowsGpuFrame>& frames, bool defer = false);
    bool complete_batch(std::vector<axrb::protocol::WindowsGpuFrame>& frames);
    bool complete_export();
    bool complete_readback(uint32_t width, uint32_t height, std::vector<uint8_t> rgba[2]);
    bool publish(std::function<bool()> work) {
        if (!publisher_) publisher_ = std::make_unique<FramePublisher>();
        return publisher_->submit(std::move(work));
    }
    bool drain_publication() {
        if (!publisher_ || publisher_->drain()) return true;
        gpuExportEnabled_ = false;
        batchFailed_ = true;
        return false;
    }
    void acknowledge_batch(bool success) { if (success) batchInFlight_ = false; else batchFailed_ = true; }
    void disable_gpu_export() { gpuExportEnabled_ = false; }
    uint64_t scratch_allocation_count() const { return scratchAllocations_; }
    bool active() const { return device_ != VK_NULL_HANDLE; }
    static VkPhysicalDevice choose_device(VkInstance instance);
    bool initialize(const XrGraphicsBindingVulkanKHR& binding);
    // The queue is shared with another user (ANGLE), who serializes access.
    void set_queue_lock(void (*lock)(void*), void (*unlock)(void*), void* context) {
        lockQueue_ = lock; unlockQueue_ = unlock; queueLockContext_ = context;
    }
    // Swapchain images for OpenGL ES (perLayer: one image per layer).
    XrResult create_for_gles(VulkanSwapchain& sc, const XrSwapchainCreateInfo& info, VkFormat format, bool perLayer);
    void shutdown();
    std::vector<int64_t> formats() const;
    XrResult create(VulkanSwapchain& sc, const XrSwapchainCreateInfo& info);
    void destroy(VulkanSwapchain& sc);
    bool import_surface(VulkanSwapchain& sc, AHardwareBuffer* buffer, uint32_t width, uint32_t height);
    bool copy_surface(VulkanSwapchain& sc, uint32_t width, uint32_t height);
    bool create_surface_upload(VulkanSwapchain& sc, uint32_t width, uint32_t height);
    bool readback(const VulkanSwapchain* const swapchains[2], const uint32_t indices[2],
                  const XrSwapchainSubImage* const subimages[2], uint32_t width, uint32_t height, std::vector<uint8_t> rgba[2], const bool* verticalFlip = nullptr, bool defer = false);
private:
    bool ensure_buffer(VkDeviceSize bytes);
    bool ensure_scratch(VkFormat format, uint32_t eye, uint32_t width, uint32_t height);
    std::vector<axrb::protocol::WindowsGpuMarker> batchSlots_;
    bool batchInFlight_ = false, batchFailed_ = false;
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags);
    bool allocate_image(VkImage& image, VkDeviceMemory& memory, VkFormat format,
                        uint32_t width, uint32_t height, uint32_t layers, VkImageUsageFlags usage, uint32_t mips = 1,
                        VkImageCreateInfo* created = nullptr);
    bool begin();
    bool finish(bool defer = false);
    void wait_queue_idle();
    void (*lockQueue_)(void*) = nullptr;
    void (*unlockQueue_)(void*) = nullptr;
    void* queueLockContext_ = nullptr;
    bool wait_copy();
    std::unique_ptr<FramePublisher> publisher_;
    void barrier(VkImage image, uint32_t layers, VkImageLayout before, VkImageLayout after,
                 VkAccessFlags src, VkAccessFlags dst, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT, uint32_t mips = 1);
    bool gpuExportEnabled_ = false;
    axrb::protocol::WindowsGpuMarker gpuMarker_{};
    uint64_t nextExportSession_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory bufferMemory_ = VK_NULL_HANDLE;
    void* mapped_ = nullptr;
    VkDeviceSize bufferBytes_ = 0;
    struct ScaledImage {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        bool initialized = false;
        uint32_t width = 0, height = 0;
    };
    // Two eyes for each supported output format. Grow only, so alternating
    // scene/panel extents reuse storage without an unbounded size-keyed cache.
    std::array<std::array<ScaledImage, 2>, 2> scaled_{};
    uint64_t scratchAllocations_ = 0;
};
}
#endif
