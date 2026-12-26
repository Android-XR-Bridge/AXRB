#include "display_desktop.h"

#include "input_script.h"
#include "question.h"
#include "ui_frame.h"
#include "media/surface_queue.h"
#include "video_texture.h"

#include "../app.h"
#include "../kernel.h"
#include "../log.h"
#include "../platform/host_fs.h"
#include "../platform/text.h"
#include "../vfs.h"
#include "../window.h"

#include "render.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace axrb::hle {

namespace {

using arun::fw::Graphics;
using arun::fw::NativeBitmap;

constexpr uint32_t kBackground = 0xff000000;
// The script waits for the app to have nothing due this soon, but not longer
// than kScriptPatienceMs: an app that animates all the time is never idle.
constexpr int kIdleMs = 250;
constexpr int64_t kScriptPatienceMs = 1000;

int64_t now_ms() { return display_now_ms(); }

struct Layer {
    Rect rect;
    bool visible = false, on_top = false;
    void* window = nullptr;          // for swapchains: the desktop's
    bool video = false;              // `window` shows `picture` (show_on_gpu), no swapchain of the app's
    enum { kInPlace, kMoved, kResized } place = kInPlace;  // the video's window follows with the next picture of the views
    // The last software frame: pixels, or a codec's picture as it came.
    std::vector<uint32_t> pixels;
    media::PicturePtr picture;
    int width = 0, height = 0;
    std::vector<uint32_t> spare;     // the pixels before those, for the next frame
};

struct Display {
    DisplayOptions options;
    Graphics* graphics = nullptr;
    NativeBitmap* ui = nullptr;  // main thread
    bool open = false;           // main thread
    bool transparent_ui = false; // main thread: the UI has holes for layers
    bool overlay = false;        // main thread: the UI was shown above native layers
    // Held while a layer gets, fills or loses its `video` window. Taken before
    // `lock`, and never on the desktop's thread, which the holder waits for.
    std::mutex showing;
    std::vector<uint32_t> next;  // main thread: the UI shown before, for the next one
    std::vector<uint32_t> part;  // main thread: what is new of it

    std::mutex lock;  // everything below
    std::vector<uint32_t> shown;  // the last presented UI, premultiplied
    int shown_width = 0, shown_height = 0;
    std::vector<uint32_t> composed;  // display_paint's, while there are layers
    std::map<uint64_t, Layer> layers;
    std::deque<DisplayEvent> events;

    const os::Event input = os::event_create();
    std::atomic<bool> keyboard_shown{false};
    std::map<int64_t, Question> questions;  // main thread: a script's, which answers them

