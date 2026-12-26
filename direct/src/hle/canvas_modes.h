// How the calls of the app's canvas are drawn with a transfer mode: graphics_natives.cpp and ui_frame.cpp.
#pragma once

#include "color_filter.h"

#include "render.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace axrb::hle {

constexpr int kClear = 0, kSrc = 1, kDst = 2, kSrcOver = 3, kOverlay = 17;  // ordinals of PorterDuff.Mode
struct State : arun::fw::DrawState {
    int mode = kSrcOver;
};

namespace modes {

using namespace arun::fw;

// The canvas of the system only knows SRC_OVER. With another mode a call draws into a bitmap of its own, which is then
// blended with what is there (color_filter.h). As in Skia, nothing changes outside of what the call covers.

struct Area {
    int l, t, r, b;
};
inline Area clip(Graphics& g, NativeBitmap* t, const State& s) {
    const int l = std::max(s.clip[0], 0), top = std::max(s.clip[1], 0);
    return {l, top, std::max(std::min(s.clip[2], g.Width(t)), l), std::max(std::min(s.clip[3], g.Height(t)), top)};
}
// The pixels that a rectangle with `around` more on each side can touch.
inline Area area(Graphics& g, NativeBitmap* t, const State& s, double l, double top, double r, double b, double around) {
    double from[2] = {INFINITY, INFINITY}, to[2] = {-INFINITY, -INFINITY};
    for (const double x : {l - around, r + around}) {
        for (const double y : {top - around, b + around}) {
            for (int k = 0; k < 2; ++k) {
                const double at = s.m[k] * x + s.m[2 + k] * y + s.m[4 + k];
                from[k] = std::min(from[k], at);
                to[k] = std::max(to[k], at);
            }
        }
    }
    const Area c = clip(g, t, s);
    const auto within = [](double v, int least, int most) { return static_cast<int>(std::clamp<double>(v, least, most)); };
    return {within(std::floor(from[0]) - 1, c.l, c.r), within(std::floor(from[1]) - 1, c.t, c.b),
            within(std::ceil(to[0]) + 1, c.l, c.r), within(std::ceil(to[1]) + 1, c.t, c.b)};
}
// How far a stroke reaches: `corner` times half of its width.
inline float around(const PaintSpec& p, float corner = 1.5f) {
    return p.flags >> kPaintStyleShift & 3 ? std::max(p.stroke_width, 1.0f) / 2 * std::max(corner, 1.5f) : 0;
}

using Words = std::unique_ptr<uint32_t[]>;
inline Words words(int w, int h) { return Words(new (std::nothrow) uint32_t[static_cast<size_t>(w) * h]); }

inline uint32_t scaled(uint32_t p, uint32_t by) {
    uint32_t out = 0;
    for (const int shift : {0, 8, 16, 24}) out |= ((p >> shift & 255) * by + 127) / 255 << shift;
    return out;
}
// Pixels of a bitmap with the alpha `by`.
inline void copy_words(const uint32_t* from, int count, bool has_alpha, uint32_t by, uint32_t* to) {
    const uint32_t opaque = has_alpha ? 0 : 0xff000000u;
    for (int i = 0; i < count; ++i) to[i] = from[i] | opaque;
    if (by != 255)
        for (int i = 0; i < count; ++i) to[i] = scaled(to[i], by);
}
inline void read(Graphics& g, NativeBitmap* b, int x, int y, int w, int h, uint32_t by, uint32_t* to) {
    g.ForEachRow(b, g.Width(b), g.Height(b), false, [&](int row, const uint32_t* p, bool has_alpha) {
        if (row >= y && row < y + h) copy_words(p + x, w, has_alpha, by, to + static_cast<size_t>(row - y) * w);
    });
}

// `source` and `covered` have `stride` words for a row of the area; with 0 all rows are the same.
inline void blend(Graphics& g, NativeBitmap* t, int mode, const Area& a, const uint32_t* source, const uint32_t* covered, int stride) {
    g.ForEachRow(t, g.Width(t), g.Height(t), true, [&](int y, uint32_t* row, bool has_alpha) {
        if (y < a.t || y >= a.b) return;
        const size_t at = static_cast<size_t>(y - a.t) * stride;
        blend_words(mode, source + at, covered ? covered + at : nullptr, row + a.l, a.r - a.l, has_alpha);
    });
}

// Every call that draws a shape: draw(target, state, paint) within area().
template <typename Within, typename Draw>
void drawn(Graphics& g, NativeBitmap* t, const State& s, const PaintSpec& p, Within area, Draw draw) {
    if (s.mode == kSrcOver) return draw(t, s, p);
    if (s.mode == kDst) return;
    const Area a = area();
    const int w = a.r - a.l, h = a.b - a.t;
    if (w <= 0 || h <= 0) return;
    const auto alone = [&](const PaintSpec& paint, float alpha) {
        Words pixels;
        std::string error;
        if (NativeBitmap* b = g.CreateBitmap(w, h, true, &error)) {
            DrawState moved = s;
            moved.m[4] -= static_cast<float>(a.l);
            moved.m[5] -= static_cast<float>(a.t);
            for (int k = 0; k < 4; ++k) moved.clip[k] = k < 2 ? 0 : k == 2 ? w : h;
            moved.alpha = alpha;
            draw(b, moved, paint);
            if ((pixels = words(w, h))) read(g, b, 0, 0, w, h, 255, pixels.get());
            g.Free(b);
        }
        return pixels;
    };
    // The alpha of the same shape in a full colour is how much of a pixel is covered.
    PaintSpec full = p;
    full.color |= 0xff000000u;
    full.shader = {};
    full.bitmap = nullptr;
    const bool is_full = s.mode == kClear || (p.color >> 24 == 255 && p.shader.empty() && s.alpha == 1 && (!p.bitmap || !g.HasAlpha(p.bitmap)));
    const Words source = s.mode == kClear ? alone(full, 1) : alone(p, s.alpha), covered = blends_empty(s.mode) && !is_full ? alone(full, 1) : nullptr;
    if (!source || (blends_empty(s.mode) && !is_full && !covered)) return;  // no memory
    blend(g, t, s.mode, a, source.get(), !blends_empty(s.mode) ? nullptr : is_full ? source.get() : covered.get(), w);
}

}  // namespace modes
}  // namespace axrb::hle
