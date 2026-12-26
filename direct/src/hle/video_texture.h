#pragma once
// SurfaceTexture's pictures that the GPU has already (media::GpuPicture), for
// OpenGL ES: Direct3D converts one as the CPU would, into memory it shares with
// ANGLE's Vulkan device, and OpenGL ES copies it into the texture the CPU's
// pixels would go to. No pixel passes through the CPU.

#include "../media_picture.h"

#include <cstdint>

namespace axrb::hle {

#ifdef _WIN32
// Whether that is possible: false for good once anything failed, which the log
// names, and with AXRB_DIRECT_VIDEO_TEXTURE=0.
bool video_textures_work();
// Makes the picture the content of `texture` (2D, RGBA8, as large as the picture's
// crop rectangle), in the current context of `display`. False: not possible (any more).
bool video_texture_update(uint64_t display, const media::PicturePtr& picture, uint32_t texture);
// Gives the memory back that is not in use.
void video_textures_trim();
#else
inline bool video_textures_work() { return false; }
inline bool video_texture_update(uint64_t, const media::PicturePtr&, uint32_t) { return false; }
inline void video_textures_trim() {}
#endif

}  // namespace axrb::hle