    // The script (main thread).
    std::vector<ScriptCommand> script;
    size_t next_command = 0;
    char16_t high_surrogate = 0;
    int64_t command_due = 0;      // not before
    std::atomic<bool> script_failed{false};
    std::deque<DisplayEvent> later;  // events with a time still to come
};

Display& display() {
    static Display* d = new Display();
    return *d;
}

// Enough for seconds of a fast mouse.
constexpr size_t kMaxHistory = 4096;

void push(const DisplayEvent& e) {
    Display& d = display();
    {
        std::lock_guard<std::mutex> held(d.lock);
        // Of consecutive resizes only the latest matters. Consecutive moves become one that has the others in its
        // history (MotionEvent.getHistorySize): a busy app gets no more events than it can take, and loses none.
        if (!d.events.empty()) {
            DisplayEvent& last = d.events.back();
            if (e.kind == DisplayEvent::kResize && last.kind == e.kind) {
                last = e;
                os::event_set(d.input);
                return;
            }
            if (e.kind == DisplayEvent::kPointer && last.kind == e.kind && e.action == 2 && last.action == 2) {
                if (last.history.size() < kMaxHistory) last.history.push_back({last.x, last.y, last.time});
                last.x = e.x;
                last.y = e.y;
                last.time = e.time;
                os::event_set(d.input);
                return;
            }
        }
        d.events.push_back(e);
    }
    os::event_set(d.input);
}

// --- composition (d.lock held) -----------------------------------------------------

// Row `y` of what a picture shows.
void picture_row(const media::Picture& p, int y, uint32_t* out) {
    const uint32_t row = static_cast<uint32_t>(y) + p.crop_y;
    if (p.format == media::Picture::Format::kNv12) {
        const uint32_t x = p.crop_x & ~1u;  // chroma is shared by pairs
        const uint8_t* chroma = p.bytes.data() + size_t{p.width} * p.height + size_t{(p.width + 1) / 2} * 2 * (row / 2) + x;
        media::nv12_row(p.bytes.data() + size_t{p.width} * row + x, chroma, reinterpret_cast<uint8_t*>(out), p.crop_width, media::yuv_matrix(p), true);
        return;
    }
    std::memcpy(out, p.bytes.data() + (size_t{p.width} * row + p.crop_x) * 4, size_t{p.crop_width} * 4);
    if (p.format == media::Picture::Format::kRgba)
        for (uint32_t x = 0; x < p.crop_width; ++x) out[x] = (out[x] & 0xff00ff00u) | (out[x] >> 16 & 0xff) | (out[x] & 0xff) << 16;
}

// A layer's part of the display's row `y`; `line` is room for a row of its picture.
void draw_layer(const Layer& layer, int y, uint32_t* target, const Rect& area, std::vector<uint32_t>& line) {
    const int w = layer.rect.width(), h = layer.rect.height();
    if (!layer.visible || (layer.picture ? !layer.picture->valid() : layer.pixels.empty()) || w <= 0 || h <= 0) return;
    const int left = std::max(area.left, layer.rect.left), right = std::min(area.right, layer.rect.right);
    if (y < layer.rect.top || y >= layer.rect.bottom || left >= right) return;
    const int row = static_cast<int>((y - layer.rect.top) * static_cast<int64_t>(layer.height) / h);
    const uint32_t* source;
    if (layer.picture) {
        line.resize(static_cast<size_t>(layer.width));
        picture_row(*layer.picture, row, line.data());
        source = line.data();
    } else {
        source = layer.pixels.data() + static_cast<size_t>(row) * layer.width;
    }
    if (w == layer.width) {
        for (int x = left; x < right; ++x) target[x] = source[x - layer.rect.left] | 0xff000000u;
    } else {
        for (int x = left; x < right; ++x) target[x] = source[(x - layer.rect.left) * static_cast<int64_t>(layer.width) / w] | 0xff000000u;
    }
}

// The rows of `area` from `top` to `bottom`. Without the UI, layers that have
// a window are left out: they and the UI above them show themselves.
void compose_rows(const Display& d, bool with_ui, uint32_t* out, const Rect& area, int top, int bottom) {
    std::vector<uint32_t> line;
    for (int y = top; y < bottom; ++y) {
        uint32_t* const row = out + static_cast<size_t>(y) * d.shown_width;
        std::fill(row + area.left, row + area.right, kBackground);
        for (const auto& [id, layer] : d.layers)
            if (!layer.on_top && (with_ui || !layer.window)) draw_layer(layer, y, row, area, line);
        if (with_ui) {
            const uint32_t* const ui = d.shown.data() + static_cast<size_t>(y) * d.shown_width;
            for (int x = area.left; x < area.right; ++x) {
                const uint32_t s = ui[x], a = s >> 24;
                if (a == 255) row[x] = s;
                else if (s) {
                    const uint32_t b = row[x], k = 255 - a;
                    const uint32_t rb = ((b & 0xff00ff) * k + 0x800080) >> 8 & 0xff00ff;
                    const uint32_t g = ((b >> 8 & 0xff) * k + 0x80) >> 8;
                    row[x] = 0xff000000u | ((s & 0xffffff) + rb + (g << 8));
                }
            }
        }
        for (const auto& [id, layer] : d.layers)
            if (layer.on_top && (with_ui || !layer.window)) draw_layer(layer, y, row, area, line);
    }
}

// The part `area` of the display's picture; the rest of `out` is left as it is.
void compose(const Display& d, bool with_ui, std::vector<uint32_t>& out, const Rect& area) {
    out.resize(static_cast<size_t>(d.shown_width) * d.shown_height);
    const bool converts = std::any_of(d.layers.begin(), d.layers.end(), [](const auto& entry) { return entry.second.visible && entry.second.picture; });
    if (!converts || static_cast<int64_t>(area.width()) * area.height() < 640 * 480) return compose_rows(d, with_ui, out.data(), area, area.top, area.bottom);
    constexpr int kRows = 64;
    media::for_each_part(static_cast<uint32_t>((area.height() + kRows - 1) / kRows), [&](uint32_t i) {
        const int top = area.top + static_cast<int>(i) * kRows;
        compose_rows(d, with_ui, out.data(), area, top, std::min(area.bottom, top + kRows));
    });
}

bool has_window_layer(const Display& d) {
    for (const auto& [id, layer] : d.layers)
        if (layer.visible && layer.window) return true;
    return false;
}

// Whether something the display draws itself is above a part of the layer: a
// window of the layer's own would hide it.
bool is_covered(const Display& d, uint64_t surface, const Layer& layer) {
    return std::any_of(d.layers.begin(), d.layers.end(), [&](const auto& entry) {
        const Layer& other = entry.second;
        const Rect &a = layer.rect, &b = other.rect;
        return entry.first != surface && other.visible && !other.window && (other.picture || !other.pixels.empty()) &&
               std::pair(other.on_top, entry.first) > std::pair(layer.on_top, surface) && a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
    });
}

// A layer with a window, for desktop_place_with_overlay. Among videos, and between them
// and swapchains, the order is that of compose_rows.
LayerPlace place_of(const Display& d, uint64_t surface, const Layer& layer) {
    LayerPlace place{layer.window, layer.rect, layer.visible, layer.on_top, nullptr};
    for (auto it = d.layers.upper_bound(surface); it != d.layers.end() && !place.beneath; ++it)
        if (it->second.on_top == layer.on_top && (it->second.video || layer.video)) place.beneath = it->second.window;
    return place;
}

// --- decoded video on the GPU (d.lock not held) ---------------------------------------

constexpr int kLargestPicture = 16384;  // of Direct3D 11

// The layer shows `picture` from now on, which becomes the one before it: that
// goes without the lock. d.lock held.
void set_picture(Layer& layer, media::PicturePtr& picture) {
    if (picture) {
        layer.width = static_cast<int>(picture->crop_width);
        layer.height = static_cast<int>(picture->crop_height);
    }
    layer.picture.swap(picture);
    layer.pixels = {};
    layer.spare = {};
}

// Gives a layer a picture the GPU has, or with null the one it has already in
// its present place, and shows it in a window of its own. False: the display's
// own picture is what shows the layer.
bool show_on_gpu(Display& d, uint64_t surface, media::PicturePtr picture = nullptr) {
    std::lock_guard<std::mutex> showing(d.showing);
    const bool same = !picture;
    Rect rect;
    bool possible;
    void* window;
    {
        std::lock_guard<std::mutex> held(d.lock);
        const auto it = d.layers.find(surface);
        if (it == d.layers.end()) return false;
        Layer& layer = it->second;
        if (same) picture = layer.picture;
        if (!picture || !picture->gpu) return false;
        const bool hidden = !layer.visible || layer.rect.width() <= 0 || layer.rect.height() <= 0;
        if (hidden || (layer.window && !layer.video)) {
            set_picture(layer, picture);
            return false;
        }
        rect = layer.rect;
        window = layer.window;
        possible = desktop_shows_pictures() && rect.width() <= kLargestPicture && rect.height() <= kLargestPicture && !is_covered(d, surface, layer);
    }
    const bool opened = !window && possible && desktop_is_open();
    if (opened) window = desktop_layer_open(rect);
    bool shown = window && possible && desktop_layer_show(window, *picture, rect.width(), rect.height());
    const auto take = [&](media::PicturePtr picture, void* its_window) {
        std::lock_guard<std::mutex> held(d.lock);
        Layer& layer = d.layers[surface];
        if (picture && (!same || layer.picture)) set_picture(layer, picture);
        layer.window = its_window;
        layer.video = its_window != nullptr;
    };
    if (shown) {
        take(picture, window);
        if (!opened) return true;
        LOGI("display", "surface %llu: a %dx%d window for its video", static_cast<unsigned long long>(surface), rect.width(), rect.height());
        for (LayerPlace place{}, next{}; shown; place = next) {  // which may change until it has it
            {
                std::lock_guard<std::mutex> held(d.lock);
                next = place_of(d, surface, d.layers[surface]);
            }
            if (next == place) break;
            desktop_place_with_overlay({next});
            if (next.rect.width() == rect.width() && next.rect.height() == rect.height()) continue;
            rect = next.rect;
            shown = !next.visible || desktop_layer_show(window, *picture, rect.width(), rect.height());
        }
        desktop_repaint();
        if (shown && desktop_shows_pictures()) return true;
    }
    // Not possible there: the pixels are needed after all. When they are lost
    // too, what the window shows stays until there is another picture.
    picture = media::picture_in_memory(std::move(picture));
    if (!picture && window && !opened) return true;
    take(std::move(picture), nullptr);
    if (window) desktop_layer_close(window);
    return false;
}

// Takes the window away: the surface shows something else now. d.showing held.
void end_video(Display& d, uint64_t surface) {
    void* window = nullptr;
    {
        std::lock_guard<std::mutex> held(d.lock);
        const auto it = d.layers.find(surface);
        if (it == d.layers.end() || !it->second.video) return;
        window = std::exchange(it->second.window, nullptr);
        it->second.video = false;
    }
    if (window) desktop_layer_close(window);
}

// Shows videos again that a layer drawn by the display now covers, or whose
// windows are of no use any more.
void check_videos(Display& d, uint64_t surface) {
    std::vector<uint64_t> covered;
    {
        std::lock_guard<std::mutex> held(d.lock);
        for (const auto& [id, layer] : d.layers)
            if (id != surface && layer.video && (is_covered(d, id, layer) || !desktop_shows_pictures())) covered.push_back(id);
    }
    for (const uint64_t id : covered) show_on_gpu(d, id);
}

// --- the script (main thread) --------------------------------------------------------

void script_error(const std::string& text) {
    display().script_failed = true;
    LOGE("script", "%s", text.c_str());
}

void load_script(Display& d) {
    int line_number = 0;
    for (const std::string& line : d.options.script) {
        ++line_number;
        ScriptCommand command;
        bool empty = false;
        std::string error;
        if (!parse_script_line(line, command, empty, error)) script_error("line " + std::to_string(line_number) + ": " + error);
        else if (!empty) d.script.push_back(std::move(command));
    }
}

void answer_question(int64_t id, int index) {
    DisplayEvent e;
    e.kind = DisplayEvent::kAnswer;
    e.question = id;
    e.action = index;
    push(e);
}

void run_command(Display& d, const ScriptCommand& c) {
    const int64_t now = now_ms();
    auto pointer = [&](int action, float x, float y, int64_t at) {
        DisplayEvent e;
        e.action = action;
        e.x = x;
        e.y = y;
        e.time = at;
        if (at <= now) push(e);
        else d.later.push_back(e);
    };
    auto key = [&](int code, int unicode) {
        DisplayEvent e;
        e.kind = DisplayEvent::kKey;
        e.key_code = code;
        e.unicode = unicode;
        e.time = now;
        push(e);
        e.action = 1;
        push(e);
    };
    const std::vector<float>& n = c.numbers;
    switch (c.kind) {
        case ScriptCommand::kTap:
        case ScriptCommand::kLongPress: {
            const int64_t held = c.kind == ScriptCommand::kTap ? 50 : 700;
            pointer(0, n[0], n[1], now);
            pointer(1, n[0], n[1], now + held);
            d.command_due = now + held;
            break;
        }
        case ScriptCommand::kSwipe: {
            const float ms = n.size() > 4 ? std::max(16.0f, n[4]) : 300.0f;
            const int steps = std::max(2, static_cast<int>(ms / 16));
            for (int i = 0; i <= steps; ++i) {
                const float f = static_cast<float>(i) / static_cast<float>(steps);
                pointer(i == 0 ? 0 : 2, n[0] + (n[2] - n[0]) * f, n[1] + (n[3] - n[1]) * f, now + static_cast<int64_t>(ms * f));
            }
            pointer(1, n[2], n[3], now + static_cast<int64_t>(ms) + 1);
            d.command_due = now + static_cast<int64_t>(ms) + 1;
            break;
        }
        case ScriptCommand::kScroll: {
            DisplayEvent e;
            e.kind = DisplayEvent::kScroll;
            e.x = n[0];
            e.y = n[1];
            e.scroll = n[2];
            e.time = now;
            push(e);
            break;
        }
        case ScriptCommand::kType:
            for (const char16_t unit : to_utf16(widen(c.text)))
                if (const int code_point = typed_character(unit, d.high_surrogate)) key(0, code_point);
            break;
        case ScriptCommand::kKey: key(c.key_code, 0); break;
        case ScriptCommand::kWait: d.command_due = now + static_cast<int64_t>(n[0]); break;
        case ScriptCommand::kResize: {
            const int w = static_cast<int>(n[0]), h = static_cast<int>(n[1]);
            if (w < 64 || h < 64 || w > 16384 || h > 16384) {
                script_error("cannot resize to " + std::to_string(w) + "x" + std::to_string(h));
                break;
            }
            if (desktop_is_open()) {
                desktop_resize(w, h);
            } else {
                DisplayEvent e;
                e.kind = DisplayEvent::kResize;
                e.width = w;
                e.height = h;
                push(e);
            }
            break;
        }
        case ScriptCommand::kScreenshot: {
            std::filesystem::path path = os::fs_path(widen(c.text));
            if (path.is_relative() && !d.options.screenshot_dir.empty()) path = os::fs_path(d.options.screenshot_dir) / path;
            const std::string error = display_screenshot(path.wstring());
            if (!error.empty()) script_error("screenshot " + c.text + ": " + error);
            else LOGI("script", "screenshot %s", narrow(path.wstring()).c_str());
            break;
        }
        case ScriptCommand::kBack: push(DisplayEvent{DisplayEvent::kBack}); break;
        case ScriptCommand::kAnswer: {
            for (const auto& [id, question] : d.questions)
                for (size_t i = 0; i < question.answers.size(); ++i) {
                    if (question.answers[i] != c.text) continue;
                    answer_question(id, static_cast<int>(i));
                    d.questions.erase(id);
                    return;
                }
            script_error("answer " + c.text + ": no dialog has it");
            break;
        }
        case ScriptCommand::kClose: request_session_end("closed by the script"); break;
    }
}

}  // namespace

