// A build without the XR module (AXRB_HLE_XR=OFF): nothing shares images with
// ANGLE, so its Vulkan device, if it has one, is left alone (libgles.h).

#include "libgles.h"

namespace axrb::hle {

bool angle_hook_vulkan(void*) { return true; }
bool angle_vulkan(AngleVulkan*) { return false; }
void angle_etc2_textures(Etc2Textures) {}
bool angle_etc2_on_gpu() { return false; }
std::recursive_mutex& angle_queue_lock() {
    static std::recursive_mutex lock;
    return lock;
}

}  // namespace axrb::hle
