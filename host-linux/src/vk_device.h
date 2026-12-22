#pragma once

#include "xr_common.h"

#include <string>
#include <vector>

namespace axrb::linux_host {

// The Vulkan instance/device the OpenXR runtime asks for, created through
// XR_KHR_vulkan_enable2 (preferred) or XR_KHR_vulkan_enable, plus one
// command buffer and fence for the frame loop's swapchain uploads.
class VulkanContext {
public:
    enum class Binding { None, Enable2, Enable1 };

    ~VulkanContext() { destroy(); }

    bool create(XrInstance instance, XrSystemId system, PFN_xrGetInstanceProcAddr getProcAddr, Binding binding);
    void destroy();

    // Waits for the previous upload submission (staging buffers become writable).
    bool wait_idle_upload();
    VkCommandBuffer begin_upload();
    bool submit_upload(); // Ends and submits the command buffer begun by begin_upload.
    bool wait_upload();   // Blocks until the last submission completes.

    uint32_t memory_type(uint32_t typeBits, VkMemoryPropertyFlags properties) const;

    XrGraphicsBindingVulkanKHR graphics_binding() const;

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    std::string deviceName;

private:
    bool create_command_objects();
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    bool fencePending_ = false;
    bool recording_ = false;
};

// A persistently mapped, host-coherent transfer source.
struct StagingBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;

    bool ensure(const VulkanContext& context, VkDeviceSize bytes, VkBufferUsageFlags usage);
    void destroy(const VulkanContext& context);
};

} // namespace axrb::linux_host