// --- for the desktop ---------------------------------------------------------------------

int64_t display_now_ms() { return monotonic_ns() / 1000000; }

void display_keyboard_closed() { display().keyboard_shown = false; }

bool display_picture(std::vector<uint32_t>& pixels, int& width, int& height, std::vector<Rect>& holes) {
    Display& d = display();
    std::lock_guard<std::mutex> held(d.lock);
    width = d.shown_width;
    height = d.shown_height;
    for (const auto& [id, layer] : d.layers)
        if (layer.visible && layer.window) holes.push_back(layer.rect);
    if (d.shown.empty()) return false;
    if (d.layers.empty()) pixels = d.shown;
    else compose(d, holes.empty(), pixels, {0, 0, width, height});
    return true;
}

bool display_paint(Rect area, const std::function<void(const uint32_t* pixels, int width, const Rect& area, const std::vector<Rect>& holes)>& draw) {
    Display& d = display();
    std::lock_guard<std::mutex> held(d.lock);
    if (d.shown.empty()) return false;
    area = {std::max(area.left, 0), std::max(area.top, 0), std::min(area.right, d.shown_width), std::min(area.bottom, d.shown_height)};
    if (area.left >= area.right || area.top >= area.bottom) return true;
    std::vector<Rect> holes;
    for (const auto& [id, layer] : d.layers)
        if (layer.visible && layer.window) holes.push_back(layer.rect);
    if (d.layers.empty()) {
        draw(d.shown.data(), d.shown_width, area, holes);
    } else {
        compose(d, holes.empty(), d.composed, area);
        draw(d.composed.data(), d.shown_width, area, holes);
    }
    return true;
}

