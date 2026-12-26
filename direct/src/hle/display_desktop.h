#pragma once
// The desktop under display.cpp: the app's window, the windows of its native
// surfaces, the keyboard and the dialogs. display_windows.cpp is Win32,
// display_macos.mm Cocoa, display_headless.cpp a host without a desktop.
//
// Every function may be called from any thread; the desktop's own objects
// belong to one thread (the process's main thread on macOS).

#include "display.h"

#include "../media_picture.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace axrb::hle {

struct Rect {
    int left = 0, top = 0, right = 0, bottom = 0;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool operator==(const Rect&) const = default;
};

// --- of display.cpp, for the desktop ---------------------------------------------

// What the app's window shows: the UI over the software layers. Native layers
// paint themselves: their rectangles are added to `holes`, and the UI above
// them is display_overlay_picture's. False: there is nothing yet.
bool display_picture(std::vector<uint32_t>& pixels, int& width, int& height, std::vector<Rect>& holes);
// The UI for above the native layers, premultiplied; false when no layer needs it.
bool display_overlay_picture(std::vector<uint32_t>& pixels, int& width, int& height);
// The same two without a copy: `draw` gets the pixels while the display holds
// still, and calls nothing of it. The first asks for a part of the window only
// (`area`, cut to the picture's size); pixels are rows of `width` from the
// window's corner on, and valid inside it.
bool display_paint(Rect area, const std::function<void(const uint32_t* pixels, int width, const Rect& area, const std::vector<Rect>& holes)>& draw);
bool display_paint_overlay(const std::function<void(const uint32_t* pixels, int width, int height)>& draw);
// SystemClock.uptimeMillis, the time of input events.
int64_t display_now_ms();
// The user closed the text entry window.
void display_keyboard_closed();

// A UTF-16 unit of typed text; the code point once it is complete, else 0.
// `high` keeps the first half of a pair between calls.
inline int typed_character(char16_t unit, char16_t& high) {
    if (unit >= 0xd800 && unit < 0xdc00) {
        high = unit;
        return 0;
    }
    const char16_t first = high;
    high = 0;
    if (unit >= 0xdc00 && unit < 0xe000) return first ? 0x10000 + ((first - 0xd800) << 10) + (unit - 0xdc00) : 0;
    return unit >= 0x20 && unit != 0x7f ? unit : 0;
}

// --- the app's window ----------------------------------------------------------------

// The size and density an app of the options' size is shown at on this
// monitor: as large as it is meant to look, never larger than there is room for.
void desktop_fit(DisplayOptions& options);
// Makes the window, hidden. `size`: what is asked for, then what there is.
bool desktop_open(const std::string& title, int size[2], std::string& error);
bool desktop_is_open();
bool desktop_is_minimized();  // cheap: asked for every frame
void desktop_show(bool activate);
void desktop_resize(int width, int height);
void desktop_set_title(const std::string& title);
// Premultiplied 0xAARRGGBB, top-down. Kept for a window that is made later.
void desktop_set_icon(const std::vector<uint32_t>& pixels, int width, int height);
void desktop_repaint(const Rect* part = nullptr);
// Asks for display_overlay_picture again.
void desktop_update_overlay();
void desktop_close();  // with its layers

// --- native layers ---------------------------------------------------------------------

// A window for a swapchain, hidden: inside the app's window, or, while there
// is none, one that is on no monitor. Null: not here.
void* desktop_layer_open(const Rect& rect);
void desktop_layer_place(void* layer, const Rect& rect, bool visible, bool on_top);
void desktop_layer_close(void* layer);
// The picture of a layer, or with null of the app's window and what is in it.
bool desktop_capture(void* layer, std::vector<uint32_t>& pixels, int& width, int& height);
struct LayerPlace {
    void* layer;
    Rect rect;
    bool visible, on_top;
    void* beneath;  // a layer that is above this one; null: this one is above all others
    bool operator==(const LayerPlace&) const = default;
};
// Draws a picture that is on the GPU (media::Picture::gpu) into a layer that no
// swapchain of the app's uses, `width` x `height` pixels large, as display.cpp
// would from its pixels. False: not possible; desktop_shows_pictures says
// whether trying again makes sense.
#ifdef _WIN32
bool desktop_shows_pictures();
bool desktop_layer_show(void* layer, const media::Picture& picture, int width, int height);
// Where only `part` of the views' picture is new.
void desktop_update_overlay(const Rect& part);
// desktop_update_overlay, and in the same step these layers get their places.
void desktop_place_with_overlay(const std::vector<LayerPlace>& layers);
#else
inline void desktop_update_overlay(const Rect&) { desktop_update_overlay(); }
inline void desktop_place_with_overlay(const std::vector<LayerPlace>&) {}
inline bool desktop_shows_pictures() { return false; }
inline bool desktop_layer_show(void*, const media::Picture&, int, int) { return false; }
#endif

// --- text entry ------------------------------------------------------------------------

// `again`: the window is there, its text changed.
void desktop_show_keyboard(const TextEntry& entry, bool again);
void desktop_hide_keyboard();

}  // namespace axrb::hle
