#include "gles_buffers.h"

#include "libgles.h"
#include "media/hardware_buffer.h"

#include "../log.h"

#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace axrb::hle {

namespace {

#define GL(name, result, ...) static const auto name = reinterpret_cast<result(__stdcall*)(__VA_ARGS__)>(gles_function(#name))

constexpr uint32_t kTexture2d = 0x0DE1, kRgba = 0x1908, kBytes = 0x1401;

bool version_3() {
    GL(glGetString, const char*, uint32_t);
    const char* version = glGetString(0x1F02);
    return version && std::strncmp(version, "OpenGL ES 2", 11) != 0 && std::strncmp(version, "OpenGL ES-CM", 12) != 0;
}

// A context's state of moving pixels, as fresh ones have it, until the end of the scope.
class PixelState {
public:
    // Row length, rows and pixels to skip, the buffer and its binding; ES 2 has none of these.
    static constexpr uint32_t kUnpack[] = {0x0CF5, 0x0CF2, 0x0CF3, 0x0CF4, 0x88EC, 0x88EF}, kPack[] = {0x0D05, 0x0D02, 0x0D03, 0x0D04, 0x88EB, 0x88ED};

    explicit PixelState(const uint32_t (&names)[6]) : names_(names), count_(version_3() ? 4 : 1) {
        GL(glGetIntegerv, void, uint32_t, int*);
        GL(glPixelStorei, void, uint32_t, int);
        GL(glBindBuffer, void, uint32_t, uint32_t);
        for (int i = 0; i < count_; ++i) {
            glGetIntegerv(names_[i], &saved_[i]);
            glPixelStorei(names_[i], i ? 0 : 4);
        }
        if (count_ == 4) glGetIntegerv(names_[5], &buffer_);
        if (buffer_) glBindBuffer(names_[4], 0);
    }
    ~PixelState() {
        GL(glPixelStorei, void, uint32_t, int);
        GL(glBindBuffer, void, uint32_t, uint32_t);
        for (int i = 0; i < count_; ++i) glPixelStorei(names_[i], saved_[i]);
        if (buffer_) glBindBuffer(names_[4], static_cast<uint32_t>(buffer_));
    }
    PixelState(const PixelState&) = delete;
    PixelState& operator=(const PixelState&) = delete;

private:
    const uint32_t* names_;
    int count_, saved_[4] = {}, buffer_ = 0;
};

struct BufferImage {
    HardwareBufferHle* buffer;
    uint32_t texture;
    int64_t mirror;
    std::shared_ptr<std::atomic<bool>> changed;
};
std::mutex g_lock;
auto& g_images = *new std::map<uint64_t, BufferImage>();

// The buffer's pixels to its texture.
bool update(HardwareBufferHle& buffer, uint32_t* texture) {
    const HardwareBufferDesc& d = buffer.desc();
    std::vector<uint8_t> rgba;
    uint32_t width = d.width, height = d.height;
    // As a mirror, which is where a buffer's picture can be looked at.
    const int64_t once = buffer.add_mirror([&](HardwareBufferHle& b) {
        const bool whole = d.format == kFormatYuv420;
        const media::PicturePtr p = b.picture();
        if (!p || !rgba.empty()) return;
        width = whole ? p->width : p->crop_width, height = whole ? p->height : p->crop_height;
        rgba.resize(size_t{4} * width * height);
        media::picture_to_rgba(*p, rgba.data(), size_t{4} * width, false, whole);
    });
    buffer.remove_mirror(once);
    if (rgba.empty()) return false;
    gles_upload(texture, width, height, rgba.data());
    return true;
}

}  // namespace

void gles_upload(uint32_t* texture, uint32_t width, uint32_t height, const uint8_t* rgba) {
    GL(glGenTextures, void, int, uint32_t*);
    GL(glBindTexture, void, uint32_t, uint32_t);
    GL(glGetIntegerv, void, uint32_t, int*);
    GL(glTexParameteri, void, uint32_t, uint32_t, int);
    GL(glTexImage2D, void, uint32_t, int, int, int, int, int, uint32_t, uint32_t, const void*);
    GL(glTexSubImage2D, void, uint32_t, int, int, int, int, int, uint32_t, uint32_t, const void*);
    const PixelState state(PixelState::kUnpack);
    const int w = static_cast<int>(width), h = static_cast<int>(height);
    int bound = 0;
    glGetIntegerv(0x8069, &bound);
    if (*texture && rgba) {
        glBindTexture(kTexture2d, *texture);
        glTexSubImage2D(kTexture2d, 0, 0, 0, w, h, kRgba, kBytes, rgba);
    } else if (!*texture) {
        glGenTextures(1, texture);
        glBindTexture(kTexture2d, *texture);
        glTexParameteri(kTexture2d, 0x2801, 0x2601);  // linear, no mipmaps
        glTexParameteri(kTexture2d, 0x2800, 0x2601);
        glTexParameteri(kTexture2d, 0x2802, 0x812F);
        glTexParameteri(kTexture2d, 0x2803, 0x812F);
        glTexImage2D(kTexture2d, 0, kRgba, w, h, 0, kRgba, kBytes, rgba);
    }
    glBindTexture(kTexture2d, static_cast<uint32_t>(bound));
}