bool display_overlay_picture(std::vector<uint32_t>& pixels, int& width, int& height) {
    Display& d = display();
    std::lock_guard<std::mutex> held(d.lock);
    if (!has_window_layer(d) || d.shown.empty()) return false;
    pixels = d.shown;
    width = d.shown_width;
    height = d.shown_height;
    return true;
}

bool display_paint_overlay(const std::function<void(const uint32_t* pixels, int width, int height)>& draw) {
    Display& d = display();
    std::lock_guard<std::mutex> held(d.lock);
    if (!has_window_layer(d) || d.shown.empty()) return false;
    draw(d.shown.data(), d.shown_width, d.shown_height);
    return true;
}

// --- set-up ------------------------------------------------------------------------------

void display_init(const DisplayOptions& options) {
    Display& d = display();
    d.options = options;
    if (d.options.kind == DisplayKind::kAuto) d.options.kind = DisplayKind::kWindow;
    if (d.options.kind == DisplayKind::kWindow && !options.sized) desktop_fit(d.options);
    load_script(d);
    LOGI("display", "%s, %dx%d at %d dpi, %.0f Hz", display_kind_name(d.options.kind), d.options.width, d.options.height, d.options.density,
         d.options.refresh_rate);
}

DisplayInfo display_info() {
    Display& d = display();
    DisplayInfo info{d.options.kind, d.options.width, d.options.height, d.options.density, d.options.refresh_rate};
    std::lock_guard<std::mutex> held(d.lock);
    if (d.shown_width > 0) {
        info.width = d.shown_width;
        info.height = d.shown_height;
    }
    return info;
}

