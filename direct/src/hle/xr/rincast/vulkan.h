#pragma once
// The application's Vulkan device as this runtime uses it: the functions it
// calls, found through the application's own vkGetInstanceProcAddr (on macOS
// that is MoltenVK's or the Vulkan loader's), and memory.

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES 1
#endif
#include <vulkan/vulkan.h>

#include <cstdint>
#include <initializer_list>

namespace axrb::hle::rincast {

#define RINCAST_VK_INSTANCE_FUNCTIONS(X) \
    X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceFormatProperties) X(GetDeviceProcAddr)
#define RINCAST_VK_DEVICE_FUNCTIONS(X)                                                                                                   \
    X(GetDeviceQueue) X(QueueSubmit) X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory)                      \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(AllocateMemory) X(FreeMemory) X(MapMemory)      \
    X(CreateImageView) X(DestroyImageView) X(CreateSampler) X(DestroySampler) X(CreateShaderModule) X(DestroyShaderModule)                \
    X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) X(CreatePipelineLayout) X(DestroyPipelineLayout)  \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreateDescriptorPool)      \
    X(DestroyDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateFence) X(DestroyFence)      \
    X(ResetFences) X(WaitForFences) X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer)            \
    X(EndCommandBuffer) X(CmdPipelineBarrier) X(CmdCopyImage) X(CmdCopyImageToBuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass)           \
    X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdSetViewport) X(CmdSetScissor) X(CmdDraw)

struct Vulkan {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
#define X(name) PFN_vk##name name = nullptr;
    RINCAST_VK_INSTANCE_FUNCTIONS(X)
    RINCAST_VK_DEVICE_FUNCTIONS(X)
#undef X

    // `instance` to `family` are set. False: not a device this runtime can use.
    bool load(PFN_vkGetInstanceProcAddr gipa, uint32_t queue_index) {
        if (!gipa || !instance || !physical || !device) return false;
#define X(name) \
    if (!(name = reinterpret_cast<PFN_vk##name>(gipa(instance, "vk" #name)))) return false;
        RINCAST_VK_INSTANCE_FUNCTIONS(X)
#undef X
#define X(name) \
    if (!(name = reinterpret_cast<PFN_vk##name>(GetDeviceProcAddr(device, "vk" #name)))) return false;
        RINCAST_VK_DEVICE_FUNCTIONS(X)
#undef X
        GetPhysicalDeviceProperties(physical, &properties);
        GetPhysicalDeviceMemoryProperties(physical, &memory);
        GetDeviceQueue(device, family, queue_index, &queue);
        return queue != VK_NULL_HANDLE;
    }

    VkDeviceMemory allocate(const VkMemoryRequirements& need, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) const {
        for (const VkMemoryPropertyFlags flags : {required | preferred, required})
            for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
                if (!(need.memoryTypeBits & 1u << i) || (memory.memoryTypes[i].propertyFlags & flags) != flags) continue;
                const VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, i};
                VkDeviceMemory out = VK_NULL_HANDLE;
                if (AllocateMemory(device, &info, nullptr, &out) == VK_SUCCESS) return out;
            }
        return VK_NULL_HANDLE;
    }

    bool create_image(const VkImageCreateInfo& info, VkImage* image, VkDeviceMemory* backing) const {
        *image = VK_NULL_HANDLE;
        *backing = VK_NULL_HANDLE;
        if (CreateImage(device, &info, nullptr, image) != VK_SUCCESS) {
            *image = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements need;
        GetImageMemoryRequirements(device, *image, &need);
        *backing = allocate(need, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (*backing && BindImageMemory(device, *image, *backing, 0) == VK_SUCCESS) return true;
        DestroyImage(device, *image, nullptr);
        if (*backing) FreeMemory(device, *backing, nullptr);
        *image = VK_NULL_HANDLE;
        *backing = VK_NULL_HANDLE;
        return false;
    }
};

}  // namespace axrb::hle::rincast
