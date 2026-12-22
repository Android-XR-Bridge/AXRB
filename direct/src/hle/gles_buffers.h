#pragma once
// Pixels of OpenGL ES that others share: AHardwareBuffers as EGL images
// (EGL_ANDROID_get_native_client_buffer, EGL_ANDROID_image_native_buffer) and
// window surfaces whose pictures an ImageReader, a SurfaceTexture, an encoder
// or an OpenXR swapchain takes (media/surface_queue.h).

#include "../media_picture.h"

#include <cstdint>

namespace axrb::hle {

// Puts pixels into a plain texture that it makes when *texture is 0, and
// leaves the context's state as it was. Needs a current context.
void gles_upload(uint32_t* texture, uint32_t width, uint32_t height, const uint8_t* rgba);

constexpr unsigned kEglNativeBuffer = 0x3140;  // EGL_NATIVE_BUFFER_ANDROID
// An EGLImage with the buffer's pixels; 0 on failure.
uint64_t gles_buffer_image(uint64_t display, uint64_t buffer);
// To be called when an image becomes a texture's (brings it up to date) and
// when it is destroyed; both ignore other images.
void gles_buffer_image_used(uint64_t image);
void gles_buffer_image_destroyed(uint64_t image);

// What is drawn to the current surface, as a picture. Null on failure.
media::PicturePtr gles_read_surface(uint32_t width, uint32_t height, int64_t time_ns);

}  // namespace axrb::hle
