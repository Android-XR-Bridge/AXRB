// How the calls of the app's canvas are drawn with a transfer mode and within clip paths: graphics_natives.cpp and ui_frame.cpp.
#pragma once

#include "color_filter.h"

#include "render.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace axrb::hle {

// AXRB_DIRECT_CLIP_PATHS=0 clips to the bounds of a path, as before: Canvas.java then asks for no more. With "pixels"
// Windows does as macOS, whose Graphics leaves DrawState::paths out. The one for Linux draws no paths.
enum class ClipPaths { kOff, kPixels, kCanvas };
inline ClipPaths clip_paths() {
    static const ClipPaths way = [] {
        const char* setting = std::getenv("AXRB_DIRECT_CLIP_PATHS");
        const std::string_view value = setting ? setting : "";
#if defined(_WIN32)
        return value == "0" ? ClipPaths::kOff : value == "pixels" ? ClipPaths::kPixels : ClipPaths::kCanvas;
#elif defined(__APPLE__)
        return value == "0" ? ClipPaths::kOff : ClipPaths::kPixels;
#else
        return ClipPaths::kOff;
#endif
    }();
    return way;
}

constexpr int kClear = 0, kSrc = 1, kDst = 2, kSrcOver = 3, kOverlay = 17;  // ordinals of PorterDuff.Mode
struct State : arun::fw::DrawState {
    int mode = kSrcOver;
    std::vector<float> clip_paths;  // as DrawState::paths, which has them while a call is drawn if the canvas clips to them itself
    bool left_out() const { return !clip_paths.empty() && paths.empty(); }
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

// How much of 255 the clip paths leave of the pixels in `area`.
struct Shares {
    std::vector<float> paths;
    float at[2];
    Area target, area;
    std::vector<uint8_t> of;
    std::vector<std::pair<int, int>> whole;  // for each row: from the first to the second it is all
};
// The last ones are kept: a view with round corners draws many calls with the same.
inline const Shares& shares(Graphics& g, NativeBitmap* t, const State& s) {
    thread_local Shares last;
    const Area target{0, 0, g.Width(t), g.Height(t)};
    if (last.target.r == target.r && last.target.b == target.b && std::equal(last.at, last.at + 2, s.paths_at) && last.paths == s.clip_paths) return last;
    last.paths = s.clip_paths;
    std::copy(s.paths_at, s.paths_at + 2, last.at);
    last.target = target;
    Area& a = last.area = {0, 0, 0, 0};
    last.of.clear();
    std::vector<uint8_t> next;
    for (size_t at = 0; at + 6 <= s.clip_paths.size();) {
        const float* path = s.clip_paths.data() + at;
        const size_t numbers = static_cast<size_t>(path[5]);
        at += 6 + numbers;
        if (at > s.clip_paths.size()) break;
        // Each rectangle lies in the one before.
        const Area before = a;
        const auto edge = [&](int i, int most) { return std::clamp(static_cast<int>(path[i] + s.paths_at[i & 1 ? 0 : 1]), 0, most); };
        a = {edge(1, target.r), edge(2, target.b), edge(3, target.r), edge(4, target.b)};
        const int w = a.r - a.l, h = a.b - a.t, flags = static_cast<int>(path[0]);
        next.assign(static_cast<size_t>(std::max(w, 0)) * std::max(h, 0), 255);
        std::string error;
        NativeBitmap* shape = w > 0 && h > 0 ? g.CreateBitmap(w, h, true, &error) : nullptr;
        if (shape) {
            DrawState on;
            on.m[4] = s.paths_at[0] - static_cast<float>(a.l), on.m[5] = s.paths_at[1] - static_cast<float>(a.t);
            on.clip[2] = w, on.clip[3] = h;
            PaintSpec p;
            p.flags = flags & kClipHard ? 0 : kPaintAntiAlias;
            g.DrawPath(shape, on, {path + 6, numbers}, (flags & kClipEvenOdd) != 0, p);
            g.ForEachRow(shape, w, h, false, [&](int y, const uint32_t* row, bool) {
                for (int x = 0; x < w; ++x) {
                    uint32_t share = flags & kClipOut ? 255 - (row[x] >> 24) : row[x] >> 24;
                    if (!last.of.empty()) {
                        const size_t row_before = static_cast<size_t>(y + a.t - before.t) * (before.r - before.l);
                        share = (share * last.of[row_before + x + a.l - before.l] + 127) / 255;
                    }
                    next[static_cast<size_t>(y) * w + x] = static_cast<uint8_t>(share);
                }
            });
            g.Free(shape);
        }
        last.of.swap(next);
    }
    const int w = a.r - a.l;
    last.whole.assign(static_cast<size_t>(std::max(a.b - a.t, 0)), {a.r, a.r});
    for (int y = a.t; y < a.b; ++y) {
        const uint8_t* row = last.of.data() + static_cast<size_t>(y - a.t) * w;
        const auto first = std::find(row, row + w, 255), end = std::find_if(first, row + w, [](uint8_t share) { return share != 255; });
        if (first != row + w) last.whole[static_cast<size_t>(y - a.t)] = {a.l + static_cast<int>(first - row), a.l + static_cast<int>(end - row)};
    }
    return last;
}

// Runs `call`, which draws into the area a, and lets it change each pixel as far as the clip paths leave it, as Skia does. Only
// the pixels at the edges and outside are kept and mixed: of a view with round corners those of the corners.
template <typename Call>
void within_paths(Graphics& g, NativeBitmap* t, const State& s, const Area& a, Call call) {
    const Shares& c = shares(g, t, s);
    std::vector<uint32_t> kept;
    size_t next = 0;
    const auto edges = [&](int y, auto each) {
        if (y < std::max(a.t, c.area.t) || y >= std::min(a.b, c.area.b)) return;
        const uint8_t* share = c.of.data() + static_cast<size_t>(y - c.area.t) * (c.area.r - c.area.l);
        const auto [from, to] = c.whole[static_cast<size_t>(y - c.area.t)];
        for (int x = std::max(a.l, c.area.l), end = std::min({a.r, c.area.r, from}); x < end; ++x) each(x, share[x - c.area.l]);
        for (int x = std::max(a.l, to), end = std::min(a.r, c.area.r); x < end; ++x) each(x, share[x - c.area.l]);
    };
    size_t count = 0;
    for (int y = a.t; y < a.b; ++y) edges(y, [&](int, uint32_t) { ++count; });
    if (!count) return call();
    kept.resize(count);
    const int width = g.Width(t), height = g.Height(t);
    g.ForEachRow(t, width, height, false, [&](int y, const uint32_t* row, bool) { edges(y, [&](int x, uint32_t) { kept[next++] = row[x]; }); });
    call();
    next = 0;
    g.ForEachRow(t, width, height, true, [&](int y, uint32_t* row, bool) {
        edges(y, [&](int x, uint32_t share) {
            const uint32_t before = kept[next++], after = row[x];
            if (share == 255 || before == after) return;
            uint32_t mixed = 0;
            for (const int shift : {0, 8, 16, 24}) mixed |= ((after >> shift & 255) * share + (before >> shift & 255) * (255 - share) + 127) / 255 << shift;
            row[x] = mixed;
        });
    });
}
// How opaque a group is does not matter for which pixels a call covers.
inline State without_groups(const State& s) {
    State plain = s;
    plain.clip_paths.clear();
    for (size_t at = 0, end; at + 6 <= s.clip_paths.size(); at = end) {
        const auto from = s.clip_paths.begin() + static_cast<std::ptrdiff_t>(at);
        end = std::min(at + 6 + static_cast<size_t>(from[5]), s.clip_paths.size());
        if (!(static_cast<int>(from[0]) & kClipGroup)) plain.clip_paths.insert(plain.clip_paths.end(), from, s.clip_paths.begin() + static_cast<std::ptrdiff_t>(end));
    }
    plain.paths = plain.clip_paths;
    return plain;
}
inline State without_paths(const State& s) {
    State plain = s;
    plain.clip_paths.clear();
    return plain;
}

// Every call that draws a shape: draw(target, state, paint) within area().
template <typename Within, typename Draw>
void drawn(Graphics& g, NativeBitmap* t, const State& s, const PaintSpec& p, Within area, Draw draw) {
    if (s.left_out()) return within_paths(g, t, s, area(), [&] { drawn(g, t, without_paths(s), p, area, draw); });
    if (s.mode == kSrcOver) return draw(t, s, p);
    if (s.mode == kDst) return;
    const Area a = area();
    const int w = a.r - a.l, h = a.b - a.t;
    if (w <= 0 || h <= 0) return;
    const State covering = without_groups(s);
    const auto alone = [&](const PaintSpec& paint, float alpha, const State& s) {
        Words pixels;
        std::string error;
        if (NativeBitmap* b = g.CreateBitmap(w, h, true, &error)) {
            DrawState moved = s;
            moved.m[4] -= static_cast<float>(a.l);
            moved.m[5] -= static_cast<float>(a.t);
            for (int k = 0; k < 4; ++k) moved.clip[k] = k < 2 ? 0 : k == 2 ? w : h;
            moved.paths_at[0] -= static_cast<float>(a.l);
            moved.paths_at[1] -= static_cast<float>(a.t);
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
    const Words source = s.mode == kClear ? alone(full, 1, covering) : alone(p, s.alpha, s), covered = blends_empty(s.mode) && !is_full ? alone(full, 1, covering) : nullptr;
    if (!source || (blends_empty(s.mode) && !is_full && !covered)) return;  // no memory
    blend(g, t, s.mode, a, source.get(), !blends_empty(s.mode) ? nullptr : is_full ? source.get() : covered.get(), w);
}

inline void clear(Graphics& g, NativeBitmap* t, State s, uint32_t c) {
    if (s.left_out()) return within_paths(g, t, s, clip(g, t, s), [&] { clear(g, t, without_paths(s), c); });
    if (!s.clip_paths.empty() && s.mode != hle::kSrcOver) {
        // Smooth edges need more than a clear.
        for (int i = 0; i < 6; ++i) s.m[i] = i == 0 || i == 3 ? 1.0f : 0.0f;
        const Area a = clip(g, t, s);
        PaintSpec p;
        p.color = c;
        return drawn(g, t, s, p, [&] { return a; }, [&](NativeBitmap* on, const DrawState& s, const PaintSpec& p) {
            g.DrawRect(on, s, static_cast<float>(a.l), static_cast<float>(a.t), static_cast<float>(a.r), static_cast<float>(a.b), 0, 0, p);
        });
    }
    if (s.mode == hle::kSrcOver || s.mode == hle::kSrc || s.mode == hle::kClear) return g.Clear(t, s, s.mode == hle::kClear ? 0 : c, s.mode != hle::kSrcOver);
    const Area a = clip(g, t, s);
    const auto alpha = static_cast<uint32_t>(std::lround(static_cast<float>(c >> 24) * s.alpha));
    uint32_t source = alpha << 24;
    for (const int shift : {0, 8, 16}) source |= ((c >> shift & 255) * alpha + 127) / 255 << shift;
    if (s.mode != kDst) blend(g, t, s.mode, a, std::vector<uint32_t>(static_cast<size_t>(a.r - a.l), source).data(), nullptr, 0);
}

}  // namespace modes
}  // namespace axrb::hle