// --- the UI ------------------------------------------------------------------------------

int64_t display_open(const std::string& title, int size[2], std::string& error) {
    Display& d = display();
    size[0] = d.options.width;
    size[1] = d.options.height;
    if (d.options.kind == DisplayKind::kNone) return 0;
    if (d.open) {
        error = "the display is open already";
        return 0;
    }
    if (!d.graphics) d.graphics = Graphics::Get(&error);
    if (!d.graphics) return 0;
    if (d.options.kind == DisplayKind::kWindow && !desktop_is_open() && !desktop_open(title, size, error)) return 0;
    d.ui = d.graphics->CreateBitmap(size[0], size[1], false, &error);
    if (!d.ui) return 0;
    d.graphics->Pin(d.ui);
    display_prepare_canvas(Graphics::Handle(d.ui));
    d.graphics->EraseColor(d.ui, kBackground);
    ui_frame().open(d.graphics, d.ui);
    d.open = true;
    {
        std::lock_guard<std::mutex> held(d.lock);
        d.shown.assign(static_cast<size_t>(size[0]) * size[1], kBackground);
        d.shown_width = size[0];
        d.shown_height = size[1];
        d.events.clear();  // the window's first WM_SIZE
    }
    // A script needs no keyboard: it leaves the focus with whoever works at the desktop.
    if (desktop_is_open()) desktop_show(d.script.empty());
    return Graphics::Handle(d.ui);
}

void display_prepare_canvas(int64_t bitmap) {
#ifdef _WIN32
    static const char* const setting = std::getenv("AXRB_DIRECT_EVEN_CANVAS");
    if (setting && !std::strcmp(setting, "0")) return;
    std::string error;
    Graphics* const graphics = Graphics::Get(&error);
    if (NativeBitmap* const b = graphics ? graphics->Validate(bitmap) : nullptr) graphics->KeepEven(b);
#else
    static_cast<void>(bitmap);
#endif
}

void display_set_title(const std::string& title) {
    if (desktop_is_open()) desktop_set_title(title);
}

void display_set_icon(const std::vector<uint32_t>& pixels, int width, int height) {
    Display& d = display();
    if (d.options.kind != DisplayKind::kWindow || width <= 0 || height <= 0 || pixels.size() != static_cast<size_t>(width) * height) return;
    desktop_set_icon(pixels, width, height);
}

void display_present() {
    Display& d = display();
    if (!d.open) return;
    bool windows;
    if (!d.transparent_ui) {
        std::lock_guard<std::mutex> held(d.lock);
        d.transparent_ui = !d.layers.empty();  // holes need alpha
        if (d.transparent_ui) {
            d.graphics->SetHasAlpha(d.ui, true);
            ui_frame().restart();
        }
    }
    const int width = d.graphics->Width(d.ui), height = d.graphics->Height(d.ui);
    Rect part = ui_frame().finish();  // that is new
    part = {part.left, part.top, std::min(part.right, width), std::min(part.bottom, height)};
    bool whole = part.width() >= width && part.height() >= height;
#ifdef _WIN32  // ui_frame is off elsewhere
    if (!whole && part.width() > 0) whole = !d.graphics->CopyPart(d.ui, part.left, part.top, part.width(), part.height(), &d.part);
#endif
    // New memory for every picture would cost more than the copy.
    if (whole) d.graphics->CopyPixels(d.ui, &d.next);
    std::vector<LayerPlace> moved;
    std::vector<uint64_t> resized;
    {
        std::lock_guard<std::mutex> held(d.lock);
        if (whole) {
            d.shown.swap(d.next);
            d.shown_width = width;
            d.shown_height = height;
        } else {
            for (int y = 0; y < part.height(); ++y)
                std::memcpy(&d.shown[static_cast<size_t>(part.top + y) * width + part.left], &d.part[static_cast<size_t>(y) * part.width()], size_t{4} * part.width());
            if (ui_frame().checks() && d.graphics->CopyPixels(d.ui, &d.next) && d.next != d.shown) LOGE("display", "wrong pixels in the copy of the views");
        }
        windows = has_window_layer(d);
        for (auto& [id, layer] : d.layers) {
            if (layer.video && layer.place) moved.push_back(place_of(d, id, layer));
            if (layer.video && layer.place == Layer::kResized) resized.push_back(id);
            layer.place = Layer::kInPlace;
        }
    }
    if (!desktop_is_open()) return;
    // Once more after the last native layer went, to take the overlay away.
    const bool same_layers = windows == d.overlay && moved.empty();
    if (!moved.empty()) desktop_place_with_overlay(moved);
    else if (!same_layers) desktop_update_overlay();
    else if (windows && part.width() > 0) desktop_update_overlay(part);
    d.overlay = windows;
    for (const uint64_t id : resized) show_on_gpu(d, id);
    if (windows) check_videos(d, 0);
    if (!same_layers) desktop_repaint();
    else if (part.width() > 0) desktop_repaint(&part);
}

