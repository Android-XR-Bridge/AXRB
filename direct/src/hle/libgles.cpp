// libEGL.so, libGLESv1_CM.so, libGLESv2.so and libGLESv3.so of the HLE
// runtime: OpenGL ES by the host's ANGLE (libEGL and libGLESv2, which draw with
// Vulkan or Direct3D 11 on Windows and with Metal on macOS).
//
// Guest and host share memory and every type's layout, so a command only moves
// its arguments from the guest's registers to the host's
// (generated/gles_commands.inc). By hand: finding the display, windows
// (ANativeWindow to HWND or CAMetalLayer), Android's own EGL attributes and extensions, and
// the display's pace.
//
// Without ANGLE there is no EGL display: apps that look for one get
// EGL_NO_DISPLAY. Where the display shows nothing (a headset app's), windows
// are surfaces in memory; what the headset shows are OpenXR's images
// (xr/gles_session.cpp).

#include "libgles.h"

#include "display.h"
#include "gles_buffers.h"
#include "gles_streams.h"
#include "hle.h"
#include "jni_util.h"
#include "libandroid.h"
#include "video_texture.h"
#include "media/surface_queue.h"

#include "../kernel.h"
#include "../log.h"
#include "../platform/host_fs.h"
#include "../platform/os.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace axrb::hle {

namespace {

struct Command {
    const char* name;
    uint8_t arity;
    uint32_t floats;  // bit per argument
    bool boolean;     // returns a GLboolean, 8 bits
    uint32_t wide;    // bit per argument of 64 bits
};
constexpr Command kCommands[] = {
#include "generated/gles_commands.inc"
};
constexpr size_t kCount = std::size(kCommands);

const Command* find_command(const std::string& name) {
    const auto* end = kCommands + kCount;
    const auto* at = std::lower_bound(kCommands, end, name, [](const Command& c, const std::string& n) { return n.compare(c.name) > 0; });
    return at != end && name == at->name ? at : nullptr;
}

// --- the host's library ---------------------------------------------------------------

struct Angle {
    void *egl = nullptr, *gles = nullptr;
    void*(__stdcall* get_proc)(const char*) = nullptr;

