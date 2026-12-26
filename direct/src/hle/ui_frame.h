#pragma once
// The picture of the app's views. Java draws all views again for every frame. Here
// the calls of a frame are kept until it is complete and compared with those of the
// frame before; where the same calls draw the same things nothing has to be drawn,
// copied or shown again.
//
// Every call has its whole state with it: matrix, alpha and a clip rectangle in
// pixels, outside of which it draws nothing. So the pixels that no differing call of
// either frame may touch are those of the frame before.
//
// AXRB_DIRECT_REDRAW=0 draws the calls at once, all of them; "check" also draws every
// frame a second time as a whole and logs pixels that differ.

#include "display_desktop.h"

#include "canvas_modes.h"  // after windows.h, which has a macro DrawState

#include "render.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace axrb::hle {

// A call of arun::fw::Graphics, with what it needs. Its numbers are in the order of the function.
struct DrawCall {
    enum Kind { kClear, kRect, kOval, kArc, kLine, kPath, kBitmap, kText } kind = kClear;
    bool flag = false;  // arc: to the centre, path: even-odd, bitmap: filtered
    State state;
    float numbers[8] = {};
    arun::fw::PaintSpec paint;  // its shader is `shader`, and its bitmap `source`
    arun::fw::FontSpec font;
    bool has_source = false;                   // a bitmap, or the shader is one
    arun::fw::NativeBitmap* source = nullptr;  // with what it had in it then:
    uint64_t generation = 0;
    bool source_alpha = false;
    int alpha = 255;
    std::vector<float> path, shader;
    std::u16string text;

    void draw(arun::fw::Graphics& g, arun::fw::NativeBitmap* target, const State& s) const;
    // Where it may draw.
    Rect bounds() const;
};
bool operator==(const DrawCall& a, const DrawCall& b);

class UiFrame {
public:
    enum class Mode { kOff, kOn, kCheck };
    static Mode mode_of_environment();
    explicit UiFrame(Mode mode) : mode_(mode) {}
    ~UiFrame() { close(); }

    void open(arun::fw::Graphics* graphics, arun::fw::NativeBitmap* target);
    void close();
    // The target was changed by others: the next frame is drawn as a whole.
    void restart();

    // Draws into `target`: later if it is this frame's, and at once otherwise.
    void draw(arun::fw::Graphics& g, arun::fw::NativeBitmap* target, DrawCall&& call);
    // Before the pixels of a bitmap change, or it is freed: calls that wait for it are drawn.
    void before_change(arun::fw::NativeBitmap* bitmap, bool freed = false);
    // Ends the frame. The part of the target that changed, which may be empty.
    Rect finish();

    int wrong_frames() const { return wrong_; }  // that a check found
    bool checks() const { return mode_ == Mode::kCheck; }

private:
    void draw_calls(arun::fw::NativeBitmap* target, const Rect& part);
    Rect difference() const;
    void check(const Rect& all, const Rect& part);

    const Mode mode_;
    std::atomic<arun::fw::NativeBitmap*> target_{nullptr};
    std::mutex lock_;  // everything below; taken before the canvas's own
    arun::fw::Graphics* graphics_ = nullptr;
    std::vector<DrawCall> calls_, before_;  // of this frame and of the one before
    bool whole_ = true;       // the one before is not in the target
    bool immediate_ = false;  // this frame's calls are drawn as they come
    bool off_ = false;        // and those of all frames: a bitmap changed without before_change
    std::atomic<bool> has_sources_{false};  // some of `calls_` draw bitmaps, and wait
    // Checks:
    arun::fw::NativeBitmap* second_ = nullptr;
    int frames_ = 0, parts_ = 0;
    std::atomic<int> wrong_{0};
};

UiFrame& ui_frame();  // the display's

}  // namespace axrb::hle