void display_close() {
    Display& d = display();
    if (!d.open) return;
    d.open = false;
    std::lock_guard<std::mutex> showing(d.showing);
    if (desktop_is_open()) desktop_close();  // the layers' windows with it
    {
        std::lock_guard<std::mutex> held(d.lock);
        if (d.options.kind == DisplayKind::kWindow)
            for (auto& [id, layer] : d.layers) layer.window = nullptr, layer.video = false;
        d.shown.clear();
        d.composed = {};
    }
    d.next = {};
    ui_frame().close();
    d.graphics->Free(d.ui);
    d.ui = nullptr;
}

// --- input ---------------------------------------------------------------------------------

void display_push_event(const DisplayEvent& event) { push(event); }
bool display_script_failed() { return display().script_failed; }

bool display_next_event(DisplayEvent& event) {
    Display& d = display();
    {
        std::lock_guard<std::mutex> held(d.lock);
        if (d.events.empty()) return false;
        event = std::move(d.events.front());
        d.events.pop_front();
    }
    if (event.kind == DisplayEvent::kResize) {
        if (!d.open) {
            d.options.width = event.width;
            d.options.height = event.height;
        } else if (event.width != d.graphics->Width(d.ui) || event.height != d.graphics->Height(d.ui)) {
            std::string error;
            if (!d.graphics->Resize(d.ui, event.width, event.height, kBackground, &error))
                LOGE("display", "cannot resize to %dx%d: %s", event.width, event.height, error.c_str());
            ui_frame().restart();
            std::lock_guard<std::mutex> held(d.lock);
            d.shown_width = d.graphics->Width(d.ui);
            d.shown_height = d.graphics->Height(d.ui);
            d.shown.assign(static_cast<size_t>(d.shown_width) * d.shown_height, kBackground);
        }
    }
    return true;
}

void display_wait(os::Event wake, int timeout) {
    Display& d = display();
    const int64_t start = now_ms();
    const bool idle = timeout < 0 || timeout >= kIdleMs;
    auto pending = [&] {
        std::lock_guard<std::mutex> held(d.lock);
        return !d.events.empty();
    };
    for (;;) {
        const int64_t now = now_ms();
        while (!d.later.empty() && d.later.front().time <= now) {
            push(d.later.front());
            d.later.pop_front();
        }
        // The script starts with the first window.
        const bool scripted = d.next_command < d.script.size() && (d.open || d.options.kind == DisplayKind::kNone);
        if (scripted && !d.command_due) d.command_due = now + kIdleMs;
        if (scripted && d.later.empty() && !pending() && now >= d.command_due && (idle || now >= d.command_due + kScriptPatienceMs)) {
            const ScriptCommand command = d.script[d.next_command++];
            d.command_due = now;
            run_command(d, command);
            if (command.kind != ScriptCommand::kWait) d.command_due = std::max(d.command_due, now + 1);
            continue;
        }
        if (pending() || timeout == 0) return;
        int64_t wait = timeout < 0 ? -1 : start + timeout - now;
        if (timeout > 0 && wait <= 0) return;
        auto limit = [&](int64_t until) {
            const int64_t left = std::max<int64_t>(1, until - now);
            wait = wait < 0 ? left : std::min(wait, left);
        };
        if (!d.later.empty()) limit(d.later.front().time);
        else if (scripted) limit(idle ? d.command_due : d.command_due + kScriptPatienceMs);
        const os::Event events[] = {wake, d.input};
        if (os::wait_any(events, 2, wait < 0 ? os::kForever : wait * 1000000) == 0) return;
    }
}

bool display_show_keyboard(const TextEntry& entry) {
    Display& d = display();
    if (d.options.kind != DisplayKind::kNone) return false;
    const bool again = d.keyboard_shown.exchange(true);
    // A script types itself, and leaves the desktop alone.
    if (!d.script.empty()) return true;
    desktop_show_keyboard(entry, again);
    return true;
}
bool display_hide_keyboard() {
    Display& d = display();
    if (!d.keyboard_shown.exchange(false)) return false;
    if (d.script.empty()) desktop_hide_keyboard();
    return true;
}
void display_ask(int64_t id, const Question& question) {
    Display& d = display();
    std::string answers;
    for (const std::string& a : question.answers) answers += " [" + a + "]";
    LOGI("dialog", "%s: %s%s", question.title.c_str(), question.text.c_str(), answers.c_str());
    // A script answers itself, and leaves the desktop alone.
    if (!d.script.empty()) d.questions[id] = question;
    else question_ask(id, question, answer_question);
}
void display_ask_no_more(int64_t id) {
    display().questions.erase(id);
    question_close(id);
}
bool display_keyboard_shown() { return display().keyboard_shown; }

// --- surfaces -------------------------------------------------------------------------------

