#pragma once
// Images that ANGLE and the Vulkan device of the host's session both know
// (gles_session.h). Where ANGLE draws with Vulkan it is the same device
// (gles_share_vulkan.cpp); where it draws with Metal, a device of MoltenVK's is
// made for the session, whose images are Metal textures (gles_share_metal.cpp).

#include "graphics_vulkan.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace axrb::hle::xrlayers {

// What the host's runtime wants of a Vulkan device (XR_KHR_vulkan_enable).
struct VulkanWishes {
    std::string instance_extensions, device_extensions;  // separated by spaces
    std::function<VkPhysicalDevice(VkInstance)> physical;
};

class GlesShare {
public:
    struct Part {
        VkImage image = VK_NULL_HANDLE;
        uint32_t name = 0;  // the texture on it
    };

    // `display` is the EGLDisplay. `binding` is what the host's session is to
    // be made with (without next). Null if there is no way to share.
    static std::unique_ptr<GlesShare> make(uint64_t display, const VulkanWishes& wishes, XrGraphicsBindingVulkanKHR* binding);
    virtual ~GlesShare() = default;

    virtual VulkanDevice& device() = 0;
    // An image as `info` says and an EGLImage of it; no image: failed.
    virtual VkImage create(const VkImageCreateInfo& info, uint64_t* egl) = 0;
    virtual void destroy(VkImage image) = 0;
    // The app is about to draw to these. A context is current for this and the next.
    virtual void acquire(const std::vector<Part>& parts) = 0;
    // What the app has drawn, one part for each layer of `to`; `flip`: upside down.
    virtual bool copy(const std::vector<Part>& parts, const Image& to, bool flip) = 0;
};

}  // namespace axrb::hle::xrlayers
