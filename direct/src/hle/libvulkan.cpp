// libvulkan.so of the HLE runtime: every Vulkan command is a host function
// that reads its arguments from the guest's registers (floats from s
// registers) and calls the host driver through vk_host.cpp, which translates
// the Android platform parts (surfaces, extensions, ASTC textures).
//
// Guest and host share memory and Vulkan's structure layouts, so handles and
// pointers pass unchanged; the commands run inside translated code.

#include "display.h"
#include "hle.h"
#include "libandroid.h"
#include "media/hardware_buffer_vulkan.h"

#include "../log.h"
#include "../vk_host.h"

#include <vector>

namespace axrb::hle {

namespace {

std::vector<uint64_t> g_trampolines;  // per command id
uint64_t g_get_instance_proc = 0, g_get_device_proc = 0;

constexpr uint32_t kInstanceLevel = 1, kDeviceLevel = 2;

uint64_t instance_proc(uint64_t instance, const char* name) {
    if (!name) return 0;
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) return g_get_instance_proc;
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return g_get_device_proc;
    const int id = vulkan_command_id(name);
    if (id < 0) return 0;
    // Without an instance only the global commands exist.
    if (!instance) {
        static const char* const global[] = {"vkCreateInstance", "vkEnumerateInstanceExtensionProperties",
                                             "vkEnumerateInstanceLayerProperties", "vkEnumerateInstanceVersion"};
        for (const char* g : global)
            if (std::strcmp(name, g) == 0) return g_trampolines[static_cast<size_t>(id)];
        return 0;
    }
    return vulkan_supported(static_cast<uint32_t>(id), instance, kInstanceLevel) ? g_trampolines[static_cast<size_t>(id)] : 0;
}

uint64_t device_proc(uint64_t device, const char* name) {
    if (!name) return 0;
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return g_get_device_proc;
    const int id = vulkan_command_id(name);
    if (id < 0) return 0;
    return vulkan_supported(static_cast<uint32_t>(id), device, kDeviceLevel) ? g_trampolines[static_cast<size_t>(id)] : 0;
}

bool window_size(uint64_t address, int32_t* width, int32_t* height) {
    NativeWindowHle* w = native_window(address);
    if (!w) return false;
    native_window_size(w, width, height);
    return true;
}

// The desktop's monitor may be faster than the display the app is told of,
// and nothing paces a swapchain whose window is not on the desktop.
struct PresentInfo {  // VkPresentInfoKHR
    uint32_t type;
    const void* next;
    uint32_t semaphore_count;
    const uint64_t* semaphores;
    uint32_t swapchain_count;
    const uint64_t* swapchains;
};
void present_turn(uint64_t info) {
    const auto* p = reinterpret_cast<const PresentInfo*>(info);
    if (!p || !p->swapchain_count) return;
    display_minimized_turn(p->swapchains[0]);
    display_frame_turn(p->swapchains[0]);
}

}  // namespace

void register_libvulkan() {
    use_background_pipelines();
    vulkan_init();
    offer_hardware_buffers_in_vulkan();
    use_background_astc_shader();
    set_android_window_lookup(&window_size);
    HostLibrary& lib = host_library("libvulkan.so");
    const uint32_t count = vulkan_command_count();
    g_trampolines.resize(count);
    const int present = display_info().kind != DisplayKind::kNone ? vulkan_command_id("vkQueuePresentKHR") : -1;
    for (uint32_t id = 0; id < count; ++id) {
        const uint32_t arity = vulkan_command_arity(id), floats = vulkan_command_floats(id), narrow = vulkan_command_narrow(id);
        g_trampolines[id] = host_trampoline(std::string("vulkan:") + vulkan_command_name(id), [id, arity, floats, narrow, hook = hardware_buffer_hook(vulkan_command_name(id)), paced = static_cast<int>(id) == present](HostCall& c) {
            Args args(c);
            uint64_t slots[24] = {};
            for (uint32_t i = 0; i < arity && i < 24; ++i) {
                if (floats & (1u << i)) {
                    const float f = args.next_float();
                    uint32_t bits;
                    std::memcpy(&bits, &f, 4);
                    slots[i] = bits;
                } else {
                    // VK_WHOLE_SIZE and handles use all 64 bits; 32-bit values only the low half.
                    slots[i] = args.next_int();
                    if (narrow & (1u << i)) slots[i] &= 0xffffffffull;
                }
            }
            if (paced) present_turn(slots[1]);
            c.ret(hook ? hook(slots) : vulkan_call(id, slots));
        }, HostCallMode::InJit);
        // Android's libvulkan exports the core commands directly.
        lib.alias(vulkan_command_name(id), g_trampolines[id]);
    }
    lib.fn<&instance_proc>("vkGetInstanceProcAddr");
    lib.fn<&device_proc>("vkGetDeviceProcAddr");
    g_get_instance_proc = lib.lookup("vkGetInstanceProcAddr");
    g_get_device_proc = lib.lookup("vkGetDeviceProcAddr");
    LOGI("vulkan", "libvulkan.so: %u commands", count);
}

}  // namespace axrb::hle
