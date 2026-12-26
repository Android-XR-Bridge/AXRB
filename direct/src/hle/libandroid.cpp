// libandroid.so of the HLE runtime: ALooper, ANativeWindow, AAssetManager,
// AConfiguration, AChoreographer, sensors (none), tracing and the
// NativeActivity helpers. Input queues and events are in libandroid_input.cpp,
// EGL and GLES in libgles.cpp.

#include "libandroid.h"
#include "media/hardware_buffer.h"

#include "asset_stream.h"
#include "device_profile.h"
#include "display.h"
#include "hle.h"
#include "jni_bridge.h"
#include "libc.h"

#include "../cpu.h"
#include "../log.h"
#include "../platform/os.h"
#include "../vk_host.h"
#include "../window.h"

#include "arun/zip_reader.h"

#include <jni.h>

#include <array>
#include <bit>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <thread>
#include <utility>

namespace axrb::hle {
using namespace linux_abi;
using libc::sys;
using libc::sys_raw;
using libc::u64;
using libc::i64;

// --- ALooper -------------------------------------------------------------------

struct Looper {
    uint32_t magic = 0x4c4f4f50;  // "LOOP"
    std::atomic<int> refs{1};
    bool allow_non_callbacks = false;
    int epoll_fd = -1, wake_fd = -1;
    struct Request {
        int ident;
        int events;
        uint64_t callback;
        uint64_t data;
        std::function<bool(GuestThread&, int happened)> host;  // in place of `callback`
    };
    std::mutex lock;
    std::map<int, Request> requests;
    int watch_fd = -1;  // eventfd that makes the LooperWatch wait anew. Only the watch reads it
};

namespace {

constexpr int kPollWake = -1, kPollCallback = -2, kPollTimeout = -3, kPollError = -4;
constexpr int kEventInput = 1, kEventOutput = 2, kEventError = 4, kEventHangup = 8, kEventInvalid = 16;

thread_local Looper* t_looper = nullptr;

uint32_t to_epoll(int events) {
    uint32_t e = 0;
    if (events & kEventInput) e |= EPOLLIN_;
    if (events & kEventOutput) e |= EPOLLOUT_;
    return e;
}
int from_epoll(uint32_t e) {
    int events = 0;
    if (e & EPOLLIN_) events |= kEventInput;
    if (e & EPOLLOUT_) events |= kEventOutput;
    if (e & EPOLLERR_) events |= kEventError;
    if (e & EPOLLHUP_) events |= kEventHangup;
    return events;
}

struct EpollEvent {
    uint32_t events;
    uint32_t pad;  // arm64 struct epoll_event is not packed: 16 bytes
    uint64_t data;
};
static_assert(sizeof(EpollEvent) == 16);

int add_eventfd(Looper* l) {
    const int fd = static_cast<int>(sys_raw(19, 0, O_NONBLOCK_ | O_CLOEXEC_));
    EpollEvent ev{EPOLLIN_, 0, static_cast<uint64_t>(fd)};
    sys_raw(21, static_cast<u64>(l->epoll_fd), EPOLL_CTL_ADD_, static_cast<u64>(fd), reinterpret_cast<u64>(&ev));
    return fd;
}
void signal_eventfd(int fd) {
    uint64_t one = 1;
    sys_raw(64, static_cast<u64>(fd), reinterpret_cast<u64>(&one), 8);
}
void drain_eventfd(int fd) {
    uint64_t count;
    sys_raw(63, static_cast<u64>(fd), reinterpret_cast<u64>(&count), 8);
}

Looper* looper_new(bool allow_non_callbacks) {
    auto* l = new Looper();
    l->allow_non_callbacks = allow_non_callbacks;
    l->epoll_fd = static_cast<int>(sys_raw(20, O_CLOEXEC_));
    l->wake_fd = add_eventfd(l);
    return l;
}

uint64_t ALooper_forThread_() { return reinterpret_cast<uint64_t>(t_looper); }
uint64_t ALooper_prepare_(int opts) {
    if (!t_looper) t_looper = looper_new(opts & 1);
    return reinterpret_cast<uint64_t>(t_looper);
}
void ALooper_acquire_(Looper* l) { ++l->refs; }
void ALooper_release_(Looper* l) {
    if (--l->refs == 0) {
        sys_raw(57, static_cast<u64>(l->epoll_fd));
        sys_raw(57, static_cast<u64>(l->wake_fd));
        if (t_looper == l) t_looper = nullptr;
        delete l;
    }
}
void ALooper_wake_(Looper* l) { signal_eventfd(l->wake_fd); }
int add_request(Looper* l, int fd, Looper::Request request) {
    std::lock_guard<std::mutex> held(l->lock);
    const int events = request.events;
    // Not EPOLL_CTL_MOD: the descriptor may have been closed since, and its number be another file's.
    if (l->requests.count(fd)) sys_raw(21, static_cast<u64>(l->epoll_fd), EPOLL_CTL_DEL_, static_cast<u64>(fd), 0);
    l->requests[fd] = std::move(request);
    EpollEvent ev{to_epoll(events), 0, static_cast<uint64_t>(fd)};
    const i64 r = sys_raw(21, static_cast<u64>(l->epoll_fd), EPOLL_CTL_ADD_, static_cast<u64>(fd), reinterpret_cast<u64>(&ev));
    if (r < 0) {
        l->requests.erase(fd);
        return -1;
    }
    if (l->watch_fd >= 0) signal_eventfd(l->watch_fd);
    return 1;
}
int ALooper_addFd_(Looper* l, int fd, int ident, int events, uint64_t callback, uint64_t data) {
    if (!l) return -1;
    if (!callback && (!l->allow_non_callbacks || ident < 0)) return -1;
    return add_request(l, fd, {callback ? kPollCallback : ident, events, callback, data, {}});
}
int ALooper_removeFd_(Looper* l, int fd) {
    if (!l) return -1;
    std::lock_guard<std::mutex> held(l->lock);
    if (!l->requests.erase(fd)) return 0;
    sys_raw(21, static_cast<u64>(l->epoll_fd), EPOLL_CTL_DEL_, static_cast<u64>(fd), 0);
    if (l->watch_fd >= 0) signal_eventfd(l->watch_fd);  // its wait keeps the file open, also when the descriptor is closed next
    return 1;
}

int poll_once(GuestThread& t, int timeout, int* out_fd, int* out_events, uint64_t* out_data) {
    Looper* l = t_looper;
    if (!l) return kPollError;
    EpollEvent events[16];
    const i64 n = sys_raw(22, static_cast<u64>(l->epoll_fd), reinterpret_cast<u64>(events), 16, static_cast<u64>(static_cast<i64>(timeout)), 0, 8);
    if (n < 0) return n == -EINTR_ ? kPollWake : kPollError;
    if (n == 0) return kPollTimeout;
    int result = kPollWake;
    for (i64 i = 0; i < n; ++i) {
        const int fd = static_cast<int>(events[i].data);
        if (fd == l->wake_fd) {
            drain_eventfd(fd);
            continue;
        }
        Looper::Request request{};
        {
            std::lock_guard<std::mutex> held(l->lock);
            auto it = l->requests.find(fd);
            if (it == l->requests.end()) continue;
            request = it->second;
        }
        const int happened = from_epoll(events[i].events);
        if (request.host) {
            if (!request.host(t, happened)) ALooper_removeFd_(l, fd);
            result = kPollCallback;
        } else if (request.callback) {
            // int callback(int fd, int events, void* data); 0 removes it.
            const int keep = static_cast<int>(call_guest(t, request.callback, {static_cast<u64>(fd), static_cast<u64>(happened), request.data}));
            if (!keep) ALooper_removeFd_(l, fd);
            result = kPollCallback;
        } else if (result == kPollWake || result == kPollCallback) {
            if (out_fd) *out_fd = fd;
            if (out_events) *out_events = happened;
            if (out_data) *out_data = request.data;
            return request.ident;
        }
    }
    return result;
}

int ALooper_pollOnce_(CallArg call, int timeout, int* out_fd, int* out_events, uint64_t* out_data) {
    return poll_once(call->thread(), timeout, out_fd, out_events, out_data);
}
int ALooper_pollAll_(CallArg call, int timeout, int* out_fd, int* out_events, uint64_t* out_data) {
    const int64_t deadline = timeout >= 0 ? monotonic_ns() + int64_t{timeout} * 1000000 : 0;
    for (;;) {
        int remaining = timeout;
        if (timeout > 0) remaining = static_cast<int>(std::max<int64_t>(0, (deadline - monotonic_ns()) / 1000000));
        const int r = poll_once(call->thread(), remaining, out_fd, out_events, out_data);
        if (r != kPollCallback) return r;
        if (timeout == 0) return kPollCallback;
        if (timeout > 0 && monotonic_ns() >= deadline) return kPollTimeout;
    }
}

// --- ANativeWindow -------------------------------------------------------------

std::mutex g_windows_lock;
std::set<NativeWindowHle*> g_windows;

uint64_t window_of(JNIEnv* env, jobject obj) {
    jclass cls = env->GetObjectClass(obj);
    jfieldID handle = env->GetFieldID(cls, "mNativeObject", "J");
    jfieldID width = env->GetFieldID(cls, "mWidth", "I");
    jfieldID height = env->GetFieldID(cls, "mHeight", "I");
    if (!handle || !width || !height) {
        env->ExceptionClear();
        return 0;
    }
    const auto id = static_cast<uint64_t>(env->GetLongField(obj, handle));
    const int w_now = env->GetIntField(obj, width), h_now = env->GetIntField(obj, height);
    std::lock_guard<std::mutex> held(g_windows_lock);
    // A surface has one window: apps take another address for another surface.
    for (NativeWindowHle* w : g_windows) {
        if (!id || w->handle != id) continue;
        ++w->refs;
        w->surface_width = w_now;
        w->surface_height = h_now;
        return reinterpret_cast<uint64_t>(w);
    }
    auto* w = new NativeWindowHle();
    w->handle = id;
    w->surface_width = w_now;
    w->surface_height = h_now;
    w->surface = reinterpret_cast<uint64_t>(env->NewGlobalRef(obj));
    g_windows.insert(w);
    return reinterpret_cast<uint64_t>(w);
}
uint64_t ANativeWindow_fromSurface_(uint64_t, uint64_t surface) {
    return surface ? window_of(jni::host_env(), reinterpret_cast<jobject>(surface)) : 0;
}
uint64_t ANativeWindow_toSurface_(uint64_t, NativeWindowHle* w) {
    return w && w->surface ? reinterpret_cast<uint64_t>(jni::host_env()->NewLocalRef(reinterpret_cast<jobject>(w->surface))) : 0;
}
void ANativeWindow_acquire_(NativeWindowHle* w) {
    if (native_window(reinterpret_cast<uint64_t>(w))) ++w->refs;
}
void ANativeWindow_release_(NativeWindowHle* w) {
    {
        std::lock_guard<std::mutex> held(g_windows_lock);
        if (!g_windows.count(w) || --w->refs > 0) return;
        g_windows.erase(w);
    }
    if (w->surface) jni::host_env()->DeleteGlobalRef(reinterpret_cast<jobject>(w->surface));
    w->magic = 0;
    delete w;
}
int ANativeWindow_getWidth_(NativeWindowHle* w) {
    int32_t width = 0, height = 0;
    native_window_size(w, &width, &height);
    return width;
}
int ANativeWindow_getHeight_(NativeWindowHle* w) {
    int32_t width = 0, height = 0;
    native_window_size(w, &width, &height);
    return height;
}
int ANativeWindow_getFormat_(NativeWindowHle* w) { return w ? w->format : -22; }
int ANativeWindow_setBuffersGeometry_(NativeWindowHle* w, int width, int height, int format) {
    if (!w) return -22;
    w->width = width;
    w->height = height;
    if (format) w->format = format;
    return 0;
}
int ANativeWindow_ok_(NativeWindowHle*) { return 0; }
int ANativeWindow_ok2_(NativeWindowHle*, int) { return 0; }
int ANativeWindow_setFrameRate_(NativeWindowHle*, float, int) { return 0; }

constexpr int kFormatRgb565 = 4;  // AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM

// Software rendering: ANativeWindow_Buffer { width, height, stride, format, bits, reserved[6] }.
struct WindowBuffer {
    int32_t width, height, stride, format;
    uint64_t bits;
    uint32_t reserved[6];
};
int ANativeWindow_lock_(NativeWindowHle* w, WindowBuffer* out, u64) {
    if (!w || !out) return -22;
    int32_t width = 0, height = 0;
    native_window_size(w, &width, &height);
    if (width <= 0 || height <= 0) return -22;
    const size_t bytes = static_cast<size_t>(width) * height * (w->format == kFormatRgb565 ? 2 : 4);
    if (w->pixels.size() < bytes) w->pixels.resize(bytes);
    w->locked_width = width;
    w->locked_height = height;
    out->width = width;
    out->height = height;
    out->stride = width;
    out->format = w->format;
    out->bits = reinterpret_cast<uint64_t>(w->pixels.data());
    return 0;
}
int ANativeWindow_unlockAndPost_(NativeWindowHle* w) {
    if (!w || w->locked_width <= 0) return -22;
    display_minimized_turn(w->handle);
    const size_t count = static_cast<size_t>(w->locked_width) * w->locked_height;
    surface_post(w->handle, w->locked_width, w->locked_height, [&](std::vector<uint32_t>& argb) {
        argb.resize(count);
        if (w->format == kFormatRgb565) {
            const auto* from = reinterpret_cast<const uint16_t*>(w->pixels.data());
            for (size_t i = 0; i < count; ++i) {
                const uint32_t p = from[i], r = p >> 11, g = p >> 5 & 63, b = p & 31;
                argb[i] = 0xff000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
            }
        } else {
            const auto* from = reinterpret_cast<const uint32_t*>(w->pixels.data());  // R, G, B, A bytes
            const uint32_t opaque = w->format == kFormatRgba8 ? 0 : 0xff000000u;
            for (size_t i = 0; i < count; ++i) argb[i] = opaque | (from[i] & 0xff00ff00u) | (from[i] & 0xff) << 16 | (from[i] >> 16 & 0xff);
        }
    });
    w->locked_width = w->locked_height = 0;
    return 0;
}

// --- assets ------------------------------------------------------------------------

std::shared_ptr<arun::pkg::ZipReader> apk() {
    static std::shared_ptr<arun::pkg::ZipReader> zip = [] {
        auto r = arun::pkg::ZipReader::Open(app_environment().host_apk);
        return r.ok() ? std::make_shared<arun::pkg::ZipReader>(std::move(*r)) : nullptr;
    }();
    return zip;
}

struct Asset {
    const arun::pkg::ZipEntry* entry;
    AssetStream stream;
};

uint64_t g_asset_manager = 0;

uint64_t AAssetManager_fromJava_(uint64_t, uint64_t) {
    if (!g_asset_manager) g_asset_manager = guest_static(16, 16);
    return g_asset_manager;
}
uint64_t AAssetManager_open_(uint64_t, const char* name, int) {
    if (!apk() || !name) return 0;
    std::string path = name;
    while (!path.empty() && path.front() == '/') path.erase(path.begin());
    const arun::pkg::ZipEntry* e = apk()->Find("assets/" + path);
    if (!e || e->is_directory) return 0;
    return reinterpret_cast<uint64_t>(new Asset{e, AssetStream(apk(), *e)});
}
int AAsset_read_(Asset* a, uint8_t* out, size_t count) {
    return a ? static_cast<int>(a->stream.read(out, std::min<size_t>(count, INT32_MAX))) : -1;
}
int64_t AAsset_seek64_(Asset* a, int64_t offset, int whence) {
    if (!a) return -1;
    const int64_t next = whence == 0 ? offset : whence == 1 ? a->stream.position() + offset : a->stream.length() + offset;
    return a->stream.seek(next) ? next : -1;
}
int64_t AAsset_seek_(Asset* a, int64_t offset, int whence) { return AAsset_seek64_(a, offset, whence); }
void AAsset_close_(Asset* a) { delete a; }
uint64_t AAsset_getBuffer_(Asset* a) { return a ? reinterpret_cast<uint64_t>(a->stream.buffer()) : 0; }
int64_t AAsset_getLength_(Asset* a) { return a ? a->stream.length() : 0; }
int64_t AAsset_getRemainingLength_(Asset* a) { return a ? a->stream.length() - a->stream.position() : 0; }
int AAsset_isAllocated_(Asset* a) { return a && a->stream.allocated(); }
int AAsset_openFileDescriptor64_(Asset* a, int64_t* start, int64_t* length) {
    if (!a || a->entry->method != arun::pkg::CompressionMethod::kStore) return -1;
    const i64 fd = sys_raw(56, static_cast<u64>(static_cast<i64>(AT_FDCWD_)), reinterpret_cast<u64>(app_environment().guest_apk.c_str()),
                           O_RDONLY_ | O_CLOEXEC_, 0);
    if (fd < 0) return -1;
    *start = static_cast<int64_t>(a->entry->data_offset);
    *length = a->stream.length();
    return static_cast<int>(fd);
}
int AAsset_openFileDescriptor_(Asset* a, int64_t* start, int64_t* length) {
    int64_t s = 0, l = 0;
    const int fd = AAsset_openFileDescriptor64_(a, &s, &l);
    // off_t is 64-bit on LP64, so both forms are the same.
    if (fd >= 0) {
        *start = s;
        *length = l;
    }
    return fd;
}

struct AssetDir {
    std::vector<std::string> names;
    size_t next = 0;
    std::vector<std::string> returned;  // keeps returned pointers valid
};
uint64_t AAssetManager_openDir_(uint64_t, const char* name) {
    auto* d = new AssetDir();
    std::string dir = name ? name : "";
    while (!dir.empty() && dir.back() == '/') dir.pop_back();
    const std::string prefix = dir.empty() ? "assets/" : "assets/" + dir + "/";
    if (apk())
        for (const auto& e : apk()->entries())
            if (!e.is_directory && e.name.rfind(prefix, 0) == 0 && e.name.find('/', prefix.size()) == std::string::npos)
                d->names.push_back(e.name.substr(prefix.size()));
    return reinterpret_cast<uint64_t>(d);
}
uint64_t AAssetDir_getNextFileName_(AssetDir* d) {
    if (!d || d->next >= d->names.size()) return 0;
    return reinterpret_cast<uint64_t>(d->names[d->next++].c_str());
}
void AAssetDir_rewind_(AssetDir* d) {
    if (d) d->next = 0;
}
void AAssetDir_close_(AssetDir* d) { delete d; }

// --- AConfiguration -------------------------------------------------------------

struct Configuration {
    using Code = std::array<char, 2>;
    int32_t density = 0, orientation = 0, screen_size = 0, sdk = kAndroidSdk;
    int32_t width_dp = 0, height_dp = 0, smallest_dp = 0, touchscreen = 1, keyboard = 1, navigation = 1;
    int32_t ui_mode_type = 1, ui_mode_night = 1, layout_direction = 0, keys_hidden = 1, nav_hidden = 1, screen_long = 2,
            screen_round = 1, mcc = 0, mnc = 0;
    Code language{'e', 'n'}, country{'U', 'S'};
};
// A language (base 'a') or country ('0') as resource tables have it: two letters, or three characters in 15 bits
// (ResTable_config::packLanguageOrRegion).
Configuration::Code packed_code(std::string_view code, char base) {
    if (code.size() < 2) return {};
    if (code.size() == 2 || code[2] == '-') return {code[0], code[1]};
    const auto bits = [&](size_t i) { return (code[i] - base) & 0x7f; };
    return {static_cast<char>(0x80 | bits(2) << 2 | bits(1) >> 3), static_cast<char>(bits(1) << 5 | bits(0))};
}
// The same of a Java Locale's: tables have the old codes of three languages (ResourcesImpl.adjustLanguageTag), and none longer than three.
Configuration::Code packed_language(std::string_view code) {
    if (code == "he") return {'i', 'w'};
    if (code == "id") return {'i', 'n'};
    if (code == "yi") return {'j', 'i'};
    return code.size() > 3 ? Configuration::Code{} : packed_code(code, 'a');
}

std::mutex g_app_configuration_lock;
std::optional<AppConfiguration> g_app_configuration;  // none until the app has Java resources

// The display's, as the framework computes them (ResourcesHost.java), unless
// the device has its own.
Configuration display_configuration() {
    Configuration c;
    const DisplayInfo display = display_info();
    c.density = display.density;
    if (const auto& own = app_environment().device.native_configuration) {
        c.orientation = own->orientation;
        c.screen_size = own->screen_size;
        c.width_dp = own->width_dp;
        c.height_dp = own->height_dp;
        c.smallest_dp = own->smallest_dp;
        return c;
    }
    c.width_dp = display.width * 160 / display.density;
    c.height_dp = display.height * 160 / display.density;
    c.smallest_dp = std::min(c.width_dp, c.height_dp);
    c.orientation = display.width > display.height ? 2 : 1;
    const int longer = std::max(c.width_dp, c.height_dp), shorter = c.smallest_dp;
    c.screen_size = longer >= 960 && shorter >= 720 ? 4 : longer >= 640 && shorter >= 480 ? 3 : longer >= 470 && shorter >= 320 ? 2 : 1;
    if (display.kind != DisplayKind::kNone) {
        c.keyboard = 2;     // QWERTY
        c.touchscreen = 3;  // FINGER
    }
    return c;
}
// With what Java's resources say laid over it.
Configuration current_configuration() {
    Configuration c = display_configuration();
    std::lock_guard lock(g_app_configuration_lock);
    if (!g_app_configuration) return c;
    const AppConfiguration& app = *g_app_configuration;
    const auto set = [](int32_t& field, int32_t value) {
        if (value) field = value;
    };
    c.language = packed_language(app.language);
    c.country = packed_code(app.country, '0');
    set(c.layout_direction, app.screen_layout >> 6 & 3);
    set(c.ui_mode_type, app.ui_mode & 0x0f);
    set(c.ui_mode_night, app.ui_mode >> 4 & 3);
    set(c.mcc, app.mcc);
    set(c.mnc, app.mnc);
    set(c.density, app.density);
    if (app_environment().device.native_configuration) return c;  // screen and input stay the device's
    set(c.orientation, app.orientation);
    set(c.touchscreen, app.touchscreen);
    set(c.keyboard, app.keyboard);
    set(c.navigation, app.navigation);
    set(c.smallest_dp, app.smallest_dp);
    set(c.width_dp, app.width_dp);
    set(c.height_dp, app.height_dp);
    set(c.screen_size, app.screen_layout & 0x0f);
    set(c.screen_long, app.screen_layout >> 4 & 3);
    set(c.screen_round, app.screen_layout >> 8 & 3);
    return c;
}
uint64_t AConfiguration_new_() { return reinterpret_cast<uint64_t>(new Configuration(current_configuration())); }
void AConfiguration_delete_(Configuration* c) { delete c; }
void AConfiguration_fromAssetManager_(Configuration* c, uint64_t) {
    if (c) *c = current_configuration();
}
void AConfiguration_copy_(Configuration* to, const Configuration* from) {
    if (to && from) *to = *from;
}
#define CONFIG_GET(name, field) int32_t AConfiguration_get##name##_(const Configuration* c) { return c ? c->field : 0; }
CONFIG_GET(Density, density)
CONFIG_GET(Orientation, orientation)
CONFIG_GET(ScreenSize, screen_size)
CONFIG_GET(SdkVersion, sdk)
CONFIG_GET(ScreenWidthDp, width_dp)
CONFIG_GET(ScreenHeightDp, height_dp)
CONFIG_GET(SmallestScreenWidthDp, smallest_dp)
CONFIG_GET(Touchscreen, touchscreen)
CONFIG_GET(Keyboard, keyboard)
CONFIG_GET(Navigation, navigation)
CONFIG_GET(UiModeType, ui_mode_type)
CONFIG_GET(UiModeNight, ui_mode_night)
CONFIG_GET(LayoutDirection, layout_direction)
CONFIG_GET(KeysHidden, keys_hidden)
CONFIG_GET(NavHidden, nav_hidden)
CONFIG_GET(ScreenLong, screen_long)
CONFIG_GET(ScreenRound, screen_round)
CONFIG_GET(Mcc, mcc)
CONFIG_GET(Mnc, mnc)
#undef CONFIG_GET
#define CONFIG_SET(name, field) void AConfiguration_set##name##_(Configuration* c, int32_t value) { if (c) c->field = value; }
CONFIG_SET(Density, density)
CONFIG_SET(Orientation, orientation)
CONFIG_SET(ScreenSize, screen_size)
CONFIG_SET(SdkVersion, sdk)
CONFIG_SET(ScreenWidthDp, width_dp)
CONFIG_SET(ScreenHeightDp, height_dp)
CONFIG_SET(SmallestScreenWidthDp, smallest_dp)
CONFIG_SET(Touchscreen, touchscreen)
CONFIG_SET(Keyboard, keyboard)
CONFIG_SET(Navigation, navigation)
CONFIG_SET(UiModeType, ui_mode_type)
CONFIG_SET(UiModeNight, ui_mode_night)
CONFIG_SET(LayoutDirection, layout_direction)
CONFIG_SET(KeysHidden, keys_hidden)
CONFIG_SET(NavHidden, nav_hidden)
CONFIG_SET(ScreenLong, screen_long)
CONFIG_SET(ScreenRound, screen_round)
CONFIG_SET(Mcc, mcc)
CONFIG_SET(Mnc, mnc)
#undef CONFIG_SET
void AConfiguration_setLanguage_(Configuration* c, const char* code) {
    if (c && code) c->language = packed_code({code, strnlen(code, 3)}, 'a');
}
void AConfiguration_setCountry_(Configuration* c, const char* code) {
    if (c && code) c->country = packed_code({code, strnlen(code, 3)}, '0');
}
// The ACONFIGURATION_* bits of what differs.
int32_t AConfiguration_diff_(const Configuration* a, const Configuration* b) {
    if (!a || !b) return 0;
    int32_t d = 0;
    auto differs = [&](bool different, int32_t bit) { d |= different ? bit : 0; };
    differs(a->mcc != b->mcc, 0x1);
    differs(a->mnc != b->mnc, 0x2);
    differs(a->language != b->language || a->country != b->country, 0x4);
    differs(a->touchscreen != b->touchscreen, 0x8);
    differs(a->keyboard != b->keyboard, 0x10);
    differs(a->keys_hidden != b->keys_hidden || a->nav_hidden != b->nav_hidden, 0x20);
    differs(a->navigation != b->navigation, 0x40);
    differs(a->orientation != b->orientation, 0x80);
    differs(a->density != b->density, 0x100);
    differs(a->width_dp != b->width_dp || a->height_dp != b->height_dp, 0x200);
    differs(a->sdk != b->sdk, 0x400);
    differs(a->screen_size != b->screen_size || a->screen_long != b->screen_long, 0x800);
    differs(a->ui_mode_type != b->ui_mode_type || a->ui_mode_night != b->ui_mode_night, 0x1000);
    differs(a->smallest_dp != b->smallest_dp, 0x2000);
    differs(a->layout_direction != b->layout_direction, 0x4000);
    return d;
}
// Whether resources for `c` (0: any) fit a device that is `device`.
int32_t AConfiguration_match_(const Configuration* c, const Configuration* device) {
    if (!c || !device) return 0;
    auto same = [](int32_t wanted, int32_t is) { return !wanted || wanted == is; };
    auto fits = [](int32_t wanted, int32_t is) { return !wanted || wanted <= is; };
    return same(c->mcc, device->mcc) && same(c->mnc, device->mnc) && (!c->language[0] || c->language == device->language) &&
           (!c->country[0] || c->country == device->country) && same(c->orientation, device->orientation) &&
           same(c->touchscreen, device->touchscreen) && same(c->keyboard, device->keyboard) && same(c->navigation, device->navigation) &&
           same(c->ui_mode_type, device->ui_mode_type) && same(c->ui_mode_night, device->ui_mode_night) &&
           fits(c->screen_size, device->screen_size) && fits(c->width_dp, device->width_dp) && fits(c->height_dp, device->height_dp) &&
           fits(c->smallest_dp, device->smallest_dp) && fits(c->sdk, device->sdk);
}
int32_t AConfiguration_isBetterThan_(const Configuration* base, const Configuration* test, const Configuration* wanted) {
    if (!base || !test || !wanted) return 0;
    const int32_t from_base = AConfiguration_diff_(base, wanted), from_test = AConfiguration_diff_(test, wanted);
    return std::popcount(static_cast<unsigned>(from_test)) < std::popcount(static_cast<unsigned>(from_base));
}
void AConfiguration_getLanguage_(const Configuration* c, char* out) {
    if (c && out) std::memcpy(out, c->language.data(), 2);
}
void AConfiguration_getCountry_(const Configuration* c, char* out) {
    if (c && out) std::memcpy(out, c->country.data(), 2);
}

// --- sensors: a PC has none (a headset's are its XR runtime's) ----------------------

uint64_t g_sensor_manager = 0;
uint64_t ASensorManager_getInstance_() {
    if (!g_sensor_manager) g_sensor_manager = guest_static(16, 16);
    return g_sensor_manager;
}
uint64_t ASensorManager_getInstanceForPackage_(const char*) { return ASensorManager_getInstance_(); }
int ASensorManager_getSensorList_(uint64_t, uint64_t* list) {
    static uint64_t empty = guest_static(16, 16);
    if (list) *list = empty;
    return 0;
}
uint64_t ASensorManager_getDefaultSensor_(uint64_t, int) { return 0; }
uint64_t ASensorManager_createEventQueue_(uint64_t, uint64_t, int, uint64_t, uint64_t) {
    return reinterpret_cast<uint64_t>(libc::gcalloc(1, 64));
}
int ASensorManager_destroyEventQueue_(uint64_t, uint64_t queue) {
    libc::gfree(reinterpret_cast<void*>(queue));
    return 0;
}
int ASensorEventQueue_enableSensor_(uint64_t, uint64_t) { return -22; }
int ASensorEventQueue_disableSensor_(uint64_t, uint64_t) { return 0; }
int ASensorEventQueue_setEventRate_(uint64_t, uint64_t, int) { return 0; }
int ASensorEventQueue_hasEvents_(uint64_t) { return 0; }
int64_t ASensorEventQueue_getEvents_(uint64_t, uint64_t, size_t) { return 0; }
uint64_t ASensor_getName_(uint64_t) { return 0; }
uint64_t ASensor_getVendor_(uint64_t) { return 0; }
int ASensor_getType_(uint64_t) { return 0; }
float ASensor_getResolution_(uint64_t) { return 0; }
int ASensor_getMinDelay_(uint64_t) { return 0; }

// --- tracing, choreographer, activity helpers --------------------------------------

int ATrace_isEnabled_() { return 0; }
void ATrace_beginSection_(const char*) {}
void ATrace_endSection_() {}
void ATrace_counter_(const char*, int64_t) {}

// One per looper thread: frames at the display's rate, delivered by the
// looper. Null where nothing is displayed (a headset paces its own apps).
struct FrameClock {
    int timer = -1;
    std::mutex lock;
    struct Callback {
        uint64_t function, data;
        int64_t due_ns;
    };
    std::vector<Callback> callbacks;
};

int64_t frame_period_ns() { return static_cast<int64_t>(1e9 / display_info().refresh_rate); }

void arm_frame_clock(FrameClock* clock, int64_t due_ns) {
    // The frame after `due`, on a grid all threads share.
    const int64_t period = frame_period_ns(), at = std::max(due_ns, monotonic_ns());
    const int64_t next = (at / period + 1) * period;
    const struct { int64_t interval_s, interval_ns, value_s, value_ns; } spec{0, 0, next / 1000000000, next % 1000000000};
    constexpr u64 kAbsolute = 1;
    sys_raw(86, static_cast<u64>(clock->timer), kAbsolute, reinterpret_cast<u64>(&spec), 0);
}

bool run_frame(GuestThread& t, FrameClock* clock) {
    uint64_t expirations = 0;
    sys_raw(63, static_cast<u64>(clock->timer), reinterpret_cast<u64>(&expirations), 8);
    const int64_t period = frame_period_ns(), now = monotonic_ns(), frame = now / period * period;
    std::vector<FrameClock::Callback> due;
    int64_t next = 0;
    {
        std::lock_guard<std::mutex> held(clock->lock);
        std::vector<FrameClock::Callback> rest;
        for (const auto& c : clock->callbacks) (c.due_ns <= now ? due : rest).push_back(c);
        clock->callbacks = std::move(rest);
        for (const auto& c : clock->callbacks) next = next ? std::min(next, c.due_ns) : c.due_ns;
    }
    if (next) arm_frame_clock(clock, next);
    for (const auto& c : due) call_guest(t, c.function, {static_cast<u64>(frame), c.data});
    return true;
}

uint64_t AChoreographer_getInstance_() {
    static thread_local FrameClock* clock = nullptr;
    if (!t_looper) return 0;
    if (!clock) {
        auto* c = new FrameClock();  // for the thread's life, as on Android
        c->timer = static_cast<int>(sys_raw(85, 1 /* CLOCK_MONOTONIC */, O_NONBLOCK_ | O_CLOEXEC_));
        if (c->timer < 0 || !looper_add_host_fd(t_looper, c->timer, kEventInput, [c](GuestThread& t, int) { return run_frame(t, c); })) {
            delete c;
            return 0;
        }
        clock = c;
    }
    return reinterpret_cast<uint64_t>(clock);
}
void post_frame(FrameClock* clock, uint64_t callback, uint64_t data, int64_t delay_ms) {
    if (!clock || !callback) return;
    int64_t first = delay_ms > 0 ? monotonic_ns() + delay_ms * 1000000 : 0;
    {
        std::lock_guard<std::mutex> held(clock->lock);
        clock->callbacks.push_back({callback, data, first});
        for (const auto& c : clock->callbacks) first = std::min(first, c.due_ns);
    }
    arm_frame_clock(clock, first);
}
void AChoreographer_postFrameCallback_(FrameClock* c, uint64_t callback, uint64_t data) { post_frame(c, callback, data, 0); }
void AChoreographer_postFrameCallbackDelayed_(FrameClock* c, uint64_t callback, uint64_t data, uint32_t delay) {
    post_frame(c, callback, data, delay);
}
void AChoreographer_registerRefreshRateCallback_(CallArg call, FrameClock*, uint64_t callback, uint64_t data) {
    // Told once: the rate does not change.
    if (callback) call_guest(call->thread(), callback, {static_cast<u64>(frame_period_ns()), data});
}
void AChoreographer_unregisterRefreshRateCallback_(FrameClock*, uint64_t, uint64_t) {}

// ANativeActivity: { callbacks, vm, env, clazz, ... }. Any thread may ask;
// android.app.NativeActivity does it on the main thread.
template <typename... Ints>
void activity_request(uint64_t activity, const char* method, Ints... arguments) {
    if (!activity) return;
    JNIEnv* env = jni::host_env();
    auto object = reinterpret_cast<jobject>(reinterpret_cast<const uint64_t*>(activity)[3]);
    if (!object) return;
    jclass cls = env->GetObjectClass(object);
    const std::string signature = "(" + std::string(sizeof...(arguments), 'I') + ")V";
    if (jmethodID m = env->GetMethodID(cls, method, signature.c_str())) env->CallVoidMethod(object, m, static_cast<jint>(arguments)...);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
    env->DeleteLocalRef(cls);
}
void ANativeActivity_finish_(uint64_t activity) { activity_request(activity, "requestFinish"); }
void ANativeActivity_setWindowFormat_(uint64_t activity, int format) { activity_request(activity, "requestWindowFormat", format); }
void ANativeActivity_setWindowFlags_(uint64_t activity, uint32_t add, uint32_t remove) {
    activity_request(activity, "requestWindowFlags", static_cast<int>(add), static_cast<int>(add | remove));
}
// A window has the keyboard always; headset apps get one to type into.
void ANativeActivity_showSoftInput_(uint64_t, uint32_t) { display_show_keyboard({}); }
void ANativeActivity_hideSoftInput_(uint64_t, uint32_t) { display_hide_keyboard(); }

}  // namespace

Looper* thread_looper(bool prepare) {
    if (!t_looper && prepare) t_looper = looper_new(true);
    return t_looper;
}
void drop_thread_looper() {
    // Another thread may have the last reference.
    if (Looper* l = std::exchange(t_looper, nullptr)) ALooper_release_(l);
}
bool looper_add_fd(Looper* l, int fd, int ident, int events, uint64_t callback, uint64_t data) {
    return ALooper_addFd_(l, fd, ident, events, callback, data) == 1;
}
bool looper_add_host_fd(Looper* l, int fd, int events, std::function<bool(GuestThread&, int)> host) {
    return l && add_request(l, fd, {kPollCallback, events, 0, 0, std::move(host)}) == 1;
}
void looper_remove_fd(Looper* l, int fd) { ALooper_removeFd_(l, fd); }

struct LooperWatch {
    Looper* looper;
    SharedEvent wake;  // the loop's
    os::Event resume = os::event_create();
    std::atomic<bool> ended{false};

