#include "ui_frame.h"

#include "../log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace axrb::hle {

using arun::fw::DrawState;
using arun::fw::Graphics;
using arun::fw::NativeBitmap;
using arun::fw::PaintSpec;

namespace {

Rect both(const Rect& a, const Rect& b) {
    const Rect r{std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
    return r.left < r.right && r.top < r.bottom ? r : Rect{};
}

Rect around(const Rect& a, const Rect& b) {
    if (a.width() <= 0) return b;
    if (b.width() <= 0) return a;
    return {std::min(a.left, b.left), std::min(a.top, b.top), std::max(a.right, b.right), std::max(a.bottom, b.bottom)};
}

// A new member has to be compared too. If it is a bitmap, its generation as well, and
// before_change has to look for it.
static_assert(sizeof(PaintSpec) == 32 && sizeof(DrawState) == 44 && sizeof(arun::fw::FontSpec) == 16);
bool same(const PaintSpec& a, const PaintSpec& b) {
    return a.color == b.color && a.flags == b.flags && a.stroke_width == b.stroke_width && a.miter == b.miter;
}

// Whether nothing of what was there before is left after it.
bool covers_all(const DrawCall& c, int width, int height) {
    const int* clip = c.state.clip;
    return c.kind == DrawCall::kClear && (c.flag || (c.paint.color >> 24 == 0xff && c.state.alpha == 1)) && clip[0] <= 0 && clip[1] <= 0 &&
           clip[2] >= width && clip[3] >= height;
}

}  // namespace

bool operator==(const DrawCall& a, const DrawCall& b) {
    if (a.kind == DrawCall::kBitmap && !a.source) return false;  // which is gone
    return a.kind == b.kind && a.flag == b.flag && std::equal(a.state.m, a.state.m + 6, b.state.m) &&
           std::equal(a.state.clip, a.state.clip + 4, b.state.clip) && a.state.alpha == b.state.alpha &&
           std::equal(a.numbers, a.numbers + 8, b.numbers) && same(a.paint, b.paint) && a.font.size == b.font.size &&
           a.font.weight == b.font.weight && a.font.family == b.font.family && a.font.italic == b.font.italic && a.source == b.source &&
           a.generation == b.generation && a.source_alpha == b.source_alpha && a.alpha == b.alpha && a.path == b.path &&
           a.shader == b.shader && a.text == b.text;
}

void DrawCall::draw(Graphics& g, NativeBitmap* target, const DrawState& s) const {
    const float* const n = numbers;
    PaintSpec p = paint;
    p.shader = shader;
    switch (kind) {
        case kClear: return g.Clear(target, s, paint.color, flag);
        case kRect: return g.DrawRect(target, s, n[0], n[1], n[2], n[3], n[4], n[5], p);
        case kOval: return g.DrawOval(target, s, n[0], n[1], n[2], n[3], p);
        case kArc: return g.DrawArc(target, s, n[0], n[1], n[2], n[3], n[4], n[5], flag, p);
        case kLine: return g.DrawLine(target, s, n[0], n[1], n[2], n[3], p);
        case kPath: return g.DrawPath(target, s, path, flag, p);
        case kBitmap: return g.DrawBitmap(target, s, source, n, n + 4, alpha, flag);
        case kText: return g.DrawText(target, s, text, n[0], n[1], font, p);
    }
}

Rect DrawCall::bounds() const {
    const Rect clip = both({state.clip[0], state.clip[1], state.clip[2], state.clip[3]}, {-1000000, -1000000, 1000000, 1000000});
    // Of paths, arcs and text it is not known where exactly they draw.
    if (kind != kRect && kind != kOval && kind != kLine && kind != kBitmap) return clip;
    const float* const box = kind == kBitmap ? numbers + 4 : numbers;
    const bool stroked = kind == kLine || (kind != kBitmap && (paint.flags >> arun::fw::kPaintStyleShift & 3));
    const float more = stroked ? std::max(paint.stroke_width, 1.0f) : 0;  // half of it, and the corners
    const float x[2] = {std::min(box[0], box[2]) - more, std::max(box[0], box[2]) + more};
    const float y[2] = {std::min(box[1], box[3]) - more, std::max(box[1], box[3]) + more};
    float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
    for (int i = 0; i < 4; ++i) {
        const float px = x[i & 1] * state.m[0] + y[i >> 1] * state.m[2] + state.m[4], py = x[i & 1] * state.m[1] + y[i >> 1] * state.m[3] + state.m[5];
        if (!(std::abs(px) < 1e6f && std::abs(py) < 1e6f)) return clip;
        left = std::min(left, px), right = std::max(right, px), top = std::min(top, py), bottom = std::max(bottom, py);
    }
    // Smooth edges reach into the pixel beside them.
    return both(clip, {static_cast<int>(std::floor(left)) - 1, static_cast<int>(std::floor(top)) - 1, static_cast<int>(std::ceil(right)) + 1,
                       static_cast<int>(std::ceil(bottom)) + 1});
}

UiFrame::Mode UiFrame::mode_of_environment() {
#ifdef _WIN32
    const char* const setting = std::getenv("AXRB_DIRECT_REDRAW");
    return !setting ? Mode::kOn : !std::strcmp(setting, "0") ? Mode::kOff : !std::strcmp(setting, "check") ? Mode::kCheck : Mode::kOn;
#else
    return Mode::kOff;  // not tried with the other systems' canvases
#endif
}

void UiFrame::open(Graphics* graphics, NativeBitmap* target) {
    close();
    if (mode_ == Mode::kOff) return;
    std::lock_guard<std::mutex> held(lock_);
    graphics_ = graphics;
    whole_ = true;
    immediate_ = off_;
    target_ = target;
}

void UiFrame::close() {
    std::lock_guard<std::mutex> held(lock_);
    if (!target_) return;
    target_ = nullptr;
    calls_ = {};
    before_ = {};
    has_sources_ = false;
    if (second_) graphics_->Free(second_);
    second_ = nullptr;
}

void UiFrame::restart() {
    std::lock_guard<std::mutex> held(lock_);
    whole_ = true;
}

void UiFrame::draw(Graphics& g, NativeBitmap* target, DrawCall&& call) {
    if (target != target_) {
        before_change(target);
        return call.draw(g, target, call.state);
    }
    std::lock_guard<std::mutex> held(lock_);
    if (immediate_) call.draw(g, target, call.state);
    else if (call.kind == DrawCall::kBitmap) has_sources_ = true;
    calls_.push_back(std::move(call));
}

void UiFrame::before_change(NativeBitmap* bitmap, bool freed) {
    if (!target_ || (!freed && !has_sources_)) return;
    std::lock_guard<std::mutex> held(lock_);
    const auto draws = [&](const DrawCall& c) { return c.kind == DrawCall::kBitmap && c.source == bitmap; };
    if (!immediate_ && std::any_of(calls_.begin(), calls_.end(), draws)) {
        draw_calls(target_, {0, 0, graphics_->Width(target_), graphics_->Height(target_)});
        immediate_ = true;
        has_sources_ = false;
    }
    if (!freed) return;
    // Another bitmap may get its address.
    for (std::vector<DrawCall>* list : {&calls_, &before_})
        for (DrawCall& c : *list)
            if (draws(c)) c.source = nullptr;
}

void UiFrame::draw_calls(NativeBitmap* target, const Rect& part) {
    for (const DrawCall& c : calls_) {
        if (both(c.bounds(), part).width() <= 0) continue;
        if (c.kind == DrawCall::kBitmap) {
            if (!graphics_->Validate(Graphics::Handle(c.source))) continue;
            if (graphics_->Generation(c.source) != c.generation && !std::exchange(off_, true))
                LOGW("display", "views are drawn as a whole from now on: a bitmap changed while it waited to be drawn");
        }
        DrawState s = c.state;
        const Rect clip = both({s.clip[0], s.clip[1], s.clip[2], s.clip[3]}, part);
        s.clip[0] = clip.left, s.clip[1] = clip.top, s.clip[2] = clip.right, s.clip[3] = clip.bottom;
        c.draw(*graphics_, target, s);
    }
}

// A pixel is what the calls make of it that touch it. Outside of this rectangle
// those are equal calls in the same order.
Rect UiFrame::difference() const {
    const size_t least = std::min(calls_.size(), before_.size());
    size_t first = 0, last = 0;
    while (first < least && calls_[first] == before_[first]) ++first;
    while (last < least - first && calls_[calls_.size() - 1 - last] == before_[before_.size() - 1 - last]) ++last;
    Rect part;
    const bool pairs = calls_.size() == before_.size();
    for (size_t i = first; i < calls_.size() - last; ++i)
        if (!pairs || !(calls_[i] == before_[i])) part = around(part, calls_[i].bounds());
    for (size_t i = first; i < before_.size() - last; ++i)
        if (!pairs || !(calls_[i] == before_[i])) part = around(part, before_[i].bounds());
    return part;
}

Rect UiFrame::finish() {
    std::lock_guard<std::mutex> held(lock_);
    if (!target_) return {0, 0, 1 << 20, 1 << 20};
    const Rect all{0, 0, graphics_->Width(target_), graphics_->Height(target_)};
    // What a frame leaves out would stay as it was before.
    const bool clears = !calls_.empty() && covers_all(calls_.front(), all.right, all.bottom);
    Rect part = whole_ || immediate_ || !clears ? all : both(difference(), all);
    // The canvas and the copies are quicker without a clip.
    if (static_cast<int64_t>(part.width()) * part.height() * 4 > static_cast<int64_t>(all.right) * all.bottom * 3) part = all;
    if (!immediate_) draw_calls(target_, part);
    if (mode_ == Mode::kCheck && clears && !immediate_) check(all, part);
    calls_.swap(before_);
    calls_.clear();
    has_sources_ = false;
    immediate_ = off_;
    whole_ = !clears;
    return part;
}

void UiFrame::check(const Rect& all, const Rect& part) {
    ++frames_;
    parts_ += part.width() != all.width() || part.height() != all.height();
    if (second_ && (graphics_->Width(second_) != all.right || graphics_->Height(second_) != all.bottom)) {
        graphics_->Free(second_);
        second_ = nullptr;
    }
    std::string error;
    if (!second_ && !(second_ = graphics_->CreateBitmap(all.right, all.bottom, true, &error))) return LOGE("display", "nothing to check with: %s", error.c_str());
    draw_calls(second_, all);
    std::vector<uint32_t> got, wanted;
    graphics_->CopyPixels(target_, &got);
    graphics_->CopyPixels(second_, &wanted);
    // Of a scaled bitmap or a smooth edge the canvas may round the last bit otherwise.
    const auto alike = [](uint32_t a, uint32_t b) {
        for (int shift = 0; shift < 32; shift += 8)
            if (std::abs(static_cast<int>(a >> shift & 0xff) - static_cast<int>(b >> shift & 0xff)) > 1) return false;
        return true;
    };
    const uint32_t opaque = graphics_->HasAlpha(target_) ? 0 : 0xff000000u;
    size_t differ = 0, first = 0;
    for (size_t i = got.size(); i-- > 0;)
        if (got[i] != wanted[i] && !alike(got[i], wanted[i] | opaque)) ++differ, first = i;
    if (differ) ++wrong_;
    if (!(frames_ & (frames_ - 1))) LOGI("display", "%d frames checked, %d drawn in part, %d wrong", frames_, parts_, wrong_.load());
    if (differ) LOGE("display", "%zu wrong pixels in a frame drawn in part (%d,%d to %d,%d): %08x instead of %08x at %d,%d", differ, part.left, part.top, part.right,
         part.bottom, got[first], wanted[first], static_cast<int>(first) % all.right, static_cast<int>(first) / all.right);
}

UiFrame& ui_frame() {
    static UiFrame& frame = *new UiFrame(UiFrame::mode_of_environment());
    return frame;
}

}  // namespace axrb::hle
