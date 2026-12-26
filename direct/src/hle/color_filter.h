// android.graphics.ColorFilter and PorterDuffXfermode on the colours of the
// canvas. The formulas are those of Skia, which Android draws with: the blend
// modes of SkRasterPipeline_opts.h, for a filter with its colour as the source,
// and the stages of SkMatrixColorFilter.cpp.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace axrb::hle {

// Colours of some pixels between 0 and 1, multiplied by their alpha: blue, green, red, alpha.
constexpr int kColourBlock = 256;
using ColourBlock = float[4][kColourBlock];

inline void unpack(const uint32_t* p, int n, ColourBlock& c) {
    int32_t channel[kColourBlock];
    for (int k = 0; k < 4; ++k) {
        float* values = c[k];
        for (int i = 0; i < n; ++i) channel[i] = static_cast<int32_t>(p[i] >> 8 * k & 255);
        for (int i = 0; i < n; ++i) values[i] = static_cast<float>(channel[i]) * (1 / 255.0f);
    }
}
inline void pack(const ColourBlock& c, int n, uint32_t* p) {
    const auto within = [](float v, float most) {
        const float low = v < most ? v : most;
        return low > 0 ? low : 0;
    };
    int32_t channel[kColourBlock];
    float alpha[kColourBlock];
    const float* last = c[3];
    std::fill_n(p, n, 0);
    for (int i = 0; i < n; ++i) alpha[i] = within(last[i], 1);
    for (int k = 0; k < 4; ++k) {
        const float* values = c[k];
        for (int i = 0; i < n; ++i) channel[i] = static_cast<int32_t>(within(values[i], alpha[i]) * 255 + 0.5f);  // no colour is above its alpha
        for (int i = 0; i < n; ++i) p[i] |= static_cast<uint32_t>(channel[i]) << 8 * k;
    }
}

// Calls each(f) for the ordinal of a PorterDuff.Mode, or 18 for BlendMode.MULTIPLY, with f(s, d, sa, da) for one channel of
// a source and of what is there.
template <typename Each>
void blend_mode(int mode, Each each) {
    switch (mode) {
        case 0: return each([](float, float, float, float) { return 0.0f; });                                              // CLEAR
        case 1: return each([](float s, float, float, float) { return s; });                                               // SRC
        case 3: return each([](float s, float d, float sa, float) { return s + d * (1 - sa); });                           // SRC_OVER
        case 4: return each([](float s, float d, float, float da) { return d + s * (1 - da); });                           // DST_OVER
        case 5: return each([](float s, float, float, float da) { return s * da; });                                       // SRC_IN
        case 6: return each([](float, float d, float sa, float) { return d * sa; });                                       // DST_IN
        case 7: return each([](float s, float, float, float da) { return s * (1 - da); });                                 // SRC_OUT
        case 8: return each([](float, float d, float sa, float) { return d * (1 - sa); });                                 // DST_OUT
        case 9: return each([](float s, float d, float sa, float da) { return s * da + d * (1 - sa); });                   // SRC_ATOP
        case 10: return each([](float s, float d, float sa, float da) { return d * sa + s * (1 - da); });                  // DST_ATOP
        case 11: return each([](float s, float d, float sa, float da) { return s * (1 - da) + d * (1 - sa); });            // XOR
        case 12: return each([](float s, float d, float sa, float da) { return s + d - std::max(s * da, d * sa); });       // DARKEN
        case 13: return each([](float s, float d, float sa, float da) { return s + d - std::min(s * da, d * sa); });       // LIGHTEN
        case 14: return each([](float s, float d, float, float) { return s * d; });                                        // MULTIPLY
        case 15: return each([](float s, float d, float, float) { return s + d - s * d; });                                // SCREEN
        case 16: return each([](float s, float d, float, float) { return s + d; });                                        // ADD
        case 17:                                                                                                           // OVERLAY
            return each([](float s, float d, float sa, float da) {
                return s * (1 - da) + d * (1 - sa) + (2 * d <= da ? 2 * s * d : sa * da - 2 * (da - d) * (sa - s));
            });
        case 18: return each([](float s, float d, float sa, float da) { return s * d + s * (1 - da) + d * (1 - sa); });    // BlendMode.MULTIPLY
        default: return;                                                                                                   // DST
    }
}

// The modes that only BlendMode has, 19 to 28: https://www.w3.org/TR/compositing-1/#blending, as in Skia. Where there is a source and
// something below it, each decides the colour. The rest and the alpha are those of SRC_OVER.
constexpr int kFirstMix = 19;
using Rgb = std::array<float, 3>;  // blue, green, red, not multiplied by their alpha