    LooperWatch(Looper* l, SharedEvent w) : looper(l), wake(std::move(w)) {
        ALooper_acquire_(l);
        std::lock_guard<std::mutex> held(l->lock);
        l->watch_fd = add_eventfd(l);
    }
    ~LooperWatch() {
        os::event_close(resume);
        {
            std::lock_guard<std::mutex> held(looper->lock);
            sys_raw(57, static_cast<u64>(std::exchange(looper->watch_fd, -1)));
        }
        ALooper_release_(looper);
    }
    void run() {
        libc::adopt_current_thread()->sigmask = ~0ull;  // signals are for the app's own threads
        while (!ended) {
            EpollEvent event;
            const i64 n = sys_raw(22, static_cast<u64>(looper->epoll_fd), reinterpret_cast<u64>(&event), 1, static_cast<u64>(i64{-1}), 0, 8);
            if (n < 0 && n != -EINTR_) return;
            if (n <= 0 || ended) continue;
            if (event.data == static_cast<uint64_t>(looper->watch_fd)) {
                drain_eventfd(looper->watch_fd);
                continue;
            }
            os::event_set(wake.get());
            os::event_wait(resume);  // until the loop has taken what is ready
        }
    }
};

void looper_watch(std::shared_ptr<LooperWatch>& watch, const SharedEvent& wake) {
    if (watch || !t_looper) return;
    {
        std::lock_guard<std::mutex> held(t_looper->lock);
        if (t_looper->requests.empty()) return;
    }
    auto made = std::make_shared<LooperWatch>(t_looper, wake);
    std::thread([made]() mutable {
        made->run();
        made.reset();  // may close the looper, which takes a guest thread
        libc::release_adopted_thread();
    }).detach();
    // The loop's reference ends the watch.
    watch = std::shared_ptr<LooperWatch>(made.get(), [made](LooperWatch* w) {
        w->ended = true;
        signal_eventfd(w->looper->watch_fd);
        os::event_set(w->resume);
    });
}

void looper_run_ready(GuestThread& t, LooperWatch* watch) {
    if (!watch) return;
    poll_once(t, 0, nullptr, nullptr, nullptr);
    os::event_set(watch->resume);
}

void* native_window_host(uint64_t address, int32_t width, int32_t height) {
    NativeWindowHle* w = native_window(address);
    if (!w) return nullptr;
    // Undisplayed views have no place on a screen: a plain window mirrors the surface.
    if (display_info().kind == DisplayKind::kNone) return host_window_for(address, width, height);
    return surface_window(w->handle, width, height);
}

uint64_t native_window_open(JNIEnv* env, jobject surface) { return window_of(env, surface); }
void native_window_release(uint64_t address) { ANativeWindow_release_(reinterpret_cast<NativeWindowHle*>(address)); }

NativeWindowHle* native_window(uint64_t address) {
    auto* w = reinterpret_cast<NativeWindowHle*>(address);
    std::lock_guard<std::mutex> held(g_windows_lock);
    return g_windows.count(w) ? w : nullptr;
}

void set_app_configuration(AppConfiguration configuration) {
    std::lock_guard lock(g_app_configuration_lock);
    g_app_configuration = std::move(configuration);
}

void native_window_resized(uint64_t handle, int32_t width, int32_t height) {
    std::lock_guard<std::mutex> held(g_windows_lock);
    for (NativeWindowHle* w : g_windows) {
        if (w->handle != handle) continue;
        w->surface_width = width;
        w->surface_height = height;
    }
}

void native_window_size(NativeWindowHle* w, int32_t* width, int32_t* height) {
    if (!w) {
        *width = *height = 0;
        return;
    }
    *width = w->width > 0 ? w->width : w->surface_width.load();
    *height = w->height > 0 ? w->height : w->surface_height.load();
}

void register_libandroid() {
    set_android_window_host(&native_window_host);
    HostLibrary& lib = host_library("libandroid.so");
    constexpr auto R = HostCallMode::RunLoop;
    lib.fn<&ALooper_forThread_>("ALooper_forThread");
    lib.fn<&ALooper_prepare_>("ALooper_prepare");
    lib.fn<&ALooper_acquire_>("ALooper_acquire");
    lib.fn<&ALooper_release_>("ALooper_release");
    lib.fn<&ALooper_wake_>("ALooper_wake");
    lib.fn<&ALooper_addFd_>("ALooper_addFd");
    lib.fn<&ALooper_removeFd_>("ALooper_removeFd");
    lib.fn<&ALooper_pollOnce_>("ALooper_pollOnce", R);
    lib.fn<&ALooper_pollAll_>("ALooper_pollAll", R);
    lib.fn<&ANativeWindow_fromSurface_>("ANativeWindow_fromSurface", R);
    lib.fn<&ANativeWindow_toSurface_>("ANativeWindow_toSurface", R);
    lib.fn<&ANativeWindow_acquire_>("ANativeWindow_acquire");
    lib.fn<&ANativeWindow_release_>("ANativeWindow_release", R);
    lib.fn<&ANativeWindow_getWidth_>("ANativeWindow_getWidth");
    lib.fn<&ANativeWindow_getHeight_>("ANativeWindow_getHeight");
    lib.fn<&ANativeWindow_getFormat_>("ANativeWindow_getFormat");
    lib.fn<&ANativeWindow_setBuffersGeometry_>("ANativeWindow_setBuffersGeometry");
    lib.fn<&ANativeWindow_ok2_>("ANativeWindow_setBuffersTransform");
    lib.fn<&ANativeWindow_ok2_>("ANativeWindow_setBuffersDataSpace");
    lib.fn<&ANativeWindow_ok_>("ANativeWindow_getBuffersDataSpace");
    lib.fn<&ANativeWindow_setFrameRate_>("ANativeWindow_setFrameRate");
    lib.fn<&ANativeWindow_ok_>("ANativeWindow_tryAllocateBuffers");
    lib.fn<&ANativeWindow_lock_>("ANativeWindow_lock");
    lib.fn<&ANativeWindow_unlockAndPost_>("ANativeWindow_unlockAndPost");
    lib.fn<&AAssetManager_fromJava_>("AAssetManager_fromJava");
    lib.fn<&AAssetManager_open_>("AAssetManager_open");
    lib.fn<&AAssetManager_openDir_>("AAssetManager_openDir");
    lib.fn<&AAssetDir_getNextFileName_>("AAssetDir_getNextFileName");
    lib.fn<&AAssetDir_rewind_>("AAssetDir_rewind");
    lib.fn<&AAssetDir_close_>("AAssetDir_close");
    lib.fn<&AAsset_read_>("AAsset_read");
    lib.fn<&AAsset_seek_>("AAsset_seek");
    lib.fn<&AAsset_seek64_>("AAsset_seek64");
    lib.fn<&AAsset_close_>("AAsset_close");
    lib.fn<&AAsset_getBuffer_>("AAsset_getBuffer");
    lib.fn<&AAsset_getLength_>("AAsset_getLength");
    lib.fn<&AAsset_getLength_>("AAsset_getLength64");
    lib.fn<&AAsset_getRemainingLength_>("AAsset_getRemainingLength");
    lib.fn<&AAsset_getRemainingLength_>("AAsset_getRemainingLength64");
    lib.fn<&AAsset_isAllocated_>("AAsset_isAllocated");
    lib.fn<&AAsset_openFileDescriptor_>("AAsset_openFileDescriptor");
    lib.fn<&AAsset_openFileDescriptor64_>("AAsset_openFileDescriptor64");
    lib.fn<&AConfiguration_new_>("AConfiguration_new");
    lib.fn<&AConfiguration_delete_>("AConfiguration_delete");
    lib.fn<&AConfiguration_fromAssetManager_>("AConfiguration_fromAssetManager");
    lib.fn<&AConfiguration_copy_>("AConfiguration_copy");
    lib.fn<&AConfiguration_getDensity_>("AConfiguration_getDensity");
    lib.fn<&AConfiguration_getOrientation_>("AConfiguration_getOrientation");
    lib.fn<&AConfiguration_getScreenSize_>("AConfiguration_getScreenSize");
    lib.fn<&AConfiguration_getSdkVersion_>("AConfiguration_getSdkVersion");
    lib.fn<&AConfiguration_getScreenWidthDp_>("AConfiguration_getScreenWidthDp");
    lib.fn<&AConfiguration_getScreenHeightDp_>("AConfiguration_getScreenHeightDp");
    lib.fn<&AConfiguration_getSmallestScreenWidthDp_>("AConfiguration_getSmallestScreenWidthDp");
    lib.fn<&AConfiguration_getTouchscreen_>("AConfiguration_getTouchscreen");
    lib.fn<&AConfiguration_getKeyboard_>("AConfiguration_getKeyboard");
    lib.fn<&AConfiguration_getNavigation_>("AConfiguration_getNavigation");
    lib.fn<&AConfiguration_getUiModeType_>("AConfiguration_getUiModeType");
    lib.fn<&AConfiguration_getUiModeNight_>("AConfiguration_getUiModeNight");
    lib.fn<&AConfiguration_getLayoutDirection_>("AConfiguration_getLayoutDirection");
    lib.fn<&AConfiguration_getKeysHidden_>("AConfiguration_getKeysHidden");
    lib.fn<&AConfiguration_getNavHidden_>("AConfiguration_getNavHidden");
    lib.fn<&AConfiguration_getScreenLong_>("AConfiguration_getScreenLong");
    lib.fn<&AConfiguration_getScreenRound_>("AConfiguration_getScreenRound");
    lib.fn<&AConfiguration_getMcc_>("AConfiguration_getMcc");
    lib.fn<&AConfiguration_getMnc_>("AConfiguration_getMnc");
    lib.fn<&AConfiguration_getLanguage_>("AConfiguration_getLanguage");
    lib.fn<&AConfiguration_setLanguage_>("AConfiguration_setLanguage");
    lib.fn<&AConfiguration_setCountry_>("AConfiguration_setCountry");
    lib.fn<&AConfiguration_diff_>("AConfiguration_diff");
    lib.fn<&AConfiguration_match_>("AConfiguration_match");
    lib.fn<&AConfiguration_isBetterThan_>("AConfiguration_isBetterThan");
    lib.fn<&AConfiguration_setDensity_>("AConfiguration_setDensity");
    lib.fn<&AConfiguration_setOrientation_>("AConfiguration_setOrientation");
    lib.fn<&AConfiguration_setScreenSize_>("AConfiguration_setScreenSize");
    lib.fn<&AConfiguration_setSdkVersion_>("AConfiguration_setSdkVersion");
    lib.fn<&AConfiguration_setScreenWidthDp_>("AConfiguration_setScreenWidthDp");
    lib.fn<&AConfiguration_setScreenHeightDp_>("AConfiguration_setScreenHeightDp");
    lib.fn<&AConfiguration_setSmallestScreenWidthDp_>("AConfiguration_setSmallestScreenWidthDp");
    lib.fn<&AConfiguration_setTouchscreen_>("AConfiguration_setTouchscreen");
    lib.fn<&AConfiguration_setKeyboard_>("AConfiguration_setKeyboard");
    lib.fn<&AConfiguration_setNavigation_>("AConfiguration_setNavigation");
    lib.fn<&AConfiguration_setUiModeType_>("AConfiguration_setUiModeType");
    lib.fn<&AConfiguration_setUiModeNight_>("AConfiguration_setUiModeNight");
    lib.fn<&AConfiguration_setLayoutDirection_>("AConfiguration_setLayoutDirection");
    lib.fn<&AConfiguration_setKeysHidden_>("AConfiguration_setKeysHidden");
    lib.fn<&AConfiguration_setNavHidden_>("AConfiguration_setNavHidden");
    lib.fn<&AConfiguration_setScreenLong_>("AConfiguration_setScreenLong");
    lib.fn<&AConfiguration_setScreenRound_>("AConfiguration_setScreenRound");
    lib.fn<&AConfiguration_setMcc_>("AConfiguration_setMcc");
    lib.fn<&AConfiguration_setMnc_>("AConfiguration_setMnc");
    lib.fn<&AConfiguration_getCountry_>("AConfiguration_getCountry");
    lib.fn<&ASensorManager_getInstance_>("ASensorManager_getInstance");
    lib.fn<&ASensorManager_getInstanceForPackage_>("ASensorManager_getInstanceForPackage");
    lib.fn<&ASensorManager_getSensorList_>("ASensorManager_getSensorList");
    lib.fn<&ASensorManager_getDefaultSensor_>("ASensorManager_getDefaultSensor");
    lib.fn<&ASensorManager_createEventQueue_>("ASensorManager_createEventQueue");
    lib.fn<&ASensorManager_destroyEventQueue_>("ASensorManager_destroyEventQueue");
    lib.fn<&ASensorEventQueue_enableSensor_>("ASensorEventQueue_enableSensor");
    lib.fn<&ASensorEventQueue_disableSensor_>("ASensorEventQueue_disableSensor");
    lib.fn<&ASensorEventQueue_setEventRate_>("ASensorEventQueue_setEventRate");
    lib.fn<&ASensorEventQueue_hasEvents_>("ASensorEventQueue_hasEvents");
    lib.fn<&ASensorEventQueue_getEvents_>("ASensorEventQueue_getEvents");
    lib.fn<&ASensor_getName_>("ASensor_getName");
    lib.fn<&ASensor_getVendor_>("ASensor_getVendor");
    lib.fn<&ASensor_getType_>("ASensor_getType");
    lib.fn<&ASensor_getResolution_>("ASensor_getResolution");
    lib.fn<&ASensor_getMinDelay_>("ASensor_getMinDelay");
    lib.fn<&ATrace_isEnabled_>("ATrace_isEnabled");
    lib.fn<&ATrace_beginSection_>("ATrace_beginSection");
    lib.fn<&ATrace_endSection_>("ATrace_endSection");
    lib.fn<&ATrace_counter_>("ATrace_setCounter");
    lib.fn<&AChoreographer_getInstance_>("AChoreographer_getInstance");
    lib.fn<&AChoreographer_postFrameCallback_>("AChoreographer_postFrameCallback");
    lib.fn<&AChoreographer_postFrameCallback_>("AChoreographer_postFrameCallback64");
    lib.fn<&AChoreographer_postFrameCallbackDelayed_>("AChoreographer_postFrameCallbackDelayed");
    lib.fn<&AChoreographer_postFrameCallbackDelayed_>("AChoreographer_postFrameCallbackDelayed64");
    lib.fn<&AChoreographer_registerRefreshRateCallback_>("AChoreographer_registerRefreshRateCallback", R);
    lib.fn<&AChoreographer_unregisterRefreshRateCallback_>("AChoreographer_unregisterRefreshRateCallback");
    lib.fn<&ANativeActivity_finish_>("ANativeActivity_finish", R);
    lib.fn<&ANativeActivity_setWindowFormat_>("ANativeActivity_setWindowFormat", R);
    lib.fn<&ANativeActivity_setWindowFlags_>("ANativeActivity_setWindowFlags", R);
    lib.fn<&ANativeActivity_showSoftInput_>("ANativeActivity_showSoftInput");
    lib.fn<&ANativeActivity_hideSoftInput_>("ANativeActivity_hideSoftInput");
    register_libandroid_input(lib);
    // libnativewindow.so has the window functions as well.
    HostLibrary& windows = host_library("libnativewindow.so");
    register_hardware_buffers(lib, windows);
    for (const auto& [name, address] : lib.symbols())
        if (name.rfind("ANativeWindow_", 0) == 0) windows.alias(name, address);
}

}  // namespace axrb::hle
