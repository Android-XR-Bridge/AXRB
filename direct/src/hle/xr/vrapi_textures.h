#pragma once
// VrApi's texture swapchains. Theirs are plain textures an app draws to in any
// order and may show again and again; OpenXR's images go back and forth with
// the runtime. So the app gets textures of its own, and the one a layer shows
// is copied to an image of an OpenXR swapchain when the frame ends.

#include "gles_session.h"
#include "vrapi_types.h"

#include <jni.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace axrb::hle::vrapi {

struct Chain {
    int32_t type = kTexture2D;
    int64_t format = 0;  // an OpenGL ES or a Vulkan one
    uint32_t width = 0, height = 0, levels = 1, layers = 1;
    bool depth = false;
    std::vector<uint32_t> names;   // OpenGL ES
    std::vector<uint64_t> images;  // Vulkan
    size_t length() const { return std::max(names.size(), images.size()); }

    // A Surface's (vrapi_CreateAndroidSurfaceSwapChain): OpenXR's own.
    XrSwapchain surface = XR_NULL_HANDLE;
    jobject java = nullptr;

    // What the headset gets: one per texture shown in a frame and per
    // direction its rows run in.
    struct Target {
        XrSwapchain handle = XR_NULL_HANDLE;
        bool first_row_up = false;
        int32_t index = -1;  // the texture in it in this frame
        uint64_t frame = 0;
        int64_t format = 0;
        std::vector<uint32_t> names;
        std::vector<uint64_t> images;
    };
    std::vector<Target> targets;
    uint64_t staged = 0;  // Vulkan: see VulkanTextures::copy
    std::vector<uint32_t> owned;  // OpenGL ES: the names that go with the chain
    class Textures* maker = nullptr;
};

struct ShownImage {
    XrSwapchain handle = XR_NULL_HANDLE;
    bool turned = false;       // the copy is upside down: rectangles count from the other edge
    bool layout_flip = false;  // the layer has to turn it
};

class Textures {
public:
    virtual ~Textures() = default;
    // Whether this kind of graphics has the format an ovrTextureFormat names; 0: none.
    virtual int64_t format_of(int32_t format) const = 0;
    virtual std::vector<int64_t> formats() const = 0;
    virtual bool make(Chain& chain, uint32_t count) = 0;
    virtual void drop(Chain& chain) = 0;
    virtual void settle() {}  // waits until nothing uses the app's textures
    // Pixels (R, G, B, A, the first row first) for the chain's first texture.
    virtual bool fill(Chain& chain, const std::vector<uint32_t>& pixels) = 0;

    // During a frame: from begin() to end() the graphics are this object's.
    // `fence`: what the app says its drawing ends with, or 0.
    virtual bool begin(uint64_t fence) = 0;
    virtual void end() = 0;
    // `frame` tells frames apart.
    bool show(Chain& chain, int32_t index, bool first_row_up, uint64_t frame, ShownImage* out);

    void set_session(XrSession session, std::vector<int64_t> offered) { session_ = session, offered_ = std::move(offered); }
    void drop_targets(Chain& chain);

protected:
    bool offers(int64_t format) const;
    virtual bool open(Chain& chain, Chain::Target& target) = 0;
    virtual bool copy(Chain& chain, int32_t index, Chain::Target& target, uint32_t image) = 0;
    bool create_target(const Chain& chain, Chain::Target& target, const void* next);

    XrSession session_ = XR_NULL_HANDLE;
    std::vector<int64_t> offered_;  // the session's formats
};

// With a context of its own that shares the app's objects.
std::unique_ptr<Textures> gles_textures(const xrlayers::GlesBinding& app, xrlayers::GlesBinding* own);
// `queue` is the calling thread's.
std::unique_ptr<Textures> vulkan_textures(const XrGraphicsBindingVulkanKHR& binding);

}  // namespace axrb::hle::vrapi
