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
static_assert(sizeof(PaintSpec) == 40 && sizeof(DrawState) == 72 && sizeof(arun::fw::FontSpec) == 16);
bool same(const PaintSpec& a, const PaintSpec& b) {
    return a.color == b.color && a.flags == b.flags && a.stroke_width == b.stroke_width && a.miter == b.miter;
}

// Whether nothing of what was there before is left after it.
bool covers_all(const DrawCall& c, int width, int height) {
    const int* clip = c.state.clip;
    const int mode = c.state.mode;
    return c.kind == DrawCall::kClear && (mode == kClear || mode == kSrc || (mode == kSrcOver && c.paint.color >> 24 == 0xff && c.state.alpha == 1)) && clip[0] <= 0 && clip[1] <= 0 &&
           clip[2] >= width && clip[3] >= height && c.state.clip_paths.empty();
}

// How many numbers of the clip paths of `a` are also the first ones of `b`, in whole paths.
size_t common_paths(const State& a, const State& b) {
    const std::vector<float>&x = a.clip_paths, &y = b.clip_paths;
    size_t same = 0;
    if (!std::equal(a.paths_at, a.paths_at + 2, b.paths_at)) return 0;
    while (same + 6 <= x.size()) {
        const size_t end = same + 6 + static_cast<size_t>(x[same + 5]);
        if (end > x.size() || end > y.size() || !std::equal(x.begin() + same, x.begin() + end, y.begin() + same)) break;
        same = end;
    }
    return same;
}

// Whether two calls are at the same place among those that are mixed as one.
bool same_place(const DrawCall& a, const DrawCall& b) {
    return a.continued == b.continued && (a.state.mode == kSrcOver) == (b.state.mode == kSrcOver) && a.state.clip_paths == b.state.clip_paths &&
           std::equal(a.state.paths_at, a.state.paths_at + 2, b.state.paths_at);
}

}  // namespace

bool operator==(const DrawCall& a, const DrawCall& b) {
    if (a.has_source && !a.source) return false;  // which is gone
    return a.kind == b.kind && a.flag == b.flag && a.state.mode == b.state.mode && std::equal(a.state.m, a.state.m + 6, b.state.m) &&
           std::equal(a.state.clip, a.state.clip + 4, b.state.clip) && a.state.alpha == b.state.alpha &&
           std::equal(a.numbers, a.numbers + 8, b.numbers) && same(a.paint, b.paint) && a.font.size == b.font.size &&
           a.font.weight == b.font.weight && a.font.family == b.font.family && a.font.italic == b.font.italic && a.has_source == b.has_source && a.source == b.source &&
           a.generation == b.generation && a.source_alpha == b.source_alpha && a.alpha == b.alpha && a.path == b.path &&
           a.shader == b.shader && a.text == b.text && a.continued == b.continued && a.state.clip_paths == b.state.clip_paths &&
           std::equal(a.state.paths_at, a.state.paths_at + 2, b.state.paths_at);
}