void surface_set_geometry(uint64_t surface, int x, int y, int width, int height, bool visible, bool on_top) {
    Display& d = display();
    if (!surface || d.options.kind == DisplayKind::kNone) return;
    const Rect rect{x, y, x + width, y + height};
    LayerPlace place;
    bool redraw, video;
    {
        std::lock_guard<std::mutex> held(d.lock);
        Layer& layer = d.layers[surface];
        if (layer.rect == rect && layer.visible == visible && layer.on_top == on_top) return;
        redraw = layer.picture && (layer.rect.width() != width || layer.rect.height() != height || !layer.visible);
        const bool same = layer.visible == visible && layer.on_top == on_top;
        layer.rect = rect;
        layer.visible = visible;
        layer.on_top = on_top;
        place = place_of(d, surface, layer);
        video = layer.video;
        if (video && visible && same) {
            // The views are drawn next. Now already, the video would be ahead of them (display_present).
            layer.place = std::max(layer.place, redraw ? Layer::kResized : Layer::kMoved);
            return;
        }
    }
    if (video && !visible) {  // its memory is not needed
        std::lock_guard<std::mutex> showing(d.showing);
        end_video(d, surface);
    } else if (video || place.beneath) {
        desktop_place_with_overlay({place});
    } else if (place.layer) {
        desktop_layer_place(place.layer, rect, visible, on_top);
    }
    if (redraw) show_on_gpu(d, surface);
    check_videos(d, surface);
    desktop_repaint();
}

void surface_release(uint64_t surface) {
    Display& d = display();
    std::lock_guard<std::mutex> showing(d.showing);
    void* window = nullptr;
    {
        std::lock_guard<std::mutex> held(d.lock);
        auto it = d.layers.find(surface);
        if (it == d.layers.end()) return;
        window = it->second.window;
        d.layers.erase(it);
        if (d.layers.empty()) d.composed = {};
    }
    if (window) desktop_layer_close(window);
    desktop_repaint();
}

void* surface_window(uint64_t surface, int width, int height) {
    Display& d = display();
    if (d.options.kind == DisplayKind::kNone) return host_window_for(surface, width, height);
    std::lock_guard<std::mutex> showing(d.showing);
    end_video(d, surface);
    Rect rect;
    bool visible, on_top;
    {
        std::lock_guard<std::mutex> held(d.lock);
        Layer& layer = d.layers[surface];
        if (layer.window) return layer.window;
        if (layer.rect.right <= layer.rect.left) layer.rect = {0, 0, std::max(1, width), std::max(1, height)};
        rect = layer.rect;
        visible = layer.visible;
        on_top = layer.on_top;
    }
    void* const window = desktop_layer_open(rect);
    if (window) {
        LayerPlace place;
        {
            std::lock_guard<std::mutex> held(d.lock);
            Layer& layer = d.layers[surface];
            layer.window = window;
            place = place_of(d, surface, layer);
        }
        if (place.beneath) desktop_place_with_overlay({place});
        else desktop_layer_place(window, rect, visible, on_top);
    }
    if (!window) LOGE("display", "no window for surface %llu", static_cast<unsigned long long>(surface));
    else LOGI("display", "surface %llu: a %dx%d window for its swapchain", static_cast<unsigned long long>(surface), rect.width(), rect.height());
    return window;
}

namespace {
constexpr int64_t kKeepPaceNs = 1000000000;
std::atomic<int64_t> g_keep_pace_until{0};
thread_local int64_t t_keep_pace_until = 0;
}  // namespace

void display_keep_pace() {
    if (display().options.slow_when_minimized) g_keep_pace_until = monotonic_ns() + kKeepPaceNs;
}
void display_keep_thread_pace() {
    if (display().options.slow_when_minimized) t_keep_pace_until = monotonic_ns() + kKeepPaceNs;
}

bool display_draws_slowly() {
    if (!display().options.slow_when_minimized || !desktop_is_minimized()) return false;
    const int64_t now = monotonic_ns();
    return now >= g_keep_pace_until && now >= t_keep_pace_until;
}

void display_minimized_turn(uint64_t producer) {
    using namespace std::chrono;
    if (!display_draws_slowly() || surface_queue(producer)) return;
    static std::mutex lock;
    static std::map<uint64_t, steady_clock::time_point> last;  // a producer's last frame
    steady_clock::time_point turn;
    {
        std::lock_guard<std::mutex> held(lock);
        const auto now = steady_clock::now();
        if (last.size() > 32) std::erase_if(last, [&](const auto& entry) { return entry.second < now; });
        turn = last[producer] + milliseconds(100);
        last[producer] = std::max(turn, now);
    }
    std::this_thread::sleep_until(turn);  // not longer than that, so whoever waits for this thread goes on as well
}

void display_frame_turn(uint64_t producer) {
    using namespace std::chrono;
    static std::mutex lock;
    static std::map<uint64_t, steady_clock::time_point> shown_until;  // when a producer's last frame has had its turn
    const auto period = duration_cast<steady_clock::duration>(duration<double>(1 / display().options.refresh_rate));
    steady_clock::time_point turn;
    {
        std::lock_guard<std::mutex> held(lock);
        const auto now = steady_clock::now();
        if (shown_until.size() > 32) std::erase_if(shown_until, [&](const auto& entry) { return entry.second < now; });
        auto& until = shown_until[producer];
        until = std::max(until, now) + period;
        turn = until - 3 * period;
    }
    std::this_thread::sleep_until(turn);
}

