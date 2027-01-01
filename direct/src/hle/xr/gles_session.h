#pragma once
// XR_KHR_opengl_es_enable: OpenGL ES apps on PC runtimes, which only know
// desktop APIs. The app draws with ANGLE, and the host's session is made for a
// Vulkan device that shares images with it (gles_share.h). The app's swapchain
// images are textures on images of their own; a released one is copied upside
// down to the host's image, as OpenGL's origin is the lower left corner and
// Vulkan's the upper.

#include "gles_share.h"
#include "surface_swapchain.h"

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace axrb::hle::xrlayers {

// The platform header has these for Android only.
struct GlesBinding {  // XrGraphicsBindingOpenGLESAndroidKHR
    XrStructureType type;
    const void* next;
    uint64_t display, config, context;
};
struct GlesImage {  // XrSwapchainImageOpenGLESKHR
    XrStructureType type;
    void* next;
    uint32_t image;
};
struct GlesRequirements {  // XrGraphicsRequirementsOpenGLESKHR
    XrStructureType type;
    void* next;
    XrVersion min, max;
};

const GlesBinding* gles_binding(const void* session_next);

// In XrSwapchainCreateInfo's chain, by other libraries of this runtime: the
// images' first row is the upper edge already, nothing is to be turned.
constexpr XrStructureType kFirstRowUp = static_cast<XrStructureType>(0x41585201);

class GlesSession {
public:
    // `binding` is what the host's session is to be made with (without next).
    // Null if ANGLE does not share its images.
    static std::unique_ptr<GlesSession> make(const GlesBinding& app, const VulkanWishes& wishes, XrGraphicsBindingVulkanKHR* binding);
    ~GlesSession();

    void started(const HostXr& xr, XrSession session) { xr_ = xr, session_ = session; }
    // The host's session uses its device: it has to be held until that is gone.
    std::shared_ptr<GlesShare> share() const { return share_; }

    // XrSwapchainCreateInfo::format of OpenGL ES and of Vulkan; 0: none.
    static int64_t to_vulkan(int64_t gl);
    static int64_t to_gl(int64_t vulkan);
    XrResult formats(uint32_t capacity, uint32_t* count, int64_t* out);
    // `info` is the app's; `host` becomes the one of the host's swapchain.
    XrResult create(const XrSwapchainCreateInfo& info, XrSwapchainCreateInfo* host, XrSwapchain* out);
    // False: not one of this session.
    bool images(XrSwapchain swapchain, uint32_t capacity, uint32_t* count, GlesImage* out, XrResult* result);
    void acquired(XrSwapchain swapchain, uint32_t index);
    void releasing(XrSwapchain swapchain);  // before the host's xrReleaseSwapchainImage
    void destroying(XrSwapchain swapchain);
    // The frame for the host: rectangles count from the upper edge there, and
    // depth images are not copied.
    const XrFrameEndInfo* prepare(const XrFrameEndInfo* info);

private:
    // A texture on an image both APIs know.
    struct Shared {
        VkImage image = VK_NULL_HANDLE;
        uint64_t egl = 0;
        uint32_t name = 0;
    };
    // What the app draws to. ANGLE imports images of one layer only: a plain
    // 2D texture is the shared one itself, arrays and cube maps are textures
    // of the app's API alone, whose layers go to a shared one each.
    struct Texture {
        uint32_t name = 0;
        std::vector<Shared> layers;
    };
    struct Chain {
        XrSwapchainCreateInfo info{};
        std::vector<Texture> textures;
        std::vector<uint64_t> images;  // the host's
        std::deque<uint32_t> acquired;
        uint32_t target = 0;
        bool depth = false;
        bool turn = true;  // rows count from the lower edge
    };
    // The session's context is current while there is one.
    class Current;
    bool make_texture(const Chain& chain, Texture* out);
    bool make_shared(const XrSwapchainCreateInfo& info, Shared* out);
    static std::vector<GlesShare::Part> parts_of(const Texture& texture);
    void drop(Chain& chain);
    bool flip(XrSwapchainSubImage* image) const;

    GlesBinding app_{};
    HostXr xr_;
    XrSession session_ = XR_NULL_HANDLE;
    std::shared_ptr<GlesShare> share_;
    std::mutex lock_;
    std::map<XrSwapchain, Chain> chains_;

    XrFrameEndInfo info_{};
    std::vector<const XrCompositionLayerBaseHeader*> layers_;
    std::deque<XrCompositionLayerProjection> projections_;
    std::deque<std::vector<XrCompositionLayerProjectionView>> views_;
    std::deque<XrCompositionLayerQuad> quads_;
    std::deque<XrCompositionLayerCylinderKHR> cylinders_;
    std::deque<XrCompositionLayerEquirectKHR> equirects_;
    std::deque<XrCompositionLayerEquirect2KHR> equirects2_;
};

}  // namespace axrb::hle::xrlayers
