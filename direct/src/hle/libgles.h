#pragma once
// The host's OpenGL ES (libgles.cpp), for the parts of the runtime that make
// images for the app's contexts.

#include "container_plan.h"

#include <cstdint>
#include <mutex>

#ifndef _WIN32
#define __stdcall  // the calling convention of ANGLE's functions on Windows
#endif

namespace axrb::hle {

// Whether there is an ANGLE to load; does not load it.
bool gles_present();
// An EGL or GLES function of the host; null without ANGLE. Loads it.
void* gles_function(const char* name);

// The Vulkan device ANGLE draws with (angle_vulkan.cpp).
struct AngleVulkan {
    uint64_t instance = 0, physical = 0, device = 0, queue = 0;  // VkInstance, ...
    uint32_t family = 0;
    uint32_t serial = 0;  // another one for every device: eglTerminate destroys it
};
// Makes ANGLE use the Vulkan loader of the rest of the runtime and ask its
// device for what OpenXR runtimes need of it. Before its first display.
bool angle_hook_vulkan(void* gles_module);
bool angle_vulkan(AngleVulkan* out);
// How it keeps ETC2 and EAC textures. Before the first display as well.
void angle_etc2_textures(Etc2Textures textures);
// Whether ANGLE's ETC2 and EAC textures are transcoded by the GPU, in front of
// the command buffer that has the upload.
bool angle_etc2_on_gpu();
// Held during everything done with ANGLE's queue, by it and by others.
std::recursive_mutex& angle_queue_lock();

}  // namespace axrb::hle