namespace {

// Reads from a texture as a framebuffer until the end of the scope.
class ReadFrom {
public:
    explicit ReadFrom(uint32_t texture) : target_(version_3() ? 0x8CA8 : 0x8D40) {  // GL_READ_FRAMEBUFFER, GL_FRAMEBUFFER
        GL(glGetIntegerv, void, uint32_t, int*);
        GL(glGenFramebuffers, void, int, uint32_t*);
        GL(glBindFramebuffer, void, uint32_t, uint32_t);
        GL(glFramebufferTexture2D, void, uint32_t, uint32_t, uint32_t, uint32_t, int);
        GL(glCheckFramebufferStatus, uint32_t, uint32_t);
        glGetIntegerv(target_ == 0x8CA8 ? 0x8CAA : 0x8CA6, &bound_);
        glGenFramebuffers(1, &made_);
        glBindFramebuffer(target_, made_);
        glFramebufferTexture2D(target_, 0x8CE0 /* GL_COLOR_ATTACHMENT0 */, kTexture2d, texture, 0);
        works = glCheckFramebufferStatus(target_) == 0x8CD5;
    }
    ~ReadFrom() {
        GL(glBindFramebuffer, void, uint32_t, uint32_t);
        GL(glDeleteFramebuffers, void, int, const uint32_t*);
        glBindFramebuffer(target_, static_cast<uint32_t>(bound_));
        glDeleteFramebuffers(1, &made_);
    }
    ReadFrom(const ReadFrom&) = delete;
    ReadFrom& operator=(const ReadFrom&) = delete;

    bool works;

private:
    const uint32_t target_;
    int bound_ = 0;
    uint32_t made_ = 0;
};

}  // namespace

bool gles_can_copy() {
    GL(glGetString, const char*, uint32_t);
    const char* version = glGetString(0x1F02);
    return version && std::strncmp(version, "OpenGL ES-CM", 12) != 0;
}

bool gles_copy_image(uint64_t image, uint32_t* layout, uint32_t texture, uint32_t width, uint32_t height) {
    GL(glGetIntegerv, void, uint32_t, int*);
    GL(glGenTextures, void, int, uint32_t*);
    GL(glBindTexture, void, uint32_t, uint32_t);
    GL(glDeleteTextures, void, int, const uint32_t*);
    GL(glEGLImageTargetTexture2DOES, void, uint32_t, uint64_t);
    GL(glAcquireTexturesANGLE, void, uint32_t, const uint32_t*, const uint32_t*);
    GL(glReleaseTexturesANGLE, void, uint32_t, const uint32_t*, uint32_t*);
    GL(glCopyTexSubImage2D, void, uint32_t, int, int, int, int, int, int, int);
    int bound = 0;
    uint32_t from = 0;
    glGetIntegerv(0x8069, &bound);
    glGenTextures(1, &from);
    glBindTexture(kTexture2d, from);
    glEGLImageTargetTexture2DOES(kTexture2d, image);
    glAcquireTexturesANGLE(1, &from, layout);
    bool done;
    {
        const ReadFrom source(from);
        done = source.works;
        glBindTexture(kTexture2d, texture);
        if (done) glCopyTexSubImage2D(kTexture2d, 0, 0, 0, 0, 0, static_cast<int>(width), static_cast<int>(height));
    }
    glReleaseTexturesANGLE(1, &from, layout);
    glBindTexture(kTexture2d, static_cast<uint32_t>(bound));
    glDeleteTextures(1, &from);
    return done;
}

bool gles_read_texture(uint32_t texture, uint32_t width, uint32_t height, uint8_t* rgba) {
    GL(glReadPixels, void, int, int, int, int, uint32_t, uint32_t, void*);
    const ReadFrom source(texture);
    if (!source.works) return false;
    const PixelState state(PixelState::kPack);
    glReadPixels(0, 0, static_cast<int>(width), static_cast<int>(height), kRgba, kBytes, rgba);
    return true;
}

