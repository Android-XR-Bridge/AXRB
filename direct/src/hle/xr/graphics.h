#pragma once
// What the XR layer draws and copies on the app's own graphics device: the
// pictures of Surface swapchains and the layers the PC's runtime cannot show
// (layers.cpp). graphics_vulkan.h has the implementation.
//
// Everything but staging() is called by one thread at a time, the one that
// ends the frame: OpenXR has the app keep its queue free meanwhile.

#include "layer_shapes.h"

#include <openxr/openxr.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace axrb::hle::xrlayers {

// An image in the state the app releases it in (a colour attachment).
struct Image {
    uint64_t handle = 0;  // VkImage, ID3D11Texture2D*
    int64_t format = 0;
    uint32_t width = 0, height = 0, layers = 1, mips = 1;
};

struct Draw {
    ShaderLayer layer;
    Image image;
};

class Graphics {
public:
    // Memory for a picture's pixels, kept mapped.
    struct Staging {
        virtual ~Staging() = default;
        uint8_t* data = nullptr;
        size_t stride = 0;
        uint32_t width = 0, height = 0;
        uint64_t used = 0;  // the last work that reads it, for done()
    };

    virtual ~Graphics() = default;
    // Null when there is no memory. Any thread.
    virtual std::unique_ptr<Staging> staging(uint32_t width, uint32_t height) = 0;
    // The format of `offered` for 8-bit sRGB pictures (0: none) and whether they are B, G, R, A.
    virtual int64_t picture_format(const std::vector<int64_t>& offered, bool* bgra) const = 0;
    virtual XrResult swapchain_images(PFN_xrEnumerateSwapchainImages enumerate, XrSwapchain swapchain, std::vector<uint64_t>* out) = 0;
    // An image of its own, for uploads and as a layer's. handle 0 on failure.
    virtual Image create_image(uint32_t width, uint32_t height, int64_t format) = 0;
    virtual void destroy_image(const Image& image) = 0;
    virtual bool upload(Staging& from, const Image& to) = 0;
    // Clears an array layer of `to` to a colour and draws the layers on it in order.
    virtual bool draw(const Image& to, uint32_t array_layer, const std::vector<Draw>& layers, const XrColor4f& clear = {0, 0, 0, 0}) = 0;
    virtual bool done(uint64_t work) = 0;
    // Waits for all work and lets go of what is kept for these images.
    virtual void forget(const std::vector<uint64_t>& images) = 0;
};

}  // namespace axrb::hle::xrlayers
