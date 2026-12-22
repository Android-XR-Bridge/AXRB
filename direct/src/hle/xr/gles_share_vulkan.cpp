// OpenGL ES sessions on ANGLE's own Vulkan device, with GL_ANGLE_vulkan_image
// (gles_share.h).

#include "gles_share.h"

#include "../libgles.h"

namespace axrb::hle::xrlayers {

namespace {

#define GL(name, result, ...) static const auto name = reinterpret_cast<result(__stdcall*)(__VA_ARGS__)>(gles_function(#name))

// GL_EXT_semaphore's names of layouts, which GL_ANGLE_vulkan_image uses.
VkImageLayout layout_of(uint32_t gl) {
    switch (gl) {
    case 0x958E: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case 0x958F: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    case 0x9590: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    case 0x9591: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case 0x9592: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case 0x9593: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    default: return VK_IMAGE_LAYOUT_GENERAL;
    }
}

class VulkanShare final : public GlesShare {
public:
    VulkanShare(uint64_t display, std::unique_ptr<VulkanDevice> device) : display_(display), device_(std::move(device)) {}

    VulkanDevice& device() override { return *device_; }

    VkImage create(const VkImageCreateInfo& info, uint64_t* egl) override {
        GL(eglCreateImageKHR, uint64_t, uint64_t, uint64_t, uint32_t, const void*, const int*);
        const VkImage image = device_->create_shared(info);
        if (!image) return image;
        const auto address = reinterpret_cast<uint64_t>(&info);
        const int attributes[] = {0x34D4, static_cast<int>(address >> 32), 0x34D5, static_cast<int>(address), 0x3038};  // EGL_VULKAN_IMAGE_CREATE_INFO_*
        *egl = eglCreateImageKHR(display_, 0, 0x34D3 /* EGL_VULKAN_IMAGE_ANGLE */, &image, attributes);
        return image;
    }
    void destroy(VkImage image) override { device_->destroy_shared(image); }

    void acquire(const std::vector<Part>& parts) override {
        GL(glAcquireTexturesANGLE, void, uint32_t, const uint32_t*, const uint32_t*);
        const uint32_t layout = 0x958E;  // a colour attachment, as create_shared and copy leave them
        for (const Part& p : parts) glAcquireTexturesANGLE(1, &p.name, &layout);
    }

    bool copy(const std::vector<Part>& parts, const Image& to, bool flip) override {
        GL(glReleaseTexturesANGLE, void, uint32_t, const uint32_t*, uint32_t*);
        GL(glFlush, void, void);
        std::vector<VulkanDevice::Single> from;
        for (const Part& p : parts) {
            uint32_t layout = 0;
            glReleaseTexturesANGLE(1, &p.name, &layout);
            from.push_back({p.image, layout_of(layout)});
        }
        glFlush();
        // One queue for both: what is flushed comes before the copies.
        return device_->copy(from, to, flip);
    }

private:
    const uint64_t display_;
    const std::unique_ptr<VulkanDevice> device_;
};

}  // namespace

std::unique_ptr<GlesShare> GlesShare::make(uint64_t display, const VulkanWishes&, XrGraphicsBindingVulkanKHR* binding) {
    AngleVulkan v;
    if (!gles_function("glAcquireTexturesANGLE") || !gles_function("glReleaseTexturesANGLE") || !angle_vulkan(&v)) return nullptr;
    *binding = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding->instance = reinterpret_cast<VkInstance>(v.instance);
    binding->physicalDevice = reinterpret_cast<VkPhysicalDevice>(v.physical);
    binding->device = reinterpret_cast<VkDevice>(v.device);
    binding->queueFamilyIndex = v.family;
    auto device = vulkan_device(*binding, &angle_queue_lock());
    return device ? std::make_unique<VulkanShare>(display, std::move(device)) : nullptr;
}

}  // namespace axrb::hle::xrlayers
