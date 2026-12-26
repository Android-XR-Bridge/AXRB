#pragma once
// Who takes the pictures drawn to a Surface. A SurfaceView's are shown by the
// display (display.h). The surfaces of an ImageReader, a SurfaceTexture or an
// OpenXR swapchain have a queue here instead, which their owner empties, as
// Android's BufferQueue connects a producer with a consumer.
//
// Producers (codecs, players, canvases, EGL) call surface_present or
// surface_post and need not know which it is.

#include "hardware_buffer.h"

#include "../../media_picture.h"

#include <jni.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>

namespace axrb::hle {

class PictureQueue {
public:
    // How many pictures wait at most. A producer that is ahead waits a while
    // for room; then the oldest picture is dropped, so that an app that stops
    // taking them does not stop its producer for good.
    explicit PictureQueue(size_t capacity) : capacity_(capacity ? capacity : 1) {}

    void push(media::PicturePtr picture);
    // The oldest picture; null when none waits.
    media::PicturePtr next();
    // The newest picture that is due at `now_ns` (CLOCK_MONOTONIC), once: null
    // when nothing new is. Older ones are skipped.
    media::PicturePtr latest(int64_t now_ns);
    size_t waiting() const;
    void clear();
    // Called after every push, by the producer's thread and without a lock
    // held. An empty one waits for a call in progress and ends the calls.
    void set_listener(std::function<void()> listener);
    const std::shared_ptr<HardwareBufferPool>& buffers() const { return buffers_; }
    // Whether its owner takes pictures that are not in memory (media::GpuPicture). Set before it has producers.
    bool takes_gpu_pictures = false;
    // Ends waits of producers; pictures pushed later are dropped.
    void close();

private:
    const size_t capacity_;
    const std::shared_ptr<HardwareBufferPool> buffers_ = std::make_shared<HardwareBufferPool>();
    mutable std::mutex lock_;
    std::condition_variable room_;
    std::deque<media::PicturePtr> pictures_;
    bool closed_ = false;
    std::recursive_mutex calling_;  // held during the listener's calls
    std::function<void()> listener_;
};

// `surface` is android.view.Surface.mNativeObject. A null queue detaches.
void surface_set_queue(uint64_t surface, std::shared_ptr<PictureQueue> queue);
std::shared_ptr<PictureQueue> surface_queue(uint64_t surface);
// The picture behind a number of com.axrb.runtime.MediaHost; null for none.
media::PicturePtr held_picture(int64_t id);
HardwareBufferHle* held_hardware_buffer(int64_t id, bool yuv);  // one reference
// A new android.view.Surface nothing shows, for a queue's producers, and its
// mNativeObject. A local reference.
jobject surface_new(JNIEnv* env, const char* name, int width, int height);
uint64_t surface_handle(JNIEnv* env, jobject surface);
void surface_free(JNIEnv* env, jobject surface);
// A picture for whoever shows the surface.
void surface_present(uint64_t surface, media::PicturePtr picture);

}  // namespace axrb::hle
