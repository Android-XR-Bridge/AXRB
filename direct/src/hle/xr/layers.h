#pragma once
// Composition layers of a session, between the app's xrEndFrame and the PC
// runtime's: Surface swapchains get their pictures, and layers the runtime
// cannot show (360-degree video on SteamVR, for one) are drawn here into a
// projection layer that takes their place.

#include "surface_swapchain.h"

#include <deque>
#include <map>

namespace axrb::hle::xrlayers {

// What the app may use and the PC's runtime lacks.
struct Missing {
    bool cylinder = false, equirect = false, equirect2 = false, cube = false;
    bool blend = false, colour = false, flip = false;
    bool any() const { return cylinder || equirect || equirect2 || cube || blend || colour || flip; }
};

class SessionLayers {
public:
    SessionLayers(const HostXr& xr, std::unique_ptr<Graphics> graphics, XrInstance instance, XrSystemId system, XrSession session, Missing missing);
    ~SessionLayers();

    XrResult create_surface(const XrSwapchainCreateInfo& info, XrSwapchain* out, jobject* surface);
    // False if `swapchain` is not a Surface's.
    bool destroy_surface(XrSwapchain swapchain);
    bool is_surface(XrSwapchain swapchain);
    bool resize_surface(XrSwapchain swapchain, uint32_t width, uint32_t height);

    // The app's own swapchains: which image of each is the last released one.
    bool tracks() const { return missing_.any(); }
    void created(XrSwapchain swapchain, const XrSwapchainCreateInfo& info);
    void acquired(XrSwapchain swapchain, uint32_t index);
    void released(XrSwapchain swapchain);
    void destroying(XrSwapchain swapchain);

    // `info` itself when the PC's runtime can take it as it is, otherwise a
    // copy, valid until the next call. The app's structures are not written.
    const XrFrameEndInfo* prepare(const XrFrameEndInfo* info);
    // The same with one colour (sRGB) all around, behind everything.
    const XrFrameEndInfo* put_behind(const XrFrameEndInfo* info, const XrColor4f& color);

private:
    struct AppSwapchain {
        XrSwapchainCreateInfo info{};
        std::vector<uint64_t> images;
        std::deque<uint32_t> acquired;
        int64_t last = -1;
        bool drawn = false;
    };
    union Layer {
        XrCompositionLayerBaseHeader base;
        XrCompositionLayerQuad quad;
        XrCompositionLayerCylinderKHR cylinder;
        XrCompositionLayerEquirectKHR equirect;
        XrCompositionLayerEquirect2KHR equirect2;
        XrCompositionLayerCubeKHR cube;
        XrCompositionLayerProjection projection;
    };
    // A projection layer of drawn ones.
    struct Drawn {
        std::unique_ptr<HostSwapchain> swapchain;
        XrCompositionLayerProjection layer{};
        XrCompositionLayerProjectionView views[2]{};
    };

    static bool copy_layer(const XrCompositionLayerBaseHeader& layer, Layer* out);
    static XrSwapchainSubImage* sub_image(Layer& layer);
    bool lacks(XrStructureType type) const;
    SurfaceSwapchain* surface_of(const XrCompositionLayerBaseHeader& layer);
    const XrView* views_in(XrSpace space, XrTime time);
    void add_draws(const XrCompositionLayerBaseHeader& layer, XrTime time);
    void finish_run(XrTime time);
    bool prepare_space();
    bool prepare_target(Drawn& target);
    void show(Drawn& target, const XrView* views, XrExtent2Di size);

    const HostXr xr_;
    const std::unique_ptr<Graphics> graphics_;
    const XrInstance instance_;
    const XrSystemId system_;
    const XrSession session_;
    const Missing missing_;
    int64_t format_ = 0;
    bool bgra_ = false;

    std::mutex lock_;
    std::map<XrSwapchain, std::unique_ptr<SurfaceSwapchain>> surfaces_;
    std::map<XrSwapchain, AppSwapchain> swapchains_;
    XrSpace space_ = XR_NULL_HANDLE;
    XrExtent2Di eye_size_{};

    // The frame being prepared; storage is kept from frame to frame.
    XrFrameEndInfo info_{};
    std::vector<const XrCompositionLayerBaseHeader*> out_;
    std::vector<Layer> copies_;
    std::vector<std::unique_ptr<Drawn>> drawn_;
    size_t runs_ = 0;
    Drawn backdrop_;
    XrFrameEndInfo behind_{};
    std::vector<const XrCompositionLayerBaseHeader*> stack_;
    std::vector<Draw> draws_[2];
    struct Located {
        XrSpace space;
        bool valid;
        XrView views[2];
    };
    std::deque<Located> located_;
    bool warned_ = false;
};

}  // namespace axrb::hle::xrlayers
