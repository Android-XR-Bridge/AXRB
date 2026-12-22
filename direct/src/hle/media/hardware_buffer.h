#pragma once
// AHardwareBuffer: pixels (or bytes) that Java, native code, Vulkan and OpenGL
// ES share. Here they are in ordinary memory. Whoever shows them elsewhere, as
// an imported Vulkan image does, keeps a mirror, which is brought up to date
// whenever the pixels change.

#include "../../media_picture.h"

#include <jni.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace axrb::hle {

class HostLibrary;

// AHardwareBuffer_Desc.
struct HardwareBufferDesc {
    uint32_t width, height, layers, format;
    uint64_t usage;
    uint32_t stride;  // pixels
    uint32_t rfu0;
    uint64_t rfu1;
};
static_assert(sizeof(HardwareBufferDesc) == 40);

enum HardwareBufferFormat : uint32_t {
    kFormatRgba8 = 1, kFormatRgbx8 = 2, kFormatRgb8 = 3, kFormatRgb565Buffer = 4, kFormatRgbaF16 = 0x16, kFormatRgb10a2 = 0x2b,
    kFormatBlob = 0x21, kFormatD16 = 0x30, kFormatD24 = 0x31, kFormatD24S8 = 0x32, kFormatD32F = 0x33, kFormatD32FS8 = 0x34,
    kFormatS8 = 0x35, kFormatYuv420 = 0x23, kFormatR8 = 0x38
};

class HardwareBufferHle {
public:
    // Null for a format there is none of.
    static HardwareBufferHle* create(const HardwareBufferDesc& desc);
    // Null unless `address` is a live AHardwareBuffer*.
    static HardwareBufferHle* at(uint64_t address);
    static bool supported(uint32_t format);

    void acquire() { refs_.fetch_add(1); }
    void release();
    // A graphics API's: it keeps the buffer, but does not say that anyone still
    // draws the picture in it.
    void acquire_import() {
        imports_.fetch_add(1);
        acquire();
    }
    void release_import() {
        imports_.fetch_sub(1);
        release();
    }

    const HardwareBufferDesc& desc() const { return desc_; }
    uint64_t id() const { return id_; }
    size_t row_bytes() const;  // of the first plane
    // The pixels in memory, made from the picture on first use.
    uint8_t* bytes();
    // To be called after writing to bytes().
    void changed();

    // Replaces the pixels by a picture's.
    void show(media::PicturePtr picture);
    // The pixels as a picture; null for formats that are none.
    media::PicturePtr picture();
    int references() const { return refs_.load() - imports_.load(); }  // without imports

    // `update` runs now and after every change, one call at a time. It may use
    // picture() and stored(): the pixels, or null while they are a picture's.
    const uint8_t* stored() const { return copied_ ? bytes_.data() : nullptr; }
    int64_t add_mirror(std::function<void(HardwareBufferHle&)> update);
    void remove_mirror(int64_t mirror);  // waits for a call in progress

private:
    explicit HardwareBufferHle(const HardwareBufferDesc& desc);
    ~HardwareBufferHle() = default;

    HardwareBufferDesc desc_;
    const uint64_t id_;
    std::atomic<int> refs_{1}, imports_{0};
    std::mutex lock_;  // everything below
    std::vector<uint8_t> bytes_;
    media::PicturePtr shown_;  // the pixels, unless they were written
    bool copied_ = true;       // to bytes_
    std::map<int64_t, std::function<void(HardwareBufferHle&)>> mirrors_;
    int64_t last_mirror_ = 0;
};

// A buffer with a picture's pixels, YUV as they are stored if `yuv` (and the
// picture is), else RGBA. One reference; null without a picture.
HardwareBufferHle* hardware_buffer_of(const media::PicturePtr& picture, bool yuv);

// The buffers a consumer of pictures hands out again and again, as Android's
// do: apps keep what they made of each (a Vulkan image) for its next picture.
class HardwareBufferPool {
public:
    ~HardwareBufferPool();
    // One reference. A buffer is free once only the pool has one.
    HardwareBufferHle* take(const media::PicturePtr& picture, bool yuv);

private:
    std::mutex lock_;
    std::vector<HardwareBufferHle*> buffers_;
};

// libandroid.so and libnativewindow.so.
void register_hardware_buffers(HostLibrary& android, HostLibrary& windows);
bool register_hardware_buffer_natives(JNIEnv* env);

}  // namespace axrb::hle