void surface_post(uint64_t surface, int width, int height, const std::function<void(std::vector<uint32_t>& pixels)>& draw) {
    Display& d = display();
    if (!surface || width <= 0 || height <= 0) return;
    const size_t count = static_cast<size_t>(width) * height;
    std::vector<uint32_t> pixels;
    if (const auto queue = surface_queue(surface)) {
        draw(pixels);
        if (pixels.size() < count) return;
        auto picture = std::make_shared<media::Picture>();
        picture->format = media::Picture::Format::kBgra;
        picture->width = picture->crop_width = static_cast<uint32_t>(width);
        picture->height = picture->crop_height = static_cast<uint32_t>(height);
        picture->bytes.resize(picture->stored_size());
        std::memcpy(picture->bytes.data(), pixels.data(), count * 4);
        return queue->push(std::move(picture));
    }
    if (d.options.kind == DisplayKind::kNone) return;
    {
        std::lock_guard<std::mutex> held(d.lock);
        pixels.swap(d.layers[surface].spare);
    }
    draw(pixels);
    if (pixels.size() < count) return;
    display_frame_turn(surface);
    Rect rect;
    bool visible, video;
    {
        std::lock_guard<std::mutex> held(d.lock);
        Layer& layer = d.layers[surface];
        layer.width = width;
        layer.height = height;
        layer.pixels.swap(pixels);
        layer.spare.swap(pixels);
        video = layer.video || layer.picture;  // whose window may be opening
        layer.picture = nullptr;
        visible = layer.visible;
        rect = layer.rect;
    }
    if (video) {
        std::lock_guard<std::mutex> showing(d.showing);
        end_video(d, surface);
    }
    if (!visible) return;
    check_videos(d, surface);
    desktop_repaint(&rect);
}

bool surfaces_keep_pictures() {
    static const bool keep = [] {
        const char* setting = std::getenv("AXRB_DIRECT_VIDEO_WINDOW");
        return !setting || std::strcmp(setting, "0") != 0;
    }();
    return keep;
}

bool surface_shows_gpu_pictures(uint64_t surface) {
    if (const auto queue = surface_queue(surface)) return queue->takes_gpu_pictures && video_textures_work();
    return surfaces_keep_pictures() && display().options.kind == DisplayKind::kWindow && desktop_shows_pictures();
}

void surface_show(uint64_t surface, media::PicturePtr picture) {
    Display& d = display();
    if (!surface || !picture || d.options.kind == DisplayKind::kNone) return;
    if (!surfaces_keep_pictures()) {
        if (!picture->valid()) return;
        return surface_post(surface, static_cast<int>(picture->crop_width), static_cast<int>(picture->crop_height), [&](std::vector<uint32_t>& pixels) {
            pixels.resize(size_t{picture->crop_width} * picture->crop_height);
            media::picture_to_rgba(*picture, reinterpret_cast<uint8_t*>(pixels.data()), size_t{picture->crop_width} * 4, true);
        });
    }
    if (!surface_shows_gpu_pictures(surface)) picture = media::picture_in_memory(std::move(picture));
    if (!picture || !(picture->gpu || picture->valid())) return;
    display_frame_turn(surface);
    const bool on_gpu = picture->gpu != nullptr;
    Rect rect;
    bool visible, video;
    {
        std::lock_guard<std::mutex> held(d.lock);
        Layer& layer = d.layers[surface];
        if (!on_gpu) set_picture(layer, picture);
        rect = layer.rect;
        visible = layer.visible;
        video = !on_gpu && (layer.video || (picture && picture->gpu));  // the last one's window may be opening
    }
    if (on_gpu && show_on_gpu(d, surface, std::move(picture))) return;
    if (video) {
        std::lock_guard<std::mutex> showing(d.showing);
        end_video(d, surface);
    }
    if (!visible) return;
    check_videos(d, surface);
    desktop_repaint(&rect);
}

std::string display_screenshot(const std::wstring& path) {
    Display& d = display();
    if (!d.open) return "no window is open";
    std::vector<uint32_t> pixels;
    int width, height;
    std::vector<std::pair<uint64_t, void*>> windows;
    std::lock_guard<std::mutex> showing(d.showing);
    {
        std::lock_guard<std::mutex> held(d.lock);
        width = d.shown_width;
        height = d.shown_height;
        for (auto& [id, layer] : d.layers) {
            if (!layer.visible) continue;
            if (layer.window && !layer.video) windows.emplace_back(id, layer.window);
            else if (auto whole = media::picture_in_memory(layer.picture)) layer.picture = std::move(whole);
            else if (layer.video) windows.emplace_back(id, layer.window);  // as its window shows it
        }
    }
    if (!windows.empty() && desktop_is_open()) {
        desktop_capture(nullptr, pixels, width, height);
    } else {
        for (const auto& [id, window] : windows) {
            std::vector<uint32_t> content;
            int w = 0, h = 0;
            desktop_capture(window, content, w, h);
            std::lock_guard<std::mutex> held(d.lock);
            auto it = d.layers.find(id);
            if (it == d.layers.end()) continue;
            it->second.pixels = std::move(content);
            it->second.picture = nullptr;
            it->second.width = w;
            it->second.height = h;
        }
        std::lock_guard<std::mutex> held(d.lock);
        compose(d, true, pixels, {0, 0, d.shown_width, d.shown_height});
    }
    std::string error;
    NativeBitmap* image = d.graphics->CreateBitmap(width, height, false, &error);
    if (!image) return error;
    d.graphics->StorePixels(image, pixels.data(), width);
    std::error_code ec;
    std::filesystem::create_directories(os::fs_path(path).parent_path(), ec);
    error = d.graphics->WritePng(image, os::fs_path(path));
    d.graphics->Free(image);
    return error;
}

}  // namespace axrb::hle
