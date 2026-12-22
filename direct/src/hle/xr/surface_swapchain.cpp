#include "surface_swapchain.h"

#include "../jni_bridge.h"

#include "../../kernel.h"
#include "../../log.h"
#include "../../platform/os.h"

#include <algorithm>
#include <chrono>

namespace axrb::hle::xrlayers {

namespace {
// How long before its time a picture is converted: the work takes a few
// milliseconds for the largest ones, and a frame is shown later than it ends.
constexpr int64_t kLeadNs = 8000000;
constexpr size_t kQueued = 4;
}  // namespace

// --- HostSwapchain --------------------------------------------------------------------

bool HostSwapchain::open(uint32_t width, uint32_t height, uint32_t layers, int64_t format, XrSwapchainUsageFlags usage) {
    close();
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = usage;
    info.format = format;
    info.sampleCount = info.faceCount = info.mipCount = 1;
    info.width = width;
    info.height = height;
    info.arraySize = layers;
    const XrResult r = xr_.create_swapchain(session_, &info, &handle_);
    if (XR_FAILED(r)) {
        LOGW("xr", "layers: a swapchain of %ux%u failed: %d", width, height, r);
        handle_ = XR_NULL_HANDLE;
        return false;
    }
    if (XR_FAILED(graphics_.swapchain_images(xr_.enumerate_images, handle_, &images_)) || images_.empty()) {
        close();
        return false;
    }
    image_ = {0, format, width, height, layers, 1};
    return true;
}

void HostSwapchain::close() {
    if (!handle_) return;
    graphics_.forget(images_);
    xr_.destroy_swapchain(handle_);
    handle_ = XR_NULL_HANDLE;
    images_.clear();
    image_ = {};
    acquired_ = waited_ = false;
}

const Image* HostSwapchain::acquire(XrDuration timeout) {
    if (!handle_) return nullptr;
    if (!acquired_) {
        uint32_t index = 0;
        const XrSwapchainImageAcquireInfo info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        if (XR_FAILED(xr_.acquire(handle_, &info, &index)) || index >= images_.size()) return nullptr;
        image_.handle = images_[index];
        acquired_ = true;
    }
    if (!waited_) {
        XrSwapchainImageWaitInfo info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        info.timeout = timeout;
        if (xr_.wait(handle_, &info) != XR_SUCCESS) return nullptr;  // also XR_TIMEOUT_EXPIRED: again in the next frame
        waited_ = true;
    }
    return &image_;
}

bool HostSwapchain::release() {
    const XrSwapchainImageReleaseInfo info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    acquired_ = waited_ = false;
    return XR_SUCCEEDED(xr_.release(handle_, &info));
}

// --- SurfaceSwapchain -----------------------------------------------------------------

SurfaceSwapchain::SurfaceSwapchain(const HostXr& xr, Graphics& graphics, XrSession session, uint32_t width, uint32_t height, int64_t format, bool bgra)
    : graphics_(graphics), format_(format), bgra_(bgra), width_(std::max(width, 1u)), height_(std::max(height, 1u)),
      queue_(std::make_shared<PictureQueue>(kQueued)), host_(xr, graphics, session) {
    JNIEnv* env = jni::host_env();
    if (!env) return;
    const jobject local = surface_new(env, "OpenXR", static_cast<int>(width_), static_cast<int>(height_));
    if (!local || env->ExceptionCheck()) return;
    surface_ = env->NewGlobalRef(local);
    env->DeleteLocalRef(local);
    surface_handle_ = surface_handle(env, surface_);
    surface_set_queue(surface_handle_, queue_);
    worker_ = std::thread([this] { run(); });
    queue_->set_listener([this] {
        std::lock_guard<std::mutex> held(lock_);
        pushed_ = true;
        changed_.notify_all();
    });
}

SurfaceSwapchain::~SurfaceSwapchain() {
    queue_->set_listener({});
    queue_->close();
    {
        std::lock_guard<std::mutex> held(lock_);
        stop_ = true;
        changed_.notify_all();
    }
    if (worker_.joinable()) worker_.join();
    if (surface_) {
        // The app may still hold the Surface: what is drawn to it goes nowhere,
        // as with one whose consumer has gone on Android.
        JNIEnv* env = jni::host_env();
        surface_free(env, surface_);
        env->DeleteGlobalRef(surface_);
        surface_set_queue(surface_handle_, nullptr);
    }
    host_.close();
    if (image_.handle) graphics_.destroy_image(image_);
    graphics_.forget({});  // the GPU is done with the memory below
}

void SurfaceSwapchain::resize(uint32_t width, uint32_t height) {
    width_ = std::max(width, 1u);
    height_ = std::max(height, 1u);
    JNIEnv* env = jni::host_env();
    static const jmethodID set = env->GetMethodID(env->FindClass("android/view/Surface"), "setBufferSize", "(II)V");
    env->CallVoidMethod(surface_, set, static_cast<jint>(width_), static_cast<jint>(height_));
}

SurfaceSwapchain::Slot* SurfaceSwapchain::find(State state) {
    for (Slot& s : slots_)
        if (s.state == state) return &s;
    return nullptr;
}

void SurfaceSwapchain::run() {
    os::set_this_thread_name("xr surface");
    std::unique_lock<std::mutex> held(lock_);
    while (!stop_) {
        pushed_ = false;
        // Memory first, so that a picture taken is always the newest due.
        Slot* slot = find(State::kFree);
        if (!slot) {
            changed_.wait_for(held, std::chrono::milliseconds(5));
            continue;
        }
        const media::PicturePtr picture = queue_->latest(monotonic_ns() + kLeadNs);
        if (!picture) {
            // One that is waiting is due later.
            if (queue_->waiting()) changed_.wait_for(held, std::chrono::milliseconds(2));
            else changed_.wait(held, [&] { return stop_ || pushed_; });
            continue;
        }
        slot->state = State::kFilling;
        held.unlock();
        auto& staging = slot->staging;
        if (!staging || staging->width != picture->crop_width || staging->height != picture->crop_height) {
            staging.reset();  // a free slot's memory is not in use
            staging = graphics_.staging(picture->crop_width, picture->crop_height);
            if (!staging) LOGW("xr", "layers: no memory for a picture of %ux%u", picture->crop_width, picture->crop_height);
        }
        if (staging) media::picture_to_rgba(*picture, staging->data, staging->stride, bgra_);
        held.lock();
        if (Slot* skipped = staging ? find(State::kReady) : nullptr) skipped->state = State::kFree;
        slot->state = staging ? State::kReady : State::kFree;
    }
}

void SurfaceSwapchain::update() {
    std::lock_guard<std::mutex> held(lock_);
    bool freed = false;
    for (Slot& s : slots_)
        if (s.state == State::kRetired && graphics_.done(s.staging->used)) {
            s.state = State::kFree;
            freed = true;
        }
    if (Slot* ready = find(State::kReady)) {
        if (Slot* old = find(State::kCurrent)) old->state = State::kRetired;
        ready->state = State::kCurrent;
        ++version_;
    }
    if (freed) changed_.notify_all();
}

const HostSwapchain* SurfaceSwapchain::host() {
    if (!version_) return nullptr;
    if (host_version_ == version_) return &host_;
    Graphics::Staging& from = *find(State::kCurrent)->staging;  // only update() changes which one it is
    if (!host_.handle() || host_.like().width != from.width || host_.like().height != from.height) {
        host_version_ = 0;
        if (!host_.open(from.width, from.height, 1, format_, XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT))
            return nullptr;
    }
    // Rather the last picture once more than a late frame; the first one is waited for.
    const Image* to = host_.acquire(host_version_ ? 0 : 100000000);
    if (to) {
        const bool copied = graphics_.upload(from, *to);
        if (host_.release() && copied) host_version_ = version_;
    }
    return host_version_ ? &host_ : nullptr;
}

const Image* SurfaceSwapchain::image() {
    if (!version_) return nullptr;
    if (image_version_ == version_) return &image_;
    Graphics::Staging& from = *find(State::kCurrent)->staging;
    if (image_.width != from.width || image_.height != from.height) {
        if (image_.handle) graphics_.destroy_image(image_);
        image_ = graphics_.create_image(from.width, from.height, format_);
        image_version_ = 0;
    }
    if (image_.handle && graphics_.upload(from, image_)) image_version_ = version_;
    return image_version_ ? &image_ : nullptr;
}

}  // namespace axrb::hle::xrlayers
