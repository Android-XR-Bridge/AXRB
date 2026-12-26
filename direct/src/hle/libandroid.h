#pragma once
// Objects of the HLE runtime's libandroid.so other host libraries use
// (Vulkan's VK_KHR_android_surface, EGL window surfaces), and its input
// queues (libandroid_input.cpp).

#include "hle.h"

#include "../platform/os.h"

#include <jni.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace axrb::hle {

// An ANativeWindow* handed to guest code (opaque to it).
struct NativeWindowHle {
    uint32_t magic = 0x4e57494e;  // "NWIN"
    std::atomic<int> refs{1};
    uint64_t surface = 0;  // JNI global reference to the android.view.Surface
    uint64_t handle = 0;   // Surface.mNativeObject
    std::atomic<int32_t> surface_width{0}, surface_height{0};
    int32_t width = 0, height = 0;  // setBuffersGeometry (0: the surface's)
    int32_t format = 1;             // AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM
    std::vector<uint8_t> pixels;    // ANativeWindow_lock buffer
    int32_t locked_width = 0, locked_height = 0;  // its size while locked
};

// The window of a Surface (0 if it has none), to be released.
uint64_t native_window_open(JNIEnv* env, jobject surface);
void native_window_release(uint64_t address);
// Null unless `address` is a live ANativeWindow*.
NativeWindowHle* native_window(uint64_t address);
void native_window_size(NativeWindowHle* window, int32_t* width, int32_t* height);
// The surface `handle` (Surface.mNativeObject) has another size now.
void native_window_resized(uint64_t handle, int32_t width, int32_t height);
// The window its swapchains show in (display.h), null for no such window.
void* native_window_host(uint64_t address, int32_t width, int32_t height);

// The configuration of the app's Java Resources, which AConfiguration_fromAssetManager tells. Fields as in
// android.content.res.Configuration, 0 for what it leaves undefined; the codes are ISO ones, empty for none.
struct AppConfiguration {
    std::string language, country;
    int32_t mcc, mnc, orientation, touchscreen, density, keyboard, navigation, smallest_dp, width_dp, height_dp, screen_layout, ui_mode;
};
void set_app_configuration(AppConfiguration configuration);

// The calling thread's looper (made when `prepare`), and descriptors on one.
// `host`, in place of a guest callback, gets the ALOOPER_EVENT_* that happened
// and returns whether to keep the descriptor.
struct Looper;
Looper* thread_looper(bool prepare);
void drop_thread_looper();
bool looper_add_fd(Looper* looper, int fd, int ident, int events, uint64_t callback, uint64_t data);
bool looper_add_host_fd(Looper* looper, int fd, int events, std::function<bool(GuestThread&, int happened)> host);
void looper_remove_fd(Looper* looper, int fd);

// Java's message loop waits for its own events, not for descriptors. A watch
// signals `wake` when the thread's looper has one ready, for the loop to call
// looper_run_ready(). Kept by the loop (looper_watch does nothing while there
// is one, or nothing to watch); dropping it ends the watch.
struct LooperWatch;
using SharedEvent = std::shared_ptr<std::remove_pointer_t<os::Event>>;  // closed with its last owner
void looper_watch(std::shared_ptr<LooperWatch>& watch, const SharedEvent& wake);
void looper_run_ready(GuestThread& thread, LooperWatch* watch);

void register_libandroid();
void register_libandroid_more();
void register_libandroid_input(HostLibrary& lib);

}  // namespace axrb::hle
