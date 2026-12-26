// android.graphics.ColorFilter on the colours of the canvas. The formulas are
// those of Skia, which Android draws with: the blend modes of
// SkRasterPipeline_opts.h with the filter's colour as the source, and the
// stages of SkMatrixColorFilter.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace axrb::hle {

class ColorFilter {
public:
    // ColorFilter.spec(): the ordinal of a PorterDuff.Mode (18 is BlendMode.MULTIPLY) and a colour,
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
        Block c;
        int32_t channel[kBlock];
        for (int n; count > 0; p += n, count -= n) {
            n = std::min(count, kBlock);
            for (int k = 0; k < 4; ++k) {
                for (int i = 0; i < n; ++i) channel[i] = static_cast<int32_t>(p[i] >> 8 * k & 255);
                for (int i = 0; i < n; ++i) c[k][i] = static_cast<float>(channel[i]) * (1 / 255.0f);
            }
            apply(c, n);
            std::fill_n(p, n, 0);
            for (int i = 0; i < n; ++i) c[3][i] = within(c[3][i], 1);
            for (int k = 0; k < 4; ++k) {
                for (int i = 0; i < n; ++i) channel[i] = static_cast<int32_t>(within(c[k][i], c[3][i]) * 255 + 0.5f);  // no colour is above its alpha
                for (int i = 0; i < n; ++i) p[i] |= static_cast<uint32_t>(channel[i]) << 8 * k;
            }
        }
    }
    // The colour of a Paint, which is not premultiplied.
    uint32_t color(uint32_t argb) const {
        Block c;
        c[3][0] = (argb >> 24) / 255.0f;
        for (int k = 0; k < 3; ++k) c[k][0] = (argb >> 8 * k & 255) / 255.0f * c[3][0];
        apply(c, 1);
        const float alpha = std::clamp(c[3][0], 0.0f, 1.0f);
        uint32_t out = static_cast<uint32_t>(alpha * 255 + 0.5f) << 24;
        for (int k = 0; k < 3 && alpha > 0; ++k) out |= static_cast<uint32_t>(std::clamp(c[k][0] / alpha, 0.0f, 1.0f) * 255 + 0.5f) << 8 * k;
        return out;
    }

private:
    static constexpr int kBlock = 256, kMatrix = -2;
    using Block = float[4][kBlock];  // blue, green, red, alpha

    static float within(float v, float most) {
        const float low = v < most ? v : most;
        return low > 0 ? low : 0;
    }
    void apply(Block& c, int n) const {
        if (mode_ == kMatrix) return multiply(c, n);
        float alpha[kBlock];
        std::copy_n(c[3], n, alpha);
        const float sa = color_[3];
        // f(s, d, da) for every channel: s is the filter's and d the pixel's. The compiler vectorises these loops.
        const auto each = [&](auto f) {
            for (int k = 0; k < 4; ++k) {
                const float s = color_[k];
                float* d = c[k];
                for (int i = 0; i < n; ++i) d[i] = f(s, d[i], alpha[i]);
            }
        };
        switch (mode_) {
            case 0: return each([](float, float, float) { return 0.0f; });                                             // CLEAR
            case 1: return each([](float s, float, float) { return s; });                                              // SRC
            case 3: return each([sa](float s, float d, float) { return s + d * (1 - sa); });                           // SRC_OVER
            case 4: return each([](float s, float d, float da) { return d + s * (1 - da); });                          // DST_OVER
            case 5: return each([](float s, float, float da) { return s * da; });                                      // SRC_IN
            case 6: return each([sa](float, float d, float) { return d * sa; });                                       // DST_IN
            case 7: return each([](float s, float, float da) { return s * (1 - da); });                                // SRC_OUT
            case 8: return each([sa](float, float d, float) { return d * (1 - sa); });                                 // DST_OUT
            case 9: return each([sa](float s, float d, float da) { return s * da + d * (1 - sa); });                   // SRC_ATOP
            case 10: return each([sa](float s, float d, float da) { return d * sa + s * (1 - da); });                  // DST_ATOP
            case 11: return each([sa](float s, float d, float da) { return s * (1 - da) + d * (1 - sa); });            // XOR
            case 12: return each([sa](float s, float d, float da) { return s + d - std::max(s * da, d * sa); });       // DARKEN
            case 13: return each([sa](float s, float d, float da) { return s + d - std::min(s * da, d * sa); });       // LIGHTEN
            case 14: return each([](float s, float d, float) { return s * d; });                                       // MULTIPLY
            case 15: return each([](float s, float d, float) { return s + d - s * d; });                               // SCREEN
            case 16: return each([](float s, float d, float) { return s + d; });                                       // ADD
            case 17:                                                                                                   // OVERLAY
                return each([sa](float s, float d, float da) {
                    return s * (1 - da) + d * (1 - sa) + (2 * d <= da ? 2 * s * d : sa * da - 2 * (da - d) * (sa - s));
                });
            case 18: return each([sa](float s, float d, float da) { return s * d + s * (1 - da) + d * (1 - sa); });    // BlendMode.MULTIPLY
            default: return;                                                                                           // DST
        }
    }
    void multiply(Block& c, int n) const {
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