inline float light(const Rgb& c) { return 0.11f * c[0] + 0.59f * c[1] + 0.3f * c[2]; }
inline float least(const Rgb& c) { return std::min(c[0], std::min(c[1], c[2])); }
inline float range(const Rgb& c) { return std::max(c[0], std::max(c[1], c[2])) - least(c); }
inline Rgb with_range(const Rgb& c, float wanted) {
    const float low = least(c), before = range(c), by = before > 0 ? wanted / before : 0;
    return {(c[0] - low) * by, (c[1] - low) * by, (c[2] - low) * by};
}
inline Rgb with_light(Rgb c, float wanted) {
    const float more = wanted - light(c);
    for (float& v : c) v += more;
    const float low = least(c), high = low + range(c);
    const float up = low < 0 ? wanted / (wanted - low) : 1, down = high > 1 ? (1 - wanted) / (high - wanted) : 1;
    for (float& v : c) v = wanted + (v - wanted) * up * down;  // back between 0 and 1
    return c;
}

inline void mix_colours(int mode, const ColourBlock& s, ColourBlock& d, int n) {
    const auto mix = [&](auto f) {
        for (int i = 0; i < n; ++i) {
            const float sa = s[3][i], da = d[3][i], both = sa * da;
            Rgb mixed{};
            if (both > 0) mixed = f(Rgb{s[0][i] / sa, s[1][i] / sa, s[2][i] / sa}, Rgb{d[0][i] / da, d[1][i] / da, d[2][i] / da});
            for (int k = 0; k < 3; ++k) d[k][i] = s[k][i] * (1 - da) + d[k][i] * (1 - sa) + both * mixed[k];
            d[3][i] = sa + da - both;
        }
    };
    const auto each = [&](auto f) {
        mix([&](const Rgb& s, const Rgb& d) { return Rgb{f(s[0], d[0]), f(s[1], d[1]), f(s[2], d[2])}; });
    };
    switch (mode) {
        case 19: return each([](float s, float d) { return d == 0 ? 0 : s == 1 ? 1 : std::min(1.0f, d / (1 - s)); });       // COLOR_DODGE
        case 20: return each([](float s, float d) { return d == 1 ? 1 : s == 0 ? 0 : 1 - std::min(1.0f, (1 - d) / s); });   // COLOR_BURN
        case 21: return each([](float s, float d) { return s <= 0.5f ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d); });           // HARD_LIGHT
        case 22:                                                                                                            // SOFT_LIGHT
            return each([](float s, float d) {
                if (s <= 0.5f) return d - (1 - 2 * s) * d * (1 - d);
                return d + (2 * s - 1) * ((d <= 0.25f ? ((16 * d - 12) * d + 4) * d : std::sqrt(d)) - d);
            });
        case 23: return each([](float s, float d) { return std::abs(s - d); });                                             // DIFFERENCE
        case 24: return each([](float s, float d) { return s + d - 2 * s * d; });                                           // EXCLUSION
        case 25: return mix([](const Rgb& s, const Rgb& d) { return with_light(with_range(s, range(d)), light(d)); });      // HUE
        case 26: return mix([](const Rgb& s, const Rgb& d) { return with_light(with_range(d, range(s)), light(d)); });      // SATURATION
        case 27: return mix([](const Rgb& s, const Rgb& d) { return with_light(s, light(d)); });                            // COLOR
        case 28: return mix([](const Rgb& s, const Rgb& d) { return with_light(d, light(s)); });                            // LUMINOSITY
    }
}

