#pragma once
#if defined(__ANDROID__)
#include "vulkan_backend.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>

namespace axrb::runtime {

// OpenGL ES applications on ANGLE (AXRB Direct): ANGLE renders with Vulkan, so
// the swapchain images are Vulkan images on ANGLE's own device. The
// application draws into them as GL textures, and the frames take the Vulkan
// path (GPU export or Vulkan readback) instead of glReadPixels.
//
// Android's EGL loader hides ANGLE's EGL extensions (EGL_ANGLE_device_vulkan,
// EGL_ANGLE_vulkan_image) and wraps contexts, so they are called through
// ANGLE's own eglGetProcAddress, found in the loaded libEGL_angle.so.
class GlesOnVulkan {
public:
    // With the application's context current: ANGLE's Vulkan device, or false
    // (another GLES driver, or debug.axrb.gles_vulkan=0).
    bool attach(XrGraphicsBindingVulkanKHR& binding);
    void detach();
    bool active() const { return display_ != EGL_NO_DISPLAY; }
    // Textures for the swapchain images created by VulkanBackend::create_for_gles:
    // the Vulkan images themselves (2D), or GL texture arrays that release()
    // copies into the per-layer images.
    bool wrap(VulkanSwapchain& sc, uint32_t count, GLuint textures[3]);
    void unwrap(VulkanSwapchain& sc, uint32_t count, GLuint textures[3]);
    // Hands an image to the application, in the layout it is in.
    void acquire(VulkanSwapchain& sc, uint32_t index);
    // Takes it back after the application's commands for it are submitted.
    void release(VulkanSwapchain& sc, uint32_t index);
    void lock_queue();
    void unlock_queue();

private:
    struct Wrapped {
        void* images[3][4]{};    // EGLImage of each Vulkan image (layer)
        GLuint imported[3][4]{};  // their textures (arrays: copy targets)
        GLuint application[3]{};  // arrays: the texture the application renders into
        bool copy = false;
    };
    Wrapped* find(const VulkanSwapchain& sc);
    EGLDisplay display_ = EGL_NO_DISPLAY;
    void* (*create_image_)(EGLDisplay, EGLContext, unsigned, EGLClientBuffer, const EGLint*) = nullptr;
    unsigned (*destroy_image_)(EGLDisplay, void*) = nullptr;
    void (*lock_)(EGLDisplay) = nullptr;
    void (*unlock_)(EGLDisplay) = nullptr;
    void (*acquire_textures_)(GLuint, const GLuint*, const GLenum*) = nullptr;
    void (*release_textures_)(GLuint, const GLuint*, GLenum*) = nullptr;
    void (*image_target_storage_)(GLenum, void*, const GLint*) = nullptr;
    void (*copy_image_)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint,
                        GLsizei, GLsizei, GLsizei) = nullptr;
    std::vector<std::pair<const VulkanSwapchain*, Wrapped>> wrapped_;
};

extern GlesOnVulkan g_glesVulkan;

// GL internal format of an OpenXR GLES swapchain to the Vulkan format of its
// images; VK_FORMAT_UNDEFINED for formats that stay GL textures (depth).
VkFormat gles_vulkan_format(int64_t glFormat);

}  // namespace axrb::runtime
#endif
