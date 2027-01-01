#pragma once
// Graphics on a Vulkan device, and what OpenGL ES sessions need besides (gles_session.cpp).

#include "graphics.h"

#ifdef _WIN32
#include <windows.h>
#include <unknwn.h>
#ifndef XR_USE_PLATFORM_WIN32
#define XR_USE_PLATFORM_WIN32 1
#endif
#else
#include <time.h>
#ifndef XR_USE_TIMESPEC
#define XR_USE_TIMESPEC 1
#endif
#endif
#ifndef XR_USE_GRAPHICS_API_VULKAN
#define XR_USE_GRAPHICS_API_VULKAN 1
#endif
#include <vulkan/vulkan.h>
#include <openxr/openxr_platform.h>

#include <mutex>

namespace axrb::hle::xrlayers {

class VulkanDevice : public Graphics {
public:
    // An image with memory of its own, in the layout of a colour attachment.
    virtual VkImage create_shared(const VkImageCreateInfo& info) = 0;
    // The bits of all of an image to another whose format has as many, both in
    // the layout given and left in it.
    virtual bool copy_bits(const Image& from, VkImageLayout from_layout, const Image& to, VkImageLayout to_layout) = 0;
    // Every level and layer from one layout to another.
    virtual bool transition(const Image& image, VkImageLayout from, VkImageLayout to) = 0;
    // Like create_shared, in no layout yet: any format and usage.
    virtual VkImage create_plain(const VkImageCreateInfo& info) = 0;
    virtual void destroy_shared(VkImage image) = 0;
    struct Single {
        VkImage image;
        VkImageLayout layout;
        uint32_t layer = 0;
        VkImageLayout after = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    };
    // One layer of each image to the layers of `to`, which ends as a colour
    // attachment. `flip`: upside down. `order`: of the work among that of others.
    struct Order {
        VkSemaphore timeline = VK_NULL_HANDLE;
        uint64_t after = 0;  // it starts when the timeline is there, 0: at once
        uint64_t done = 0;   // where it takes the timeline
    };
    virtual bool copy(const std::vector<Single>& from, const Image& to, bool flip, const Order* order = nullptr) = 0;
};

// `queue_lock`: held while the queue is used; null if it is the calling thread's.
std::unique_ptr<VulkanDevice> vulkan_device(const XrGraphicsBindingVulkanKHR& binding, std::recursive_mutex* queue_lock);

}  // namespace axrb::hle::xrlayers