void DrawCall::draw(Graphics& g, NativeBitmap* target, State s) const {
    using namespace modes;
    if (clip_paths() == ClipPaths::kCanvas) s.paths = s.clip_paths;
    const float* const n = numbers;
    PaintSpec p = paint;
    p.shader = shader;
    if (kind != kBitmap) p.bitmap = source;
    // Within the rectangle, and `more` on each side.
    const auto within = [&](double l, double top, double r, double b, double more) { return [=, &g, &s] { return area(g, target, s, l, top, r, b, more); }; };
    switch (kind) {
        case kClear:
            return clear(g, target, s, paint.color);
        case kRect:
            return drawn(g, target, s, p, within(n[0], n[1], n[2], n[3], around(p)),
                         [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) { g.DrawRect(on, s, n[0], n[1], n[2], n[3], n[4], n[5], p); });
        case kOval:
            return drawn(g, target, s, p, within(n[0], n[1], n[2], n[3], around(p)),
                         [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) { g.DrawOval(on, s, n[0], n[1], n[2], n[3], p); });
        case kArc:
            return drawn(g, target, s, p, within(n[0], n[1], n[2], n[3], around(p, p.miter)),
                         [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) { g.DrawArc(on, s, n[0], n[1], n[2], n[3], n[4], n[5], flag, p); });
        case kLine:
            return drawn(g, target, s, p, within(std::min(n[0], n[2]), std::min(n[1], n[3]), std::max(n[0], n[2]), std::max(n[1], n[3]), around(p)),
                         [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) { g.DrawLine(on, s, n[0], n[1], n[2], n[3], p); });
        case kPath: {
            const auto bounds = [&] {
                constexpr int kNumbers[] = {2, 2, 4, 6, 0};  // after each verb: Graphics::DrawPath
                double l = INFINITY, top = INFINITY, r = -INFINITY, b = -INFINITY;
                for (size_t i = 0; i < path.size();) {
                    const int verb = static_cast<int>(path[i++]);
                    if (verb < 0 || verb > 4 || i + kNumbers[verb] > path.size()) break;
                    for (const size_t end = i + kNumbers[verb]; i < end; i += 2) {
                        l = std::min<double>(l, path[i]);
                        r = std::max<double>(r, path[i]);
                        top = std::min<double>(top, path[i + 1]);
                        b = std::max<double>(b, path[i + 1]);
                    }
                }
                return area(g, target, s, l, top, r, b, around(p, p.miter));
            };
            return drawn(g, target, s, p, bounds, [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) { g.DrawPath(on, s, path, flag, p); });
        }
        case kBitmap: {
            const float sl = n[0], st = n[1], sr = n[2], sb = n[3], dl = n[4], dt = n[5], dr = n[6], db = n[7];
            const float x = s.m[4] + dl, y = s.m[5] + dt;
            const auto whole = [](float v) { return v == std::floor(v) && std::abs(v) < 1e6f; };
            if (s.mode != kSrcOver && s.clip_paths.empty() && s.m[0] == 1 && s.m[1] == 0 && s.m[2] == 0 && s.m[3] == 1 && dr - dl == sr - sl && db - dt == sb - st && whole(x) &&
                whole(y) && whole(sl) && whole(st) && sl >= 0 && st >= 0 && sr <= g.Width(source) && sb <= g.Height(source)) {
                // Pixel for pixel, as layers are.
                const Area c = clip(g, target, s);
                const int left = static_cast<int>(x), top = static_cast<int>(y);
                const Area a{std::max(c.l, left), std::max(c.t, top), std::min(c.r, left + static_cast<int>(sr - sl)), std::min(c.b, top + static_cast<int>(sb - st))};
                const int w = a.r - a.l, h = a.b - a.t;
                if (w <= 0 || h <= 0 || s.mode == kDst) return;
                const Words pixels = words(w, h);
                if (!pixels) return;
                read(g, source, static_cast<int>(sl) + a.l - left, static_cast<int>(st) + a.t - top, w, h, static_cast<uint32_t>(std::lround(alpha * s.alpha)), pixels.get());
                return blend(g, target, s.mode, a, pixels.get(), nullptr, w);
            }
            PaintSpec whole_of_it;
            whole_of_it.color = static_cast<uint32_t>(alpha) << 24;
            whole_of_it.flags = kPaintAntiAlias;
            whole_of_it.bitmap = source;
            return drawn(g, target, s, whole_of_it, [&] { return area(g, target, s, dl, dt, dr, db, 0); },
                  [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) {
                      if (p.bitmap) g.DrawBitmap(on, s, source, n, n + 4, alpha, flag);
                      else g.DrawRect(on, s, dl, dt, dr, db, 0, 0, p);
                  });
        }
        case kText:
            return drawn(g, target, s, p, within(-1e6, n[1] - 2.0 * font.size, 1e6, n[1] + 2.0 * font.size, 0),  // no letter is that high
                         [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) { g.DrawText(on, s, text, n[0], n[1], font, p); });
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

Rect DrawCall::clip_path_bounds() const {
    const std::vector<float>& p = state.clip_paths;
    if (p.size() < 6) return {};
    const auto at = [&](int i) { return static_cast<int>(std::lround(std::clamp(p[i] + state.paths_at[i & 1 ? 0 : 1], -1e6f, 1e6f))); };
    return {at(1), at(2), at(3), at(4)};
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
    // A mode ends the batch of the canvas, and with it what is mixed as one.
    call.continued = calls_.empty() || calls_.back().state.mode != kSrcOver ? 0 : common_paths(call.state, calls_.back().state);
    if (calls_.empty()) open_ = 0;
    calls_.push_back(std::move(call));
    if (immediate_) draw_next(target, calls_.back(), nullptr);
    else if (calls_.back().has_source) has_sources_ = true;
}

// The next one of the calls: draws it, or only the part of it, or nothing.
void UiFrame::draw_next(NativeBitmap* target, const DrawCall& c, const Rect* part) {
    open_ = std::min(open_, c.continued);
    if (part && both(c.bounds(), *part).width() <= 0) return;
    if (c.has_source) {
        if (!graphics_->Validate(Graphics::Handle(c.source))) return;
        if (graphics_->Generation(c.source) != c.generation && !std::exchange(off_, true))
            LOGW("display", "views are drawn as a whole from now on: a bitmap changed while it waited to be drawn");
    }
    State s = c.state;
    if (part) {
        const Rect clip = both({s.clip[0], s.clip[1], s.clip[2], s.clip[3]}, *part);
        s.clip[0] = clip.left, s.clip[1] = clip.top, s.clip[2] = clip.right, s.clip[3] = clip.bottom;
    }
    if (open_ < drawn_paths_.size() && clip_paths() == ClipPaths::kCanvas) {
        // The canvas may still have more of them open: something without pixels closes these.
        DrawState nothing;
        nothing.paths = {drawn_paths_.data(), open_};
        std::copy(s.paths_at, s.paths_at + 2, nothing.paths_at);
        graphics_->Clear(target, nothing, 0, false);
    }
    c.draw(*graphics_, target, s);
    drawn_paths_ = c.state.clip_paths;
    open_ = drawn_paths_.size();
}

void UiFrame::before_change(NativeBitmap* bitmap, bool freed) {
    if (!target_ || (!freed && !has_sources_)) return;
    std::lock_guard<std::mutex> held(lock_);
    const auto draws = [&](const DrawCall& c) { return c.source == bitmap; };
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
    open_ = 0;
    drawn_paths_.clear();
    for (const DrawCall& c : calls_) draw_next(target, c, &part);
}

// A pixel is what the calls make of it that touch it. Outside of this rectangle
// those are equal calls in the same order, and those within the same clip paths are
// mixed as one there in both frames.
Rect UiFrame::difference() const {
    const size_t least = std::min(calls_.size(), before_.size());
    size_t first = 0, last = 0;
    while (first < least && calls_[first] == before_[first]) ++first;
    while (last < least - first && calls_[calls_.size() - 1 - last] == before_[before_.size() - 1 - last]) ++last;
    Rect part;
    const bool pairs = calls_.size() == before_.size();
    for (const std::vector<DrawCall>* list : {&calls_, &before_}) {
        for (size_t i = first; i < list->size() - last; ++i) {
            if (pairs && calls_[i] == before_[i]) continue;
            const DrawCall& c = (*list)[i];
            part = around(part, c.bounds());
            if (!pairs || !same_place(calls_[i], before_[i])) part = around(part, c.clip_path_bounds());
        }
    }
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
    // Of a scaled bitmap or a smooth edge the canvas may round the last bit otherwise, which an overlay doubles.
    int rounding = 1;
    for (const DrawCall& c : calls_)
        if (c.state.mode == kOverlay) rounding = std::min(rounding * 2, 8);
    const auto alike = [rounding](uint32_t a, uint32_t b) {
        for (int shift = 0; shift < 32; shift += 8)
            if (std::abs(static_cast<int>(a >> shift & 0xff) - static_cast<int>(b >> shift & 0xff)) > rounding) return false;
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
