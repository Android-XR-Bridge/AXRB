#pragma once
// XR_KHR_android_surface_swapchain: a swapchain whose images a Java Surface's
// producer draws -- video players above all. The pictures arrive in a
// PictureQueue; a thread of the swapchain's converts each when it is due, so
// that ending a frame only has to copy the newest one.

#include "graphics.h"

#include "../media/surface_queue.h"

#include <jni.h>

#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace axrb::hle::xrlayers {

// The PC runtime's commands this module calls.
struct HostXr {
    PFN_xrCreateSwapchain create_swapchain = nullptr;
    PFN_xrDestroySwapchain destroy_swapchain = nullptr;
    PFN_xrEnumerateSwapchainImages enumerate_images = nullptr;
    PFN_xrEnumerateSwapchainFormats enumerate_formats = nullptr;
    PFN_xrAcquireSwapchainImage acquire = nullptr;
    PFN_xrWaitSwapchainImage wait = nullptr;
    PFN_xrReleaseSwapchainImage release = nullptr;
    PFN_xrLocateViews locate_views = nullptr;
    PFN_xrEnumerateViewConfigurationViews enumerate_views = nullptr;
    PFN_xrCreateReferenceSpace create_space = nullptr;
    PFN_xrDestroySpace destroy_space = nullptr;
    bool complete() const {
        return create_swapchain && destroy_swapchain && enumerate_images && enumerate_formats && acquire && wait && release && locate_views &&
               enumerate_views && create_space && destroy_space;
    }
};

// A swapchain of the PC's runtime that is filled here, one image at a time.
class HostSwapchain {
public:
    HostSwapchain(const HostXr& xr, Graphics& graphics, XrSession session) : xr_(xr), graphics_(graphics), session_(session) {}
    ~HostSwapchain() { close(); }
    HostSwapchain(const HostSwapchain&) = delete;
    HostSwapchain& operator=(const HostSwapchain&) = delete;

    bool open(uint32_t width, uint32_t height, uint32_t layers, int64_t format, XrSwapchainUsageFlags usage);
    void close();
    // The image to fill, if the runtime frees one within `timeout`; the same
    // one again until release().
    const Image* acquire(XrDuration timeout);
    bool release();
    XrSwapchain handle() const { return handle_; }
    const Image& like() const { return image_; }

private:
    const HostXr& xr_;
    Graphics& graphics_;
    const XrSession session_;
    XrSwapchain handle_ = XR_NULL_HANDLE;
    std::vector<uint64_t> images_;
    Image image_;
    bool acquired_ = false, waited_ = false;
};

class SurfaceSwapchain {
public:
    // `format` and `bgra` as Graphics::picture_format gave them.
    SurfaceSwapchain(const HostXr& xr, Graphics& graphics, XrSession session, uint32_t width, uint32_t height, int64_t format, bool bgra);
    ~SurfaceSwapchain();
    SurfaceSwapchain(const SurfaceSwapchain&) = delete;
    SurfaceSwapchain& operator=(const SurfaceSwapchain&) = delete;

    jobject surface() const { return surface_; }  // a global reference; null: not usable
    XrSwapchain id() const { return reinterpret_cast<XrSwapchain>(const_cast<SurfaceSwapchain*>(this)); }
    // What the app believes the size is: its layers' rectangles are in it.
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    void resize(uint32_t width, uint32_t height);

    // The rest is for the thread that ends the frame.
    // Moves on to the newest picture that is due.
    void update();
    // The current picture as an image of a host swapchain or of the graphics
    // device; null as long as there is none.
    const HostSwapchain* host();
    const Image* image();

private:
    enum class State { kFree, kFilling, kReady, kCurrent, kRetired };
    struct Slot {
        std::unique_ptr<Graphics::Staging> staging;
        State state = State::kFree;
    };
    void run();
    Slot* find(State state);

    Graphics& graphics_;
    const int64_t format_;
    const bool bgra_;
    uint32_t width_, height_;
    jobject surface_ = nullptr;
    uint64_t surface_handle_ = 0;
    const std::shared_ptr<PictureQueue> queue_;

    std::mutex lock_;
    std::condition_variable changed_;
    bool stop_ = false, pushed_ = false;
    Slot slots_[4];
    std::thread worker_;

    uint64_t version_ = 0, host_version_ = 0, image_version_ = 0;
    HostSwapchain host_;
    Image image_;
};

}  // namespace axrb::hle::xrlayers
