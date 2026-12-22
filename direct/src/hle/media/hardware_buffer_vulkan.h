#pragma once
// AHardwareBuffers in Vulkan (VK_ANDROID_external_memory_android_hardware_buffer
// and VK_EXT_queue_family_foreign, from the Vulkan specification): what players
// of video use to draw a decoded picture without copying it.
//
// The host driver knows nothing of them. An imported image is a linear one in
// memory the CPU sees, which the buffer keeps up to date (HardwareBufferHle's
// mirrors). Pictures of video are R, G, B, A there already: the format of theirs
// is an external one, whose conversion apps leave to a sampler, and that
// conversion is then none.

#include <cstdint>

namespace axrb::hle {

using VulkanHook = uint64_t (*)(const uint64_t* args);

// Tells vk_host.cpp which extensions there are.
void offer_hardware_buffers_in_vulkan();
// What replaces a command of the host's; null for most.
VulkanHook hardware_buffer_hook(const char* command);

}  // namespace axrb::hle