// CLEAR, SRC, SRC_IN, DST_IN, SRC_OUT, DST_ATOP and MULTIPLY change what is there also where the source is empty.
constexpr bool blends_empty(int mode) { return 0b100'0100'1110'0011 >> mode & 1; }

// Draws `count` premultiplied words on others. Where a shape covers a pixel in part, `from` is that part of the source and
// Skia mixes blend(source, there) with what was there. All modes are linear in the source, so that is blend(from, there), plus the
// share of `there` which is not covered for those that change it without a source: of `covered` only the alpha counts, null is all.
inline void blend_words(int mode, const uint32_t* from, const uint32_t* covered, uint32_t* to, int count, bool has_alpha) {
    ColourBlock s, d;
    float alpha[kColourBlock], kept[kColourBlock];
    const uint32_t opaque = has_alpha ? 0 : 0xff000000u;
    for (int at = 0; at < count; at += kColourBlock) {
        const int n = std::min(count - at, kColourBlock);
        uint32_t* p = to + at;
        for (int i = 0; i < n; ++i) p[i] |= opaque;
        unpack(p, n, d);
        unpack(from + at, n, s);
        std::copy_n(d[3], n, alpha);
        if (covered)
            for (int i = 0; i < n; ++i) kept[i] = static_cast<float>(255 - static_cast<int32_t>(covered[at + i] >> 24)) * (1 / 255.0f);
        if (mode >= kFirstMix) mix_colours(mode, s, d, n);
        blend_mode(mode, [&](auto f) {
            const int pixels = n;  // with variables of its own the compiler vectorises the loops
            for (int k = 0; k < 4; ++k) {
                const float *source = s[k], *sa = s[3], *da = alpha, *some = kept;
                float* there = d[k];
                if (covered)
                    for (int i = 0; i < pixels; ++i) there[i] = f(source[i], there[i], sa[i], da[i]) + there[i] * some[i];
                else
                    for (int i = 0; i < pixels; ++i) there[i] = f(source[i], there[i], sa[i], da[i]);
            }
        });
        pack(d, n, p);
        for (int i = 0; i < n; ++i) p[i] |= opaque;
    }
}

class ColorFilter {
public:
    // ColorFilter.spec(): the ordinal of a PorterDuff.Mode and a colour,
    // or the 20 floats of a ColorMatrix. Anything else changes nothing.
    explicit ColorFilter(const std::vector<int32_t>& spec) {
        if (spec.size() == 2) {
            mode_ = spec[0];
            const auto color = static_cast<uint32_t>(spec[1]);
            for (int c = 0; c < 4; ++c) color_[c] = (color >> 8 * c & 255) / 255.0f * (c < 3 ? (color >> 24) / 255.0f : 1);
        } else if (spec.size() == 20) {
            mode_ = kMatrix;
            std::memcpy(matrix_, spec.data(), sizeof matrix_);
            for (int row = 0; row < 4; ++row) matrix_[row][4] /= 255;
        }
    }

    // Premultiplied words, as the canvas has them.
    void words(uint32_t* p, int count) const {
        ColourBlock c;
        for (int n; count > 0; p += n, count -= n) {
            n = std::min(count, kColourBlock);
            unpack(p, n, c);
            apply(c, n);
            pack(c, n, p);
        }
    }
    // The colour of a Paint, which is not premultiplied.
    uint32_t color(uint32_t argb) const {
        ColourBlock c;
        c[3][0] = (argb >> 24) / 255.0f;
        for (int k = 0; k < 3; ++k) c[k][0] = (argb >> 8 * k & 255) / 255.0f * c[3][0];
        apply(c, 1);
        const float alpha = std::clamp(c[3][0], 0.0f, 1.0f);
        uint32_t out = static_cast<uint32_t>(alpha * 255 + 0.5f) << 24;
        for (int k = 0; k < 3 && alpha > 0; ++k) out |= static_cast<uint32_t>(std::clamp(c[k][0] / alpha, 0.0f, 1.0f) * 255 + 0.5f) << 8 * k;
        return out;
    }

private:
    static constexpr int kMatrix = -2;

    void apply(ColourBlock& c, int n) const {
        if (mode_ == kMatrix) return multiply(c, n);
        // The filter's colour is the source and the pixel what is there.
        if (mode_ >= kFirstMix) {
            ColourBlock source;
            for (int k = 0; k < 4; ++k) std::fill_n(source[k], n, color_[k]);
            return mix_colours(mode_, source, c, n);
        }
        float alpha[kColourBlock];
        std::copy_n(c[3], n, alpha);
        blend_mode(mode_, [&](auto f) {
            const int pixels = n;
            for (int k = 0; k < 4; ++k) {
                const float s = color_[k], sa = color_[3], *da = alpha;
                float* d = c[k];
                for (int i = 0; i < pixels; ++i) d[i] = f(s, d[i], sa, da[i]);
            }
        });
    }
    void multiply(ColourBlock& c, int n) const {
        for (int i = 0; i < n; ++i) {
            const float a = c[3][i], divide = a > 0 ? 1 / a : 0, r = c[2][i] * divide, g = c[1][i] * divide, b = c[0][i] * divide;
            const auto row = [&](const float* m) { return m[0] * r + m[1] * g + m[2] * b + m[3] * a + m[4]; };
            const float alpha = std::min(std::max(row(matrix_[3]), 0.0f), 1.0f);
            for (int k = 0; k < 3; ++k) c[k][i] = row(matrix_[2 - k]) * alpha;
            c[3][i] = alpha;
        }
    }

    int mode_ = 2;
    float color_[4] = {};
    float matrix_[4][5] = {};
};

}  // namespace axrb::hle
