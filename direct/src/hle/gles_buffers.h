#pragma once
// Pixels of OpenGL ES that others share: AHardwareBuffers as EGL images
// (EGL_ANDROID_get_native_client_buffer, EGL_ANDROID_image_native_buffer) and
// window surfaces whose pictures an ImageReader, a SurfaceTexture, an encoder
// or an OpenXR swapchain takes (media/surface_queue.h).

#include "../media_picture.h"

#include <cstdint>

namespace axrb::hle {

// Puts pixels into a plain texture that it makes when *texture is 0, and
// leaves the context's state as it was. Needs a current context. Without pixels
// it only makes the texture.
void gles_upload(uint32_t* texture, uint32_t width, uint32_t height, const uint8_t* rgba);

// Whether the current context can do the two below: OpenGL ES 1 cannot.
bool gles_can_copy();
// Copies an EGLImage of a VkImage onto a plain texture of its size. `layout` is
// the image's, as glReleaseTexturesANGLE names it, before and after.
bool gles_copy_image(uint64_t image, uint32_t* layout, uint32_t texture, uint32_t width, uint32_t height);
// The pixels of a plain texture.
bool gles_read_texture(uint32_t texture, uint32_t width, uint32_t height, uint8_t* rgba);

// Desktop ANGLE on Metal has neither GL_OES_EGL_image_external nor
// EGL_KHR_gl_texture_2D_image. There an app's external textures are plain 2D
// ones: its shaders are rewritten and a buffer's pixels are copied. Everywhere
// else they stay external, which is what SurfaceTexture (libgles.cpp) binds.
#ifndef AXRB_GLES_EXTERNAL_AS_2D
#if defined(__APPLE__)
#define AXRB_GLES_EXTERNAL_AS_2D 1
#else
#define AXRB_GLES_EXTERNAL_AS_2D 0
#endif
#endif

constexpr unsigned kEglNativeBuffer = 0x3140;  // EGL_NATIVE_BUFFER_ANDROID
// An EGLImage with the buffer's pixels; 0 on failure.
uint64_t gles_buffer_image(uint64_t display, uint64_t buffer);
// True for an image made from an AHardwareBuffer, including a stand-in when
// ANGLE cannot make an EGLImage of a GL texture.
bool gles_buffer_image_is(uint64_t image);
// Copies the buffer's pixels onto the texture currently bound to `target`.
bool gles_buffer_image_upload(uint64_t image, unsigned target);
// To be called when an image becomes a texture's (brings it up to date) and
// when it is destroyed; both ignore other images.
void gles_buffer_image_used(uint64_t image);
void gles_buffer_image_destroyed(uint64_t image);

// What is drawn to the current surface, as a picture. Null on failure.
media::PicturePtr gles_read_surface(uint32_t width, uint32_t height, int64_t time_ns);

}  // namespace axrb::hle
