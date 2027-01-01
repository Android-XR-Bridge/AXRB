#pragma once
// The screen of an app: where its views are drawn, where its native surfaces
// show and where input comes from. One display per process, of one kind
// (display_kind.h):
//
//   window    a desktop window; the mouse is a finger, keys are a keyboard
//   headless  the same picture kept in memory; input comes from a script and
//             screenshots go to files
//   none      nothing is drawn: windows are laid out at the display's size
//             and native surfaces get a plain mirror window (../window.h), as
//             headset apps need
//
// What is shown is made of layers. The framework draws every window's views
// into one bitmap (the UI). A SurfaceView's Surface is a layer beneath it,
// seen through the transparent rectangle the view leaves, and is filled by
// software (lockCanvas, ANativeWindow_lock) or by a swapchain on a window of
// its own (Vulkan, EGL).
//
// Threads: the display's windows belong to a thread of their own, so a busy
// app does not stall the desktop. Input waits in a queue for the app's main
// thread, which takes it in its message loop.

#include "display_kind.h"

#include "../platform/os.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace axrb::media {
struct Picture;  // ../media_picture.h
}

namespace axrb::hle {

struct DisplayOptions {
    DisplayKind kind = DisplayKind::kWindow;
    int width = 1280, height = 800, density = 160;
    bool sized = false;  // take the size as it is, whatever the monitor's scale and size
    float refresh_rate = 60;
    bool slow_when_minimized = false;  // display_draws_slowly
    std::vector<std::string> script;  // input_script.h
    std::wstring screenshot_dir;      // relative screenshot paths of the script start here
};

// Settles the display's size and density. Once, before the JVM starts.
void display_init(const DisplayOptions& options);

struct DisplayInfo {
    DisplayKind kind;
    int width, height, density;
    float refresh_rate;
};
DisplayInfo display_info();

// Waits for the end of the app's main thread, on the process's own. macOS
// shows windows from there only: its event loop runs meanwhile.
void display_wait_for_thread(os::Thread thread);

// --- the UI (the app's main thread) ------------------------------------------------

// Opens the display for the app's first window; `size` gets its size. Returns
// the bitmap views are drawn into (an arun::fw::Graphics handle), or 0 where
// nothing is drawn (kind none; `error` stays empty).
int64_t display_open(const std::string& title, int size[2], std::string& error);
// For a bitmap that is drawn into for every frame: drawing does not copy all of it
// whatever its size is (Graphics::KeepEven). Not with AXRB_DIRECT_EVEN_CANVAS=0.
void display_prepare_canvas(int64_t bitmap);
void display_set_title(const std::string& title);
// Premultiplied 0xAARRGGBB, top-down.
void display_set_icon(const std::vector<uint32_t>& pixels, int width, int height);
void display_present();
void display_close();

// --- input -----------------------------------------------------------------------------

struct DisplayEvent {
    // kUnhandledKey: a key the app's native code took from its input queue and
    // did not want.
    enum Kind { kPointer, kKey, kScroll, kResize, kBack, kUnhandledKey, kAnswer } kind = kPointer;
    int action = 0;  // MotionEvent / KeyEvent actions: 0 down, 1 up, 2 move, 3 cancel
    float x = 0, y = 0;
    struct Move {
        float x, y;
        int64_t time;
    };
    std::vector<Move> history;  // kPointer: moves before this one that the app has not seen
    float scroll = 0;  // lines, positive away from the user
    int key_code = 0, unicode = 0, meta = 0, repeat = 0;
    int width = 0, height = 0;
    int64_t question = 0;  // kAnswer: display_ask's, with the answer in `action`
    int64_t time = 0;  // SystemClock.uptimeMillis
};

// Waits until `wake` is signalled, input arrives or `timeout` milliseconds
// pass (negative: no limit). Runs the script while the app is idle.
void display_wait(os::Event wake, int timeout);
// The next input event, if any. A resize has been applied to the UI's bitmap.
bool display_next_event(DisplayEvent& event);
void display_push_event(const DisplayEvent& event);
// Whether a command of the script could not be carried out.
bool display_script_failed();

// Text entry for apps that have no window of their own to type into (kind
// none), as a headset's keyboard is for them: a small window that takes keys
// and shows what they made of the app's text. Again to change the text. False
// where the display's window takes keys anyway.
struct TextEntry {
    std::string text, hint;
    bool secret = false;
};
bool display_show_keyboard(const TextEntry& entry);
bool display_hide_keyboard();  // whether it was there
bool display_keyboard_shown();

// A dialog of such an app (question.h). The answer comes as a kAnswer event.
struct Question;
void display_ask(int64_t id, const Question& question);
void display_ask_no_more(int64_t id);

// --- the headset's picture (any thread) -------------------------------------------------

// A window of kind none's that shows what the headset does, for those who
// watch: opened with the first frame, and closing it ends the app. macOS only.
struct GameplayFrame {
    void* surface = nullptr;  // IOSurfaceRef; retained as long as needed
    bool rgba = false;        // R first, instead of B
    bool linear = false;      // 16-bit float, linear light; otherwise 8 bits, sRGB-encoded
    int x = 0, y = 0, width = 0, height = 0;
};
// Never waits: a frame that comes while the last is on its way is left out.
void display_gameplay(const GameplayFrame& frame, const std::string& title);

// --- surfaces (any thread) ----------------------------------------------------------

// `surface` is android.view.Surface.mNativeObject. A surface without a
// geometry (nothing shows it) keeps its content but is not visible.
void surface_set_geometry(uint64_t surface, int x, int y, int width, int height, bool visible, bool on_top);
void surface_release(uint64_t surface);
// A window for swapchains on the surface, made on first use: an HWND, a
// CAMetalLayer* on macOS. Null where native surfaces cannot be shown.
void* surface_window(uint64_t surface, int width, int height);
// Whether the calling thread's drawing is to slow down to ten frames a second:
// the app's window is minimised, so nobody sees it. Everything else goes on as
// ever: timers, sound, network, the activity's state and video, which has its
// own times. Not for drawing that keeps time with something that is heard or
// recorded; the two calls below say so and hold for a second.
bool display_draws_slowly();
void display_keep_thread_pace();  // this thread hands over sound
void display_keep_pace();         // pictures go through a queue (media/surface_queue.h): any thread may be the one that takes them
// If so, waits until a tenth of a second after `producer`'s last frame. For
// what an app draws, before the frame takes its turn.
void display_minimized_turn(uint64_t producer);
// Waits until the display takes another frame from `producer` (a surface or
// swapchain): one per refresh, of which two may be ahead, as in Android's
// queue of buffers. A loop that only draws thus runs at the display's rate.
void display_frame_turn(uint64_t producer);
// A software frame. `draw` makes its width * height pixels, 0xAARRGGBB with any
// alpha, in a buffer that comes back frame after frame. Takes its turn.
void surface_post(uint64_t surface, int width, int height, const std::function<void(std::vector<uint32_t>& pixels)>& draw);
// A codec's picture for a surface without a queue (media/surface_queue.h),
// converted when and where it shows. Takes its turn.
void surface_show(uint64_t surface, std::shared_ptr<const media::Picture> picture);
// Whether it does. With AXRB_DIRECT_VIDEO_WINDOW=0 it converts them at once, all of them, for surface_post.
bool surfaces_keep_pictures();
// Whether pictures for the surface had best stay on the GPU (media::Picture::gpu).
bool surface_shows_gpu_pictures(uint64_t surface);
// Writes what the display shows as a PNG; an error text or "".
std::string display_screenshot(const std::wstring& path);

}  // namespace axrb::hle
