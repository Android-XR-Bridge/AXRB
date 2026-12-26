#pragma once

#include <cstdint>
#include <functional>

namespace axrb {

// Registers the host functions behind the guest's libvulkan.so ("vk.*").
void vulkan_init();

// The HLE runtime's way of handling textures, which the ART-based mode and the
// emulator do not share (runtime/vulkan/texture/hle_textures.h, set in
// vk_texture.cpp). Called once before the first Vulkan call.
void configure_hle_textures();

// Activates AXRB's GPU-share layer (VK_LAYER_AXRB_gpu_share) for the host
// instances, from AXRB_GPU_LAYER_DIR or gpu\ beside the executable, unless
// AXRB_GPU_SHARE=0. Must run before the first Vulkan call. True if active.
bool vulkan_prepare_gpu_share();

// Graphics pipelines the driver would have to compile are compiled on threads
// of ours while the app goes on (vk_pipelines.h). Off unless this is called
// before vulkan_init(). AXRB_DIRECT_BACKGROUND_PIPELINES=0 keeps it off, another
// number is that of the threads.
void use_background_pipelines();

// The command table, for the HLE runtime's libvulkan.so (hle/libvulkan.cpp),
// which calls commands with arguments read straight from guest registers.
uint32_t vulkan_command_count();
const char* vulkan_command_name(uint32_t id);
uint32_t vulkan_command_arity(uint32_t id);
uint32_t vulkan_command_floats(uint32_t id);  // bit i: parameter i is a float
uint32_t vulkan_command_narrow(uint32_t id);  // bit i: parameter i is a 32-bit integer
int vulkan_command_id(const char* name);       // -1 if unknown
// Runs a command (AXRB's override, or the host driver's), arguments as 64-bit slots.
uint64_t vulkan_call(uint32_t id, const uint64_t* args);
// Whether the host has the command for this instance (level 1) or device (level 2).
bool vulkan_supported(uint32_t id, uint64_t handle, uint32_t level);
// Instance and device creation with the guest's create info translated for the
// host, through `create` (an XR runtime's xrCreateVulkan*KHR): it receives the
// host VkInstanceCreateInfo/VkDeviceCreateInfo and returns a VkResult after
// writing *out. The new instance becomes one commands are resolved through.
int32_t vulkan_create_instance_with(const void* guest_info, const std::function<int32_t(const void* host_info)>& create, uint64_t* out);
int32_t vulkan_create_device_with(uint64_t physical_device, const void* guest_info,
                                  const std::function<int32_t(const void* host_info)>& create, uint64_t* out);
// The host loader's vkGetInstanceProcAddr (for XrVulkan*CreateInfoKHR).
void* vulkan_host_get_instance_proc_addr();
// An instance made with that, by ANGLE: host commands are also resolved through
// it while the app has none of its own. 0 when it is gone.
void vulkan_use_other_instance(uint64_t instance);
// The physical device of a device the app made, 0 for others.
uint64_t vulkan_physical_device(uint64_t device);
// The family and index of one of its queues; false: not one it was created with.
bool vulkan_find_queue(uint64_t device, uint64_t queue, uint32_t* family, uint32_t* index);
// The shader for ASTC textures is compiled on a thread instead of in
// vkCreateDevice (vk_texture.h). Off unless this is called before the first
// Vulkan call; AXRB_DIRECT_BACKGROUND_ASTC_SHADER=0 keeps it off.
void use_background_astc_shader();
// An extension that the caller of vulkan_call implements where the host does not.
void emulate_vulkan_device_extension(const char* name, uint32_t version);
// How vkCreateAndroidSurfaceKHR finds an ANativeWindow's size (HLE windows).
void set_android_window_lookup(bool (*lookup)(uint64_t window, int32_t* width, int32_t* height));
// Where its swapchains show: the HWND for an ANativeWindow of that size.
// Without one, a window of window.h.
void set_android_window_host(void* (*host)(uint64_t window, int32_t width, int32_t height));

}  // namespace axrb