uint64_t gles_buffer_image(uint64_t display, uint64_t address) {
    GL(eglCreateImageKHR, uint64_t, uint64_t, uint64_t, uint32_t, uint64_t, const int*);
    GL(eglGetCurrentContext, uint64_t, void);
    GL(glDeleteTextures, void, int, const uint32_t*);
    auto* buffer = HardwareBufferHle::at(address);
    if (!buffer || !eglCreateImageKHR || !eglGetCurrentContext()) return 0;
    BufferImage made{buffer, 0, 0, std::make_shared<std::atomic<bool>>(false)};
    if (!update(*buffer, &made.texture)) {
        LOGW("gles", "an AHardwareBuffer of format %u cannot be an EGL image", buffer->desc().format);
        return 0;
    }
    const int attributes[] = {0x30BC, 0, 0x3038};  // level 0
    uint64_t image = eglCreateImageKHR(display, eglGetCurrentContext(), 0x30B1 /* EGL_GL_TEXTURE_2D_KHR */, made.texture, attributes);
    if (!image) {
#if AXRB_GLES_EXTERNAL_AS_2D
        // Desktop ANGLE on Metal has no EGL_KHR_gl_texture_2D_image.
        static std::atomic<uint64_t> fake{1ull << 63};
        image = fake.fetch_add(1);
#else
        glDeleteTextures(1, &made.texture);
        return 0;
#endif
    }
    buffer->acquire_import();
    made.mirror = buffer->add_mirror([changed = made.changed](HardwareBufferHle&) { *changed = true; });
    *made.changed = false;
    std::lock_guard<std::mutex> held(g_lock);
    g_images[image] = std::move(made);
    return image;
}

bool gles_buffer_image_is(uint64_t image) {
    std::lock_guard<std::mutex> held(g_lock);
    return g_images.count(image) != 0;
}

bool gles_buffer_image_upload(uint64_t image, unsigned) {
    GL(glGetIntegerv, void, uint32_t, int*);
    GL(glBindTexture, void, uint32_t, uint32_t);
    GL(glTexParameteri, void, uint32_t, uint32_t, int);
    GL(glTexImage2D, void, uint32_t, int, int, int, int, int, uint32_t, uint32_t, const void*);
    HardwareBufferHle* buffer = nullptr;
    {
        std::lock_guard<std::mutex> held(g_lock);
        const auto it = g_images.find(image);
        if (it == g_images.end()) return false;
        buffer = it->second.buffer;
    }
    int bound = 0;
    glGetIntegerv(0x8069, &bound);  // TEXTURE_BINDING_2D; external binds are mapped there
    if (!bound) return false;
    const media::PicturePtr picture = buffer->picture();
    if (!picture) return false;
    std::vector<uint8_t> rgba(size_t{4} * picture->crop_width * picture->crop_height);
    media::picture_to_rgba(*picture, rgba.data(), size_t{4} * picture->crop_width, false, false);
    const PixelState state(PixelState::kUnpack);
    glBindTexture(kTexture2d, static_cast<uint32_t>(bound));
    glTexParameteri(kTexture2d, 0x2801, 0x2601);
    glTexParameteri(kTexture2d, 0x2800, 0x2601);
    glTexImage2D(kTexture2d, 0, kRgba, static_cast<int>(picture->crop_width), static_cast<int>(picture->crop_height), 0, kRgba, kBytes,
                 rgba.data());
    return true;
}

void gles_buffer_image_used(uint64_t image) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = g_images.find(image);
    if (it != g_images.end() && it->second.changed->exchange(false)) update(*it->second.buffer, &it->second.texture);
}

void gles_buffer_image_destroyed(uint64_t image) {
    GL(glDeleteTextures, void, int, const uint32_t*);
    GL(eglGetCurrentContext, uint64_t, void);
    BufferImage gone;
    {
        std::lock_guard<std::mutex> held(g_lock);
        const auto it = g_images.find(image);
        if (it == g_images.end()) return;
        gone = std::move(it->second);
        g_images.erase(it);
    }
    if (eglGetCurrentContext()) glDeleteTextures(1, &gone.texture);  // else it goes with its context
    gone.buffer->remove_mirror(gone.mirror);
    gone.buffer->release_import();
}

media::PicturePtr gles_read_surface(uint32_t width, uint32_t height, int64_t time_ns) {
    GL(glReadPixels, void, int, int, int, int, uint32_t, uint32_t, void*);
    GL(glGetIntegerv, void, uint32_t, int*);
    GL(glBindFramebuffer, void, uint32_t, uint32_t);
    GL(glGetError, uint32_t, void);
    if (!glReadPixels || !width || !height) return nullptr;
    const uint32_t target = version_3() ? 0x8CA8 : 0x8D40;  // GL_READ_FRAMEBUFFER, GL_FRAMEBUFFER
    int bound = 0;
    glGetIntegerv(target == 0x8CA8 ? 0x8CAA : 0x8CA6, &bound);
    if (bound) glBindFramebuffer(target, 0);
    std::vector<uint8_t> rows(size_t{4} * width * height);
    {
        const PixelState state(PixelState::kPack);
        glReadPixels(0, 0, static_cast<int>(width), static_cast<int>(height), kRgba, kBytes, rows.data());
    }
    if (bound) glBindFramebuffer(target, static_cast<uint32_t>(bound));
    auto p = std::make_shared<media::Picture>();
    p->format = media::Picture::Format::kRgba;
    p->width = p->crop_width = width;
    p->height = p->crop_height = height;
    p->time_us = time_ns / 1000;
    p->bytes.resize(rows.size());
    const size_t row = size_t{4} * width;
    for (uint32_t y = 0; y < height; ++y) std::memcpy(p->bytes.data() + row * y, rows.data() + row * (height - 1 - y), row);
    return p;
}

}  // namespace axrb::hle