    void* find(const char* name) const {
        if (!get_proc) return nullptr;
        if (void* p = os::library_symbol(std::strncmp(name, "egl", 3) == 0 ? egl : gles, name)) return p;
        return get_proc(name);
    }
};

#if defined(_WIN32)
constexpr wchar_t kEglFile[] = L"\\libEGL.dll", kGlesFile[] = L"\\libGLESv2.dll";
#elif defined(__APPLE__)
constexpr wchar_t kEglFile[] = L"/libEGL.dylib", kGlesFile[] = L"/libGLESv2.dylib";
#else
constexpr wchar_t kEglFile[] = L"/libEGL.so", kGlesFile[] = L"/libGLESv2.so";
#endif

// AXRB_ANGLE_DIR, `angle` beside the program, or the Android SDK's emulator;
// on macOS also a browser that has one with Metal.
std::vector<std::wstring> angle_directories() {
    std::vector<std::wstring> out;
    const auto add = [&](const wchar_t* variable, const wchar_t* below) {
        if (const std::wstring p = os::environment(variable); !p.empty()) out.push_back(p + below);
    };
    add(L"AXRB_ANGLE_DIR", L"");
    out.push_back(os::program_directory() + L"angle");
    add(L"ANDROID_SDK_ROOT", L"/emulator/lib64/gles_angle");
    add(L"ANDROID_HOME", L"/emulator/lib64/gles_angle");
#if defined(_WIN32)
    add(L"LOCALAPPDATA", L"/Android/Sdk/emulator/lib64/gles_angle");
#elif defined(__APPLE__)
    add(L"HOME", L"/Library/Android/sdk/emulator/lib64/gles_angle");
    add(L"HOME", L"/Library/Application Support/AXRB-Emulatorless Runtime/hle-deps/angle");
    out.push_back(os::program_directory() + L"../angle");
    out.push_back(L"/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/Versions/Current/Libraries");
    out.push_back(L"/Applications/Microsoft Edge.app/Contents/Frameworks/Microsoft Edge Framework.framework/Versions/Current/Libraries");
    out.push_back(L"/Applications/Chromium.app/Contents/Frameworks/Chromium Framework.framework/Versions/Current/Libraries");
#endif
    return out;
}
bool has_angle(const std::wstring& directory) { return os::path_exists(directory + kEglFile) && os::path_exists(directory + kGlesFile); }

// With the libraries beside it found first.
void* open_library(const std::wstring& path, std::string& error) {
#ifdef _WIN32
    void* const library = LoadLibraryExW(os::full_path(path).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!library) error = "error " + std::to_string(GetLastError());
    return library;
#else
    return os::library_open(path, &error);
#endif
}

const Angle& angle() {
    static const Angle loaded = [] {
        Angle a;
        for (const auto& directory : angle_directories()) {
            if (!has_angle(directory)) continue;
            std::string error;
            a.gles = open_library(directory + kGlesFile, error);
            a.egl = a.gles ? open_library(directory + kEglFile, error) : nullptr;
            if (a.egl) a.get_proc = reinterpret_cast<decltype(a.get_proc)>(os::library_symbol(a.egl, "eglGetProcAddress"));
            if (a.get_proc) {
                if (!angle_hook_vulkan(a.gles)) LOGW("gles", "ANGLE's Vulkan device is not shared: no OpenXR for OpenGL ES apps");
                LOGI("gles", "ANGLE from %s", narrow(directory).c_str());
                return a;
            }
            LOGW("gles", "cannot load ANGLE from %s (%s)", narrow(directory).c_str(), error.c_str());
            a = Angle{};
        }
        LOGW("gles", "OpenGL ES needs ANGLE: put %s and %s into `angle` beside the program or set AXRB_ANGLE_DIR", narrow(kEglFile + 1).c_str(), narrow(kGlesFile + 1).c_str());
        return a;
    }();
    return loaded;
}

bool available() {
    return angle().get_proc != nullptr;
}

// --- calls ---------------------------------------------------------------------------------

constexpr size_t kMaxArguments = 18;

#ifdef _WIN32
// The Windows x64 convention numbers registers by position, whatever the type,
// and the caller removes the stack arguments: one signature per pattern of
// floats among the first four fits every command, and one with fewer
// arguments ignores the rest. A float on the stack is the low half of a word.
template <int kFloats, size_t... I>
uint64_t call_with(void* function, const uint64_t* a, std::index_sequence<I...>) {
    auto pick = [&]<size_t N>() {
        if constexpr (N < 4 && (kFloats >> N & 1)) {
            float f;
            std::memcpy(&f, &a[N], 4);
            return f;
        } else {
            return a[N];
        }
    };
    using Function = uint64_t(__stdcall*)(decltype(pick.template operator()<I>())...);
    return reinterpret_cast<Function>(function)(pick.template operator()<I>()...);
}

using Caller = uint64_t (*)(void*, const uint64_t*);
template <int kFloats>
uint64_t caller(void* function, const uint64_t* a) {
    return call_with<kFloats>(function, a, std::make_index_sequence<kMaxArguments>());
}
template <int... F>
constexpr std::array<Caller, 16> callers(std::integer_sequence<int, F...>) {
    return {&caller<F>...};
}
constexpr std::array<Caller, 16> kCallers = callers(std::make_integer_sequence<int, 16>());
uint64_t call_command(void* function, const Command& c, const uint64_t* slots) { return kCallers[c.floats & 15](function, slots); }
#else
// System V and arm64 count integer and floating-point registers apart, and the
// caller removes what is on the stack: one signature that fills all of them
// fits every command. A float is the low half of its register. On the stack
// each argument has eight bytes, except that Apple's arm64 packs them.
uint64_t call_command(void* function, const Command& c, const uint64_t* slots) {
#if defined(__aarch64__)
    constexpr size_t kIntegers = 8;
#else
    constexpr size_t kIntegers = 6;
#endif
    uint64_t i[8] = {}, stack[kMaxArguments] = {};
    double f[8] = {};
    size_t ints = 0, floats = 0, bytes = 0;
    for (uint32_t n = 0; n < c.arity; ++n) {
        if (c.floats >> n & 1 && floats < 8) {
            std::memcpy(&f[floats++], &slots[n], 8);
        } else if (!(c.floats >> n & 1) && ints < kIntegers) {
            i[ints++] = slots[n];
        } else {
#if defined(__APPLE__) && defined(__aarch64__)
            const size_t size = c.wide >> n & 1 ? 8 : 4;
#else
            const size_t size = 8;
#endif
            bytes = (bytes + size - 1) & ~(size - 1);
            std::memcpy(reinterpret_cast<uint8_t*>(stack) + bytes, &slots[n], size);
            bytes += size;
        }
    }
#if defined(__aarch64__)
#define AXRB_INTEGERS uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t
#define AXRB_INTEGER_VALUES i[0], i[1], i[2], i[3], i[4], i[5], i[6], i[7]
#else
#define AXRB_INTEGERS uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t
#define AXRB_INTEGER_VALUES i[0], i[1], i[2], i[3], i[4], i[5]
#endif
    using Function = uint64_t (*)(AXRB_INTEGERS, double, double, double, double, double, double, double, double, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    return reinterpret_cast<Function>(function)(AXRB_INTEGER_VALUES, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], stack[0], stack[1],
                                                stack[2], stack[3], stack[4], stack[5], stack[6], stack[7], stack[8], stack[9], stack[10],
                                                stack[11]);
#undef AXRB_INTEGERS
#undef AXRB_INTEGER_VALUES
}
#endif

// The host's function for a command, looked up once.
void* host_function(size_t index) {
    static std::atomic<void*> found[kCount];
    static std::atomic<bool> looked[kCount];
    if (looked[index].load(std::memory_order_acquire)) return found[index].load(std::memory_order_relaxed);
    void* p = available() ? angle().find(kCommands[index].name) : nullptr;
    if (!p) LOGW("gles", "%s is not available", kCommands[index].name);
    found[index].store(p, std::memory_order_relaxed);
    looked[index].store(true, std::memory_order_release);
    return p;
}

void* own_function(size_t index);  // defined with kOwn

uint64_t command_trampoline(const Command& c) {
    const auto index = static_cast<size_t>(&c - kCommands);
    return host_trampoline(std::string("gles:") + c.name, [index](HostCall& call) {
        const Command& command = kCommands[index];
        void* function = own_function(index);
        if (!function) function = host_function(index);
        if (!function) return call.ret(0);
        Args args(call);
        uint64_t slots[kMaxArguments] = {};
        for (uint32_t i = 0; i < command.arity; ++i) {
            if (command.floats >> i & 1) {
                const float f = args.next_float();
                std::memcpy(&slots[i], &f, 4);
            } else {
                slots[i] = args.next_int();
            }
        }
        const uint64_t result = call_command(function, command, slots);
        call.ret(command.boolean ? result & 0xff : result);
    }, HostCallMode::InJit);
}

template <typename F>
F egl(const char* name) {
    return reinterpret_cast<F>(available() ? angle().find(name) : nullptr);
}
using Handle = uint64_t;
#define EGL(name, result, ...) \
    static const auto name = egl<result(__stdcall*)(__VA_ARGS__)>(#name)

// --- EGL -------------------------------------------------------------------------------------

constexpr int kNone = 0x3038;
constexpr int kBadNativeWindow = 0x300B, kNotInitialized = 0x3001, kSuccess = 0x3000;

thread_local int t_error = 0;  // of a call that did not reach the host

int eglGetError_() {
    if (t_error) return std::exchange(t_error, 0);
    EGL(eglGetError, int);
    return eglGetError ? eglGetError() : kNotInitialized;
}

StreamBuffers g_streams;
bool g_change_usage = false;  // set with the display

// Whether this ANGLE has static buffers where the processor cannot write
// (gles_streams.h). With Vulkan, unless its own switch for it says otherwise,
// which is on for integrated GPUs.
bool usage_matters(Handle display) {
    const char* setting = std::getenv("AXRB_DIRECT_GLES_STREAMS");
    if (setting && setting[0] == '0') return false;
    EGL(eglQueryDisplayAttribANGLE, unsigned, Handle, int, int64_t*);
    EGL(eglQueryStringiANGLE, const char*, Handle, int, int);
    int64_t count = 0;
    if (!eglQueryDisplayAttribANGLE || !eglQueryStringiANGLE || !(eglQueryDisplayAttribANGLE(display, 0x3465, &count) & 1)) return false;
    for (int i = 0; i < count; ++i) {
        const char *name = eglQueryStringiANGLE(display, 0x3460, i), *status = eglQueryStringiANGLE(display, 0x3464, i);
        if (name && status && !std::strcmp(name, "preferDeviceLocalMemoryHostVisible")) return !std::strcmp(status, "disabled");
    }
    return false;
}
// Until 2.1.25992, ANGLE with Vulkan keeps the samplers of all contexts in one
// table and guards it only among contexts that share objects
// (https://anglebug.com/440364873). Textures in two others, on two threads,
// soon end the process.
bool g_take_turns = false;  // set with the display
bool must_take_turns(Handle display) {
    const char* setting = std::getenv("AXRB_DIRECT_GLES_TAKE_TURNS");
    if (setting && setting[0] == '0') return false;
    EGL(eglQueryString, const char*, Handle, int);
    const char *version = eglQueryString ? eglQueryString(display, 0x3054) : nullptr, *extensions = version ? eglQueryString(display, 0x3055) : nullptr;
    int revision = 0;
    if (const char* angle = version ? std::strstr(version, "ANGLE 2.1.") : nullptr) revision = std::atoi(angle + 10);
    return revision < 25992 && extensions && std::strstr(extensions, "EGL_ANGLE_display_semaphore_share_group");
}

// The one display, initialized with the first ANGLE backend that works here.
Handle open_display() {
    static const Handle opened = [] {
        EGL(eglGetPlatformDisplay, Handle, unsigned, void*, const int64_t*);  // EGLAttrib is a pointer's size
        EGL(eglInitialize, unsigned, Handle, int*, int*);
        EGL(eglQueryString, const char*, Handle, int);
        if (!eglGetPlatformDisplay || !eglInitialize) return Handle{0};
        constexpr int kPlatformAngle = 0x3202, kType = 0x3203, kVulkan = 0x3450, kD3d11 = 0x3208, kMetal = 0x3489, kEnable = 0x3466;
        // GL_EXT_multisampled_render_to_texture, which every headset's driver has.
        static const char* const enable[] = {"enableMultisampledRenderToTexture", "allowMultisampledRenderToTextureEmulation", nullptr};
#if defined(_WIN32)
        const std::pair<int, const char*> backends[] = {{kVulkan, "Vulkan"}, {kD3d11, "Direct3D 11"}};
#elif defined(__APPLE__)
        const std::pair<int, const char*> backends[] = {{kMetal, "Metal"}};
#else
        const std::pair<int, const char*> backends[] = {{kVulkan, "Vulkan"}};
#endif
        for (const auto& [type, name] : backends) {
            const int64_t attributes[] = {kType, type, kEnable, reinterpret_cast<int64_t>(enable), kNone};
            const Handle display = eglGetPlatformDisplay(kPlatformAngle, nullptr, attributes);
            int major = 0, minor = 0;
            if (!display || !(eglInitialize(display, &major, &minor) & 1)) continue;
            LOGI("gles", "EGL %d.%d on %s: %s", major, minor, name, eglQueryString ? eglQueryString(display, 0x3054) : "");
            g_change_usage = type == kVulkan && usage_matters(display);
            g_take_turns = type == kVulkan && must_take_turns(display);
            return display;
        }
        LOGW("gles", "ANGLE has no display here");
        return Handle{0};
    }();
    if (!opened) t_error = kNotInitialized;
    return opened;
}
Handle eglGetDisplay_(uint64_t) { return open_display(); }
Handle eglGetPlatformDisplay_(unsigned, uint64_t, uint64_t) { return open_display(); }

// Attributes that only Android's EGL knows; a config has them all here.
constexpr int kRecordable = 0x3142, kFramebufferTarget = 0x3147, kSurfaceType = 0x3033, kPreservedBit = 0x0400;
bool android_only(int attribute) { return attribute == kRecordable || attribute == kFramebufferTarget; }

template <typename T>
std::vector<int> host_attributes(const T* list) {
    std::vector<int> out;
    for (; list && *list != kNone; list += 2) {
        const int name = static_cast<int>(list[0]);
        int value = static_cast<int>(list[1]);
        if (android_only(name)) continue;
        if (name == kSurfaceType) value &= ~kPreservedBit;  // no backend keeps the last frame
        out.push_back(name);
        out.push_back(value);
    }
    out.push_back(kNone);
    return out;
}

unsigned eglChooseConfig_(Handle display, const int* attributes, uint64_t* configs, int size, int* count) {
    EGL(eglChooseConfig, unsigned, Handle, const int*, uint64_t*, int, int*);
    return eglChooseConfig ? eglChooseConfig(display, host_attributes(attributes).data(), configs, size, count) : 0;
}

unsigned eglGetConfigAttrib_(Handle display, Handle config, int attribute, int* value) {
    EGL(eglGetConfigAttrib, unsigned, Handle, Handle, int, int*);
    if (!eglGetConfigAttrib) return 0;
    constexpr int kNativeVisualId = 0x302E, kRedSize = 0x3024, kAlphaSize = 0x3021;
    if (value && android_only(attribute)) {
        *value = 1;
        return 1;
    }
    if (value && attribute == kNativeVisualId) {  // the format for ANativeWindow_setBuffersGeometry
        int red = 8, alpha = 8;
        if (!(eglGetConfigAttrib(display, config, kRedSize, &red) & 1)) return 0;
        eglGetConfigAttrib(display, config, kAlphaSize, &alpha);
        *value = red == 5 ? 4 : red == 16 ? 0x16 : red == 10 ? 0x2b : alpha ? 1 : 2;
        return 1;
    }
    return eglGetConfigAttrib(display, config, attribute, value);
}

std::mutex g_surfaces_lock;
struct Paced {
    uint64_t producer;
    // Of one whose pictures a queue takes; else 0.
    uint64_t queue = 0;
    uint32_t width = 0, height = 0;
    int64_t time_ns = 0;  // eglPresentationTimeANDROID, of the next picture
};
std::map<Handle, Paced> g_surfaces;  // of windows
std::atomic<int> g_swap_interval{1};

Handle create_window_surface(Handle display, Handle config, uint64_t window, std::vector<int> attributes) {
    EGL(eglCreateWindowSurface, Handle, Handle, Handle, void*, const int*);
    NativeWindowHle* w = native_window(window);
    int32_t width = 0, height = 0;
    native_window_size(w, &width, &height);
    const bool queue = w && w->handle && surface_queue(w->handle);
    if (w && w->width > 0 && w->height > 0 && queue) width = w->width, height = w->height;  // ANativeWindow_setBuffersGeometry
    if (queue || (w && display_info().kind == DisplayKind::kNone)) {
        EGL(eglCreatePbufferSurface, Handle, Handle, Handle, const int*);
        const int size[] = {0x3057, std::max(width, 1), 0x3056, std::max(height, 1), kNone};
        const Handle surface = eglCreatePbufferSurface ? eglCreatePbufferSurface(display, config, size) : 0;
        if (queue && surface) {
            std::lock_guard<std::mutex> held(g_surfaces_lock);
            g_surfaces[surface] = {0, w->handle, static_cast<uint32_t>(size[1]), static_cast<uint32_t>(size[3])};
        }
        return surface;
    }
    void* host = w && eglCreateWindowSurface ? native_window_host(window, width, height) : nullptr;
    if (!host) {
        t_error = kBadNativeWindow;
        return 0;
    }
    if (w->width > 0 && w->height > 0) {  // ANativeWindow_setBuffersGeometry: scaled to the window
        constexpr int kFixedSize = 0x3201, kWidth = 0x3057, kHeight = 0x3056;
        attributes.pop_back();
        attributes.insert(attributes.end(), {kFixedSize, 1, kWidth, w->width, kHeight, w->height, kNone});
    }
    const Handle surface = eglCreateWindowSurface(display, config, host, attributes.data());
    LOGI("gles", "window surface %dx%d: %s", width, height, surface ? "ok" : "failed");
    if (surface) {
        std::lock_guard<std::mutex> held(g_surfaces_lock);
        g_surfaces[surface] = {w->handle ? w->handle : window};
    }
    return surface;
}
Handle eglCreateWindowSurface_(Handle display, Handle config, uint64_t window, const int* attributes) {
    return create_window_surface(display, config, window, host_attributes(attributes));
}
// Takes EGLAttrib, which is a pointer's size.
Handle eglCreatePlatformWindowSurface_(Handle display, Handle config, const uint64_t* window, const int64_t* attributes) {
    return create_window_surface(display, config, reinterpret_cast<uint64_t>(window), host_attributes(attributes));
}
Handle eglCreatePbufferSurface_(Handle display, Handle config, const int* attributes) {
    EGL(eglCreatePbufferSurface, Handle, Handle, Handle, const int*);
    return eglCreatePbufferSurface ? eglCreatePbufferSurface(display, config, host_attributes(attributes).data()) : 0;
}
unsigned eglDestroySurface_(Handle display, Handle surface) {
    EGL(eglDestroySurface, unsigned, Handle, Handle);
    {
        std::lock_guard<std::mutex> held(g_surfaces_lock);
        g_surfaces.erase(surface);
    }
    return eglDestroySurface ? eglDestroySurface(display, surface) : 0;
}

unsigned eglSwapInterval_(Handle display, int interval) {
    EGL(eglSwapInterval, unsigned, Handle, int);
    g_swap_interval = interval;
    // The display's pace holds, not that of the monitor (display_frame_turn).
    return eglSwapInterval ? eglSwapInterval(display, 0) : 0;
}
unsigned eglSwapBuffers_(Handle display, Handle surface) {
    EGL(eglSwapBuffers, unsigned, Handle, Handle);
    if (!eglSwapBuffers) return 0;
    Paced s{};
    {
        std::lock_guard<std::mutex> held(g_surfaces_lock);
        const auto it = g_surfaces.find(surface);
        if (it != g_surfaces.end()) s = it->second;
    }
    if (s.queue) {
        if (auto picture = gles_read_surface(s.width, s.height, s.time_ns ? s.time_ns : monotonic_ns())) surface_present(s.queue, std::move(picture));
    } else if (g_swap_interval > 0 && s.producer) {
        display_minimized_turn(s.producer);
        display_frame_turn(s.producer);
    }
    return eglSwapBuffers(display, surface);
}
unsigned eglSwapBuffersWithDamage_(Handle display, Handle surface, uint64_t, int) { return eglSwapBuffers_(display, surface); }

// Frames are shown when they are due; buffers have no fences or damage to set.
unsigned eglPresentationTimeANDROID_(Handle, Handle surface, int64_t time) {
    std::lock_guard<std::mutex> held(g_surfaces_lock);
    if (const auto it = g_surfaces.find(surface); it != g_surfaces.end()) it->second.time_ns = time;
    return 1;
}
unsigned eglSetDamageRegionKHR_(Handle, Handle, uint64_t, int) { return 1; }

// Android's extensions that are done here.
const char* eglQueryString_(Handle display, int name) {
    EGL(eglQueryString, const char*, Handle, int);
    const char* text = eglQueryString ? eglQueryString(display, name) : nullptr;
    if (!display || name != 0x3055 || !text) return text;
    static const std::string all = std::string(text) + " EGL_ANDROID_get_native_client_buffer EGL_ANDROID_image_native_buffer EGL_ANDROID_presentation_time";
    return all.c_str();
}
uint64_t eglGetNativeClientBufferANDROID_(uint64_t buffer) { return buffer; }
Handle create_image(const char* name, Handle display, Handle context, unsigned target, uint64_t buffer, const void* attributes) {
    if (target == kEglNativeBuffer) {
        const Handle image = gles_buffer_image(display, buffer);
        if (!image) t_error = 0x300C;  // EGL_BAD_PARAMETER
        return image;
    }
    const auto next = egl<Handle(__stdcall*)(Handle, Handle, unsigned, uint64_t, const void*)>(name);
    return next ? next(display, context, target, buffer, attributes) : 0;
}
Handle eglCreateImageKHR_(Handle display, Handle context, unsigned target, uint64_t buffer, const void* attributes) {
    return create_image("eglCreateImageKHR", display, context, target, buffer, attributes);
}
Handle eglCreateImage_(Handle display, Handle context, unsigned target, uint64_t buffer, const void* attributes) {
    return create_image("eglCreateImage", display, context, target, buffer, attributes);
}
unsigned eglDestroyImageKHR_(Handle display, Handle image) {
    if (gles_buffer_image_is(image) && (image >> 63)) {
        gles_buffer_image_destroyed(image);
        return 1;
    }
    EGL(eglDestroyImageKHR, unsigned, Handle, Handle);
    const unsigned done = eglDestroyImageKHR ? eglDestroyImageKHR(display, image) : 0;
    if (done & 1) gles_buffer_image_destroyed(image);
    return done;
}
unsigned host_texture_target(unsigned target) { return AXRB_GLES_EXTERNAL_AS_2D && target == 0x8D65 ? 0x0DE1 : target; }

void glEGLImageTargetTexture2DOES_(unsigned target, Handle image) {
    EGL(glEGLImageTargetTexture2DOES, void, unsigned, Handle);
    gles_buffer_image_used(image);
    if (gles_buffer_image_is(image) && (image >> 63)) {
        gles_buffer_image_upload(image, target);
        return;
    }
    if (glEGLImageTargetTexture2DOES) glEGLImageTargetTexture2DOES(host_texture_target(target), image);
}
void glEGLImageTargetTexStorageEXT_(unsigned target, Handle image, const int* attributes) {
    EGL(glEGLImageTargetTexStorageEXT, void, unsigned, Handle, const int*);
    gles_buffer_image_used(image);
    if (glEGLImageTargetTexStorageEXT) glEGLImageTargetTexStorageEXT(target, image, attributes);
}

bool is_etc2(int format) { return format == 0x8D64 || (format >= 0x9270 && format <= 0x9279); }  // or EAC

// ANGLE frees deleted textures and used upload buffers after a certain amount of
// uploads. With angle_etc2_on_gpu it sees only the small blocks, and an app that
// never waits for the GPU, as without a window, would hold gigabytes. ANGLE also
// does it when it is asked for a fence. This does not wait for the fence.
void uploaded(int size) {
    EGL(eglGetCurrentDisplay, Handle, void);
    EGL(eglCreateSyncKHR, Handle, Handle, unsigned, const int*);
    EGL(eglClientWaitSyncKHR, int, Handle, Handle, int, uint64_t);
    EGL(eglDestroySyncKHR, unsigned, Handle, Handle);
    constexpr int64_t kOften = 4 << 20;  // blocks of up to 32 MB of pixels
    thread_local int64_t bytes = 0;
    if ((bytes += size) < kOften || !eglCreateSyncKHR || !eglClientWaitSyncKHR || !eglDestroySyncKHR) return;
    bytes = 0;
    const Handle display = eglGetCurrentDisplay();
    if (const Handle fence = eglCreateSyncKHR(display, 0x30F9, nullptr)) {  // EGL_SYNC_FENCE_KHR
        eglClientWaitSyncKHR(display, fence, 0, 0);
        eglDestroySyncKHR(display, fence);
    }
}

// ETC2 and EAC blocks in a pixel buffer object, while the GPU transcodes them
// (angle_etc2_on_gpu): ANGLE would leave them there for its command buffer to
// copy, which may also have what writes them. So they are read here, as ANGLE
// does to decode them.
template <typename Upload>
void with_blocks(unsigned format, int size, const void* data, const Upload& upload) {
    EGL(glGetString, const char*, unsigned);
    EGL(glGetError, unsigned, void);
    EGL(glGetIntegerv, void, unsigned, int*);
    EGL(glGetBufferParameteriv, void, unsigned, unsigned, int*);
    EGL(glGetBufferParameteri64v, void, unsigned, unsigned, int64_t*);
    EGL(glGenBuffers, void, int, int*);
    EGL(glDeleteBuffers, void, int, const int*);
    EGL(glBindBuffer, void, unsigned, int);
    EGL(glBufferData, void, unsigned, int64_t, const void*, unsigned);
    EGL(glCopyBufferSubData, void, unsigned, unsigned, int64_t, int64_t, int64_t);
    EGL(glMapBufferRange, void*, unsigned, int64_t, int64_t, unsigned);
    EGL(glUnmapBuffer, uint8_t, unsigned);
    constexpr unsigned kUnpack = 0x88EC, kUnpackBinding = 0x88EF, kSize = 0x8764, kMapped = 0x88BC, kRead = 1;
    int buffer = 0;
    if (is_etc2(static_cast<int>(format)) && size > 0 && angle_etc2_on_gpu()) {
        const char* version = glGetString(0x1F02);  // "OpenGL ES 3.1.0 (...", or "OpenGL ES-CM 1.1..."
        if (version && std::strncmp(version, "OpenGL ES ", 10) == 0 && version[10] >= '3') glGetIntegerv(kUnpackBinding, &buffer);
        uploaded(size);
    }
    if (!buffer) return upload(data);
    int64_t bytes = 0;
    int mapped = 0;
    glGetBufferParameteri64v(kUnpack, kSize, &bytes);
    glGetBufferParameteriv(kUnpack, kMapped, &mapped);
    const auto offset = reinterpret_cast<int64_t>(data);
    if (mapped || offset < 0 || offset > bytes - size) return upload(data);  // for its errors
    if (const void* blocks = glMapBufferRange(kUnpack, offset, size, kRead)) {
        glBindBuffer(kUnpack, 0);
        upload(blocks);
        glBindBuffer(kUnpack, buffer);
        glUnmapBuffer(kUnpack);
        return;
    }
    // One of glBufferStorageEXT that may not be read (GL_INVALID_OPERATION): by way of one that may.
    while (glGetError()) {}
    int copy = 0;
    glGenBuffers(1, &copy);
    glBindBuffer(kUnpack, copy);
    glBufferData(kUnpack, size, nullptr, 0x88E1);  // GL_STREAM_READ
    constexpr unsigned kSource = 0x8F36;           // GL_COPY_READ_BUFFER, and its binding
    int source = 0;
    glGetIntegerv(kSource, &source);
    glBindBuffer(kSource, buffer);
    glCopyBufferSubData(kSource, kUnpack, offset, 0, size);
    glBindBuffer(kSource, source);
    if (const void* blocks = glMapBufferRange(kUnpack, 0, size, kRead)) {
        glBindBuffer(kUnpack, 0);
        upload(blocks);
    }
    glBindBuffer(kUnpack, buffer);
    glDeleteBuffers(1, &copy);
}
void glCompressedTexImage2D_(unsigned target, int level, unsigned format, int width, int height, int border, int size, const void* data) {
    EGL(glCompressedTexImage2D, void, unsigned, int, unsigned, int, int, int, int, const void*);
    if (!glCompressedTexImage2D) return;
    with_blocks(format, size, data, [&](const void* p) { glCompressedTexImage2D(target, level, format, width, height, border, size, p); });
}
void glCompressedTexSubImage2D_(unsigned target, int level, int x, int y, int width, int height, unsigned format, int size, const void* data) {
    EGL(glCompressedTexSubImage2D, void, unsigned, int, int, int, int, int, unsigned, int, const void*);
    if (!glCompressedTexSubImage2D) return;
    with_blocks(format, size, data, [&](const void* p) { glCompressedTexSubImage2D(target, level, x, y, width, height, format, size, p); });
}
void glCompressedTexImage3D_(unsigned target, int level, unsigned format, int width, int height, int depth, int border, int size, const void* data) {
    EGL(glCompressedTexImage3D, void, unsigned, int, unsigned, int, int, int, int, int, const void*);
    if (!glCompressedTexImage3D) return;
    with_blocks(format, size, data, [&](const void* p) { glCompressedTexImage3D(target, level, format, width, height, depth, border, size, p); });
}
void glCompressedTexSubImage3D_(unsigned target, int level, int x, int y, int z, int width, int height, int depth, unsigned format, int size, const void* data) {
    EGL(glCompressedTexSubImage3D, void, unsigned, int, int, int, int, int, int, int, unsigned, int, const void*);
    if (!glCompressedTexSubImage3D) return;
    with_blocks(format, size, data, [&](const void* p) { glCompressedTexSubImage3D(target, level, x, y, z, width, height, depth, format, size, p); });
}

// What the GPU has of an ETC2 or EAC texture then are not the app's blocks, and
// a copy to or from a texture of integers would show that. Like ANGLE when it
// decodes the blocks, this gives GL_INVALID_OPERATION.
int texture_format(int texture, unsigned target, int level) {
    EGL(glIsTexture, uint8_t, int);
    EGL(glGetIntegerv, void, unsigned, int*);
    EGL(glBindTexture, void, unsigned, int);
    EGL(glGetTexLevelParameterivANGLE, void, unsigned, int, unsigned, int*);
    constexpr unsigned kInternalFormat = 0x1003, kCube = 0x8513, kCubeFace = 0x8515;
    const unsigned binding = target == 0x0DE1 ? 0x8069 : target == 0x806F ? 0x806A : target == 0x8C1A ? 0x8C1D  // 2D, 3D, 2D array,
                             : target == kCube ? 0x8514 : target == 0x9009 ? 0x900A : 0;                        // cube map and array
    int before = 0, format = 0;
    if (!binding || !glGetTexLevelParameterivANGLE || !glIsTexture(texture)) return 0;
    glGetIntegerv(binding, &before);
    glBindTexture(target, texture);
    glGetTexLevelParameterivANGLE(target == kCube ? kCubeFace : target, level, kInternalFormat, &format);
    glBindTexture(target, before);
    return format;
}
// One for each name: ANGLE has the first in OpenGL ES 3.2 only.
enum CopyImage { kCopyImage, kCopyImageEXT, kCopyImageOES };
template <CopyImage kWhich>
void glCopyImageSubData_(int from, unsigned from_target, int from_level, int from_x, int from_y, int from_z, int to, unsigned to_target,
                         int to_level, int to_x, int to_y, int to_z, int width, int height, int depth) {
    using Copy = void(__stdcall*)(int, unsigned, int, int, int, int, int, unsigned, int, int, int, int, int, int, int);
    static const auto copy = egl<Copy>(kWhich == kCopyImage      ? "glCopyImageSubData"
                                       : kWhich == kCopyImageEXT ? "glCopyImageSubDataEXT"
                                                                 : "glCopyImageSubDataOES");
    EGL(glBeginQuery, void, unsigned, int);
    if (!copy) return;
    if (angle_etc2_on_gpu() && is_etc2(texture_format(from, from_target, from_level)) != is_etc2(texture_format(to, to_target, to_level)))
        return glBeginQuery(0x8C2F, 0);  // whose error is this one, always
    copy(from, from_target, from_level, from_x, from_y, from_z, to, to_target, to_level, to_x, to_y, to_z, width, height, depth);
}

void eglSetBlobCacheFuncsANDROID_(Handle, uint64_t, uint64_t) {}
// The host cannot call guest code from its own threads.
void glDebugMessageCallback_(uint64_t, uint64_t) {}
int eglDebugMessageControlKHR_(uint64_t, uint64_t) { return kSuccess; }

uint64_t eglGetProcAddress_(const char* name) {
    if (!name || !available()) return 0;
    HostLibrary* library = find_host_library(std::strncmp(name, "egl", 3) == 0 ? "libEGL.so" : "libGLESv2.so");
    if (!library) return 0;
    const auto& known = library->symbols();
    if (const auto it = known.find(name); it != known.end()) return it->second;
    const Command* command = find_command(name);
    return command && angle().find(name) ? library->lookup(name) : 0;
}

// --- buffers written anew for every batch (gles_streams.h) ------------------------------------

constexpr unsigned kStaticDraw = 0x88E4, kDynamicDraw = 0x88E8, kBufferUsage = 0x8765;

Handle current_context() {
    EGL(eglGetCurrentContext, Handle, void);
    return eglGetCurrentContext ? eglGetCurrentContext() : 0;
}
// 0 for a target that is not known here.
int bound_buffer(unsigned target) {
    static constexpr unsigned kBindings[][2] = {
        {0x8892, 0x8894}, {0x8893, 0x8895},  // GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER
        {0x88EB, 0x88ED}, {0x88EC, 0x88EF},  // GL_PIXEL_PACK_BUFFER, GL_PIXEL_UNPACK_BUFFER
        {0x8A11, 0x8A28}, {0x8C2A, 0x8C2A},  // GL_UNIFORM_BUFFER, GL_TEXTURE_BUFFER
        {0x8C8E, 0x8C8F}, {0x8F36, 0x8F36},  // GL_TRANSFORM_FEEDBACK_BUFFER, GL_COPY_READ_BUFFER
        {0x8F37, 0x8F37}, {0x8F3F, 0x8F43},  // GL_COPY_WRITE_BUFFER, GL_DRAW_INDIRECT_BUFFER
        {0x90D2, 0x90D3}, {0x90EE, 0x90EF},  // GL_SHADER_STORAGE_BUFFER, GL_DISPATCH_INDIRECT_BUFFER
        {0x92C0, 0x92C1},                    // GL_ATOMIC_COUNTER_BUFFER
    };
    EGL(glGetIntegerv, void, unsigned, int*);
    int name = 0;
    for (const auto& [of, binding] : kBindings)
        if (of == target && glGetIntegerv) glGetIntegerv(binding, &name);
    return name;
}
bool for_vertices(unsigned target) { return target == 0x8892 || target == 0x8893; }

void glBufferData_(unsigned target, int64_t size, const void* data, unsigned usage) {
    EGL(glBufferData, void, unsigned, int64_t, const void*, unsigned);
    if (!glBufferData) return;
    if (g_change_usage && size >= 0) {
        if (data || usage != kStaticDraw || !for_vertices(target)) {
            if (g_streams.any()) g_streams.replaced(current_context(), bound_buffer(target));
        } else if (g_streams.filled(current_context(), bound_buffer(target), size, monotonic_ns())) {
            usage = kDynamicDraw;
            static std::once_flag once;
            std::call_once(once, [] { LOGI("gles", "static buffers that are mapped for every batch are kept where the processor can write"); });
        }
    }
    glBufferData(target, size, data, usage);
}
void glBufferStorageEXT_(unsigned target, int64_t size, const void* data, unsigned flags) {
    EGL(glBufferStorageEXT, void, unsigned, int64_t, const void*, unsigned);
    if (g_streams.any()) g_streams.replaced(current_context(), bound_buffer(target));
    if (glBufferStorageEXT) glBufferStorageEXT(target, size, data, flags);
}
void glDeleteBuffers_(int count, const int* names) {
    EGL(glDeleteBuffers, void, int, const int*);
    if (g_streams.any() && names)
        for (int i = 0; i < count; ++i) g_streams.deleted(current_context(), names[i]);
    if (glDeleteBuffers) glDeleteBuffers(count, names);
}

template <typename T>
void app_usage(unsigned target, unsigned name, T* value) {
    if (name == kBufferUsage && value && *value == T{kDynamicDraw} && g_streams.any() && g_streams.changed(current_context(), bound_buffer(target)))
        *value = kStaticDraw;
}
void glGetBufferParameteriv_(unsigned target, unsigned name, int* value) {
    EGL(glGetBufferParameteriv, void, unsigned, unsigned, int*);
    if (!glGetBufferParameteriv) return;
    glGetBufferParameteriv(target, name, value);
    app_usage(target, name, value);
}
void glGetBufferParameteri64v_(unsigned target, unsigned name, int64_t* value) {
    EGL(glGetBufferParameteri64v, void, unsigned, unsigned, int64_t*);
    if (!glGetBufferParameteri64v) return;
    glGetBufferParameteri64v(target, name, value);
    app_usage(target, name, value);
}

void buffer_mapped(unsigned target, int64_t offset, int64_t length, unsigned access) {
    if (g_streams.any()) g_streams.mapped(current_context(), bound_buffer(target), offset, length, access);
}
uint64_t glMapBufferOES_(unsigned target, unsigned access) {
    EGL(glMapBufferOES, uint64_t, unsigned, unsigned);
    const uint64_t at = glMapBufferOES ? glMapBufferOES(target, access) : 0;
    if (at) buffer_mapped(target, 0, -1, StreamBuffers::kWrite);  // the only access there is
    return at;
}
uint64_t glMapBufferRange_(unsigned target, int64_t offset, int64_t length, unsigned access) {
    EGL(glMapBufferRange, uint64_t, unsigned, int64_t, int64_t, unsigned);
    const uint64_t at = glMapBufferRange ? glMapBufferRange(target, offset, length, access) : 0;
    if (at) buffer_mapped(target, offset, length, access);
    return at;
}
uint64_t glMapBufferRangeEXT_(unsigned target, int64_t offset, int64_t length, unsigned access) {
    EGL(glMapBufferRangeEXT, uint64_t, unsigned, int64_t, int64_t, unsigned);
    const uint64_t at = glMapBufferRangeEXT ? glMapBufferRangeEXT(target, offset, length, access) : 0;
    if (at) buffer_mapped(target, offset, length, access);
    return at;
}
Handle eglCreateContext_(Handle display, Handle config, Handle shared, const int* attributes) {
    EGL(eglCreateContext, Handle, Handle, Handle, Handle, const int*);
    if (!eglCreateContext) return 0;
    Handle context = 0;
    if (g_take_turns) {
        // ANGLE has one lock per group of contexts that share something. This attribute makes it one for
        // all, and nothing is shared but the names of semaphores (GL_EXT_semaphore).
        constexpr int kDisplaySemaphoreShareGroup = 0x348D;
        std::vector<int> all;
        for (const int* a = attributes; a && *a != kNone; a += 2) all.insert(all.end(), {a[0], a[1]});
        all.insert(all.end(), {kDisplaySemaphoreShareGroup, 1, kNone});
        context = eglCreateContext(display, config, shared, all.data());
    }
    if (!context) context = eglCreateContext(display, config, shared, attributes);
    if (context && g_change_usage) g_streams.context_created(context, shared);
    return context;
}

// Commands done here, by name. The first kGlesOwn are in the GLES libraries,
// the others in libEGL.so.
struct Own {
    const char* name;
    void (*add)(HostLibrary&, const char*);
    void* function;
};
template <auto F>
constexpr Own own(const char* name) {
    return {name, [](HostLibrary& lib, const char* n) { lib.fn<F>(n); }, reinterpret_cast<void*>(F)};
}
#if AXRB_GLES_EXTERNAL_AS_2D
void glBindTexture_(unsigned target, int texture) {
    EGL(glBindTexture, void, unsigned, int);
    if (glBindTexture) glBindTexture(host_texture_target(target), texture);
}
void glTexParameteri_(unsigned target, unsigned name, int value) {
    EGL(glTexParameteri, void, unsigned, unsigned, int);
    if (glTexParameteri) glTexParameteri(host_texture_target(target), name, value);
}
const char* glGetString_(unsigned name) {
    EGL(glGetString, const char*, unsigned);
    const char* text = glGetString ? glGetString(name) : nullptr;
    if (name != 0x1F03 || !text) return text;  // GL_EXTENSIONS
    static std::string all;
    all = text;
    if (all.find("GL_OES_EGL_image_external") == std::string::npos)
        all += " GL_OES_EGL_image_external GL_OES_EGL_image_external_essl3";
    return all.c_str();
}
void glShaderSource_(unsigned shader, int count, const char* const* strings, const int* lengths) {
    EGL(glShaderSource, void, unsigned, int, const char* const*, const int*);
    if (!glShaderSource || count <= 0 || !strings) return;
    std::vector<std::string> rewritten(static_cast<size_t>(count));
    std::vector<const char*> pointers(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        rewritten[static_cast<size_t>(i)] = lengths && lengths[i] >= 0 ? std::string(strings[i], static_cast<size_t>(lengths[i]))
                                                                      : std::string(strings[i] ? strings[i] : "");
        auto& s = rewritten[static_cast<size_t>(i)];
        for (const char* from : {"#extension GL_OES_EGL_image_external_essl3 : require", "#extension GL_OES_EGL_image_external : require",
                                 "#extension GL_OES_EGL_image_external_essl3 : enable", "#extension GL_OES_EGL_image_external : enable"}) {
            for (size_t at = 0; (at = s.find(from, at)) != std::string::npos;) s.replace(at, std::strlen(from), "");
        }
        for (size_t at = 0; (at = s.find("samplerExternalOES", at)) != std::string::npos;) s.replace(at, 18, "sampler2D");
        pointers[static_cast<size_t>(i)] = s.c_str();
    }
    glShaderSource(shader, count, pointers.data(), nullptr);
}
#endif

const Own kOwn[] = {
    own<&glDebugMessageCallback_>("glDebugMessageCallback"),
    own<&glDebugMessageCallback_>("glDebugMessageCallbackKHR"),
    own<&glEGLImageTargetTexture2DOES_>("glEGLImageTargetTexture2DOES"),
    own<&glEGLImageTargetTexStorageEXT_>("glEGLImageTargetTexStorageEXT"),
    own<&glCompressedTexImage2D_>("glCompressedTexImage2D"),
    own<&glCompressedTexSubImage2D_>("glCompressedTexSubImage2D"),
    own<&glCompressedTexImage3D_>("glCompressedTexImage3D"),
    own<&glCompressedTexSubImage3D_>("glCompressedTexSubImage3D"),
    own<&glCopyImageSubData_<kCopyImage>>("glCopyImageSubData"),
    own<&glCopyImageSubData_<kCopyImageEXT>>("glCopyImageSubDataEXT"),
    own<&glCopyImageSubData_<kCopyImageOES>>("glCopyImageSubDataOES"),
#if AXRB_GLES_EXTERNAL_AS_2D
    own<&glBindTexture_>("glBindTexture"),
    own<&glTexParameteri_>("glTexParameteri"),
    own<&glGetString_>("glGetString"),
    own<&glShaderSource_>("glShaderSource"),
#endif
    own<&glBufferData_>("glBufferData"),
    own<&glBufferStorageEXT_>("glBufferStorageEXT"),
    own<&glDeleteBuffers_>("glDeleteBuffers"),
    own<&glGetBufferParameteriv_>("glGetBufferParameteriv"),
    own<&glGetBufferParameteri64v_>("glGetBufferParameteri64v"),
    own<&glMapBufferOES_>("glMapBufferOES"),
    own<&glMapBufferRange_>("glMapBufferRange"),
    own<&glMapBufferRangeEXT_>("glMapBufferRangeEXT"),
    own<&eglGetError_>("eglGetError"),
    own<&eglQueryString_>("eglQueryString"),
    own<&eglGetNativeClientBufferANDROID_>("eglGetNativeClientBufferANDROID"),
    own<&eglCreateImageKHR_>("eglCreateImageKHR"),
    own<&eglCreateImage_>("eglCreateImage"),
    own<&eglDestroyImageKHR_>("eglDestroyImageKHR"),
    own<&eglDestroyImageKHR_>("eglDestroyImage"),
    own<&eglGetDisplay_>("eglGetDisplay"),
    own<&eglGetPlatformDisplay_>("eglGetPlatformDisplay"),
    own<&eglGetPlatformDisplay_>("eglGetPlatformDisplayEXT"),
    own<&eglChooseConfig_>("eglChooseConfig"),
    own<&eglGetConfigAttrib_>("eglGetConfigAttrib"),
    own<&eglCreateContext_>("eglCreateContext"),
    own<&eglCreateWindowSurface_>("eglCreateWindowSurface"),
    own<&eglCreatePlatformWindowSurface_>("eglCreatePlatformWindowSurface"),
    own<&eglCreateWindowSurface_>("eglCreatePlatformWindowSurfaceEXT"),
    own<&eglCreatePbufferSurface_>("eglCreatePbufferSurface"),
    own<&eglDestroySurface_>("eglDestroySurface"),
    own<&eglSwapInterval_>("eglSwapInterval"),
    own<&eglSwapBuffers_>("eglSwapBuffers"),
    own<&eglSwapBuffersWithDamage_>("eglSwapBuffersWithDamageKHR"),
    own<&eglSwapBuffersWithDamage_>("eglSwapBuffersWithDamageEXT"),
    own<&eglPresentationTimeANDROID_>("eglPresentationTimeANDROID"),
    own<&eglSetDamageRegionKHR_>("eglSetDamageRegionKHR"),
    own<&eglSetBlobCacheFuncsANDROID_>("eglSetBlobCacheFuncsANDROID"),
    own<&eglDebugMessageControlKHR_>("eglDebugMessageControlKHR"),
    own<&eglGetProcAddress_>("eglGetProcAddress"),
};
constexpr size_t kGlesOwn = AXRB_GLES_EXTERNAL_AS_2D ? 23 : 19;

void* own_function(size_t index) {
    static const std::vector<void*> own = [] {
        std::vector<void*> out(kCount);
        for (const Own& o : kOwn)
            if (const Command* c = find_command(o.name)) out[static_cast<size_t>(c - kCommands)] = o.function;
        return out;
    }();
    return index < own.size() ? own[index] : nullptr;
}

// --- com.axrb.runtime.GlHost -------------------------------------------------------------------

jint JNICALL java_find(JNIEnv* env, jclass, jstring name) {
    const Command* command = find_command(utf8(env, name));
    return command ? static_cast<jint>(command - kCommands) : -1;
}
jlong java_call(jint index, const uint64_t* slots) {
    if (index < 0 || static_cast<size_t>(index) >= kCount) return 0;
    static const std::vector<void*> own_functions = [] {
        std::vector<void*> out(kCount);
        for (const Own& o : kOwn)
            if (const Command* c = find_command(o.name)) out[c - kCommands] = o.function;
        return out;
    }();
    const Command& command = kCommands[index];
    void* function = own_functions[index] ? own_functions[index] : host_function(index);
    if (!function) return 0;
    const uint64_t result = call_command(function, command, slots);
    return static_cast<jlong>(command.boolean ? result & 0xff : result);
}
jlong JNICALL java_call4(JNIEnv*, jclass, jint command, jlong a, jlong b, jlong c, jlong d) {
    const uint64_t slots[kMaxArguments] = {static_cast<uint64_t>(a), static_cast<uint64_t>(b), static_cast<uint64_t>(c), static_cast<uint64_t>(d)};
    return java_call(command, slots);
}
jlong JNICALL java_call15(JNIEnv*, jclass, jint command, jlong a, jlong b, jlong c, jlong d, jlong e, jlong f, jlong g, jlong h, jlong i,
                          jlong j, jlong k, jlong l, jlong m, jlong n, jlong o) {
    const jlong given[] = {a, b, c, d, e, f, g, h, i, j, k, l, m, n, o};
    uint64_t slots[kMaxArguments] = {};
    std::copy(std::begin(given), std::end(given), slots);
    return java_call(command, slots);
}
// Shader logs and extension lists: plain ASCII, which is also modified UTF-8.
jstring JNICALL java_text(JNIEnv* env, jclass, jlong address) {
    return address ? env->NewStringUTF(reinterpret_cast<const char*>(address)) : nullptr;
}
jobject JNICALL java_map(JNIEnv* env, jclass, jlong address, jlong length) {
    return address ? env->NewDirectByteBuffer(reinterpret_cast<void*>(address), length) : nullptr;
}
jlong JNICALL java_address(JNIEnv* env, jclass, jobject buffer) {
    return reinterpret_cast<jlong>(env->GetDirectBufferAddress(buffer));
}
jlong JNICALL java_open_window(JNIEnv* env, jclass, jobject surface) {
    return surface ? static_cast<jlong>(native_window_open(env, surface)) : 0;
}
void JNICALL java_close_window(JNIEnv*, jclass, jlong window) { native_window_release(static_cast<uint64_t>(window)); }

// --- pictures as external textures (SurfaceTexture) ----------------------------------------------

// `state`: a plain texture with the picture, its size, and whether it is the
// external texture's source. EGL makes one storage of both.
struct PictureTexture {
    int texture, width, height, linked;
};
std::mutex g_images_lock;
std::map<int, Handle> g_images;  // by plain texture

constexpr unsigned kExternal = 0x8D65;

void forget_picture_texture(PictureTexture& s) {
    EGL(eglDestroyImageKHR, unsigned, Handle, Handle);
    EGL(glDeleteTextures, void, int, const int*);
    std::lock_guard<std::mutex> held(g_images_lock);
    if (const auto it = g_images.find(s.texture); it != g_images.end()) {
        if (eglDestroyImageKHR) eglDestroyImageKHR(open_display(), it->second);
        g_images.erase(it);
    }
    if (s.texture && glDeleteTextures) glDeleteTextures(1, &s.texture);
    s = {};
}

bool show_picture(const media::PicturePtr& shown, int texture, PictureTexture& s) {
    EGL(eglCreateImageKHR, Handle, Handle, Handle, unsigned, Handle, const int*);
    EGL(eglGetCurrentContext, Handle, void);
    EGL(glEGLImageTargetTexture2DOES, void, unsigned, Handle);
    EGL(glBindTexture, void, unsigned, int);
    if (!eglCreateImageKHR || !glEGLImageTargetTexture2DOES || !eglGetCurrentContext()) return false;
    const int width = static_cast<int>(shown->crop_width), height = static_cast<int>(shown->crop_height);
    bool ok = true;
    if (s.texture && (s.width != width || s.height != height)) forget_picture_texture(s);
    const bool made = !s.texture;
    auto* const plain = reinterpret_cast<uint32_t*>(&s.texture);
    if (shown->gpu && made) gles_upload(plain, shown->crop_width, shown->crop_height, nullptr);
    if (!shown->gpu || !video_texture_update(open_display(), shown, *plain)) {
        const media::PicturePtr picture = media::picture_in_memory(shown);
        if (picture && picture->valid()) {
            static thread_local std::vector<uint8_t> rgba;
            rgba.resize(size_t{4} * width * height);
            media::picture_to_rgba(*picture, rgba.data(), size_t{4} * width);
            gles_upload(plain, picture->crop_width, picture->crop_height, rgba.data());
        }
    }
    if (made) {
        s.width = width, s.height = height;
        const int attributes[] = {0x30BC, 0, kNone};  // level 0
        const Handle image = eglCreateImageKHR(open_display(), eglGetCurrentContext(), 0x30B1, static_cast<Handle>(s.texture), attributes);
        if (image) {
            std::lock_guard<std::mutex> held(g_images_lock);
            g_images[s.texture] = image;
        } else {
            LOGW("gles", "SurfaceTexture: no EGLImage for a %dx%d picture", width, height);
            ok = false;
        }
    }
    glBindTexture(kExternal, texture);
    if (ok && !s.linked) {
        Handle image = 0;
        {
            std::lock_guard<std::mutex> held(g_images_lock);
            image = g_images[s.texture];
        }
        glEGLImageTargetTexture2DOES(kExternal, image);
        s.linked = 1;
    }
    return ok;
}

jboolean JNICALL java_texture_show(JNIEnv* env, jclass, jlong id, jint texture, jintArray state) {
    if (!available()) return JNI_FALSE;
    PictureTexture s{};
    env->GetIntArrayRegion(state, 0, 4, reinterpret_cast<jint*>(&s));
    const media::PicturePtr picture = held_picture(id);
    bool ok = true;
    if (picture) {
        ok = show_picture(picture, texture, s);
        env->SetIntArrayRegion(state, 0, 4, reinterpret_cast<const jint*>(&s));
    } else {
        EGL(glBindTexture, void, unsigned, int);
        if (glBindTexture) glBindTexture(kExternal, texture);
    }
    return ok;
}
void JNICALL java_texture_forget(JNIEnv* env, jclass, jint texture, jintArray state) {
    if (!available()) return;
    PictureTexture s{};
    env->GetIntArrayRegion(state, 0, 4, reinterpret_cast<jint*>(&s));
    forget_picture_texture(s);
    env->SetIntArrayRegion(state, 0, 4, reinterpret_cast<const jint*>(&s));
    EGL(glDeleteTextures, void, int, const int*);
    if (texture && glDeleteTextures) glDeleteTextures(1, &texture);
}

}  // namespace

bool gles_present() {
    for (const auto& directory : angle_directories())
        if (has_angle(directory)) return true;
    return false;
}
void* gles_function(const char* name) { return available() ? angle().find(name) : nullptr; }

bool register_gles_natives(JNIEnv* env) {
    static const char kHost[] = "com/axrb/runtime/GlHost";
    const Native natives[] = {
        {kHost, "find", "(Ljava/lang/String;)I", (void*)&java_find},
        {kHost, "call", "(IJJJJ)J", (void*)&java_call4},
        {kHost, "call", "(IJJJJJJJJJJJJJJJ)J", (void*)&java_call15},
        {kHost, "string", "(J)Ljava/lang/String;", (void*)&java_text},
        {kHost, "map", "(JJ)Ljava/nio/ByteBuffer;", (void*)&java_map},
        {kHost, "address", "(Ljava/nio/Buffer;)J", (void*)&java_address},
        {kHost, "openWindow", "(Landroid/view/Surface;)J", (void*)&java_open_window},
        {kHost, "closeWindow", "(J)V", (void*)&java_close_window},
        {"com/axrb/runtime/MediaHost", "textureShow", "(JI[I)Z", (void*)&java_texture_show},
        {"com/axrb/runtime/MediaHost", "textureForget", "(I[I)V", (void*)&java_texture_forget},
    };
    return register_natives(env, natives, std::size(natives));
}

void register_libgles() {
    static const char* const kApis[] = {"libGLESv1_CM.so", "libGLESv2.so", "libGLESv3.so"};
    // Every library has every command: an import finds the one it means.
    auto resolve = [](const std::string& name) -> uint64_t {
        static std::mutex lock;
        static std::map<std::string, uint64_t> made;
        const Command* command = find_command(name);
        if (!command) return 0;
        std::lock_guard<std::mutex> held(lock);
        uint64_t& at = made[name];
        if (!at) at = command_trampoline(*command);
        return at;
    };
    for (const char* soname : kApis) {
        HostLibrary& lib = host_library(soname);
        for (size_t i = 0; i < kGlesOwn; ++i) kOwn[i].add(lib, kOwn[i].name);
        lib.set_resolver(resolve);
    }
    HostLibrary& lib = host_library("libEGL.so");
    for (size_t i = kGlesOwn; i < std::size(kOwn); ++i) kOwn[i].add(lib, kOwn[i].name);
    lib.set_resolver(resolve);
}

}  // namespace axrb::hle
