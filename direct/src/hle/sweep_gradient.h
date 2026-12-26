// android.graphics.SweepGradient: the colours round a centre. Angles, stops and
// what is between them are those of Skia, which Android draws with:
// SkSweepGradient.cpp, SkGradientShader.cpp and the stages xy_to_unit_angle and
// gradient of SkRasterPipeline_opts.h.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "color_filter.h"

namespace axrb::hle {

class SweepGradient {
public:
    // Without `positions` the colours are evenly spaced. `matrix` leads from the pixels to the gradient, whose centre is the origin.
    SweepGradient(const int32_t* colours, const float* positions, int count, const float* matrix) : m_(matrix) {
        const auto word = [&](int i) {  // as unpack() has it
            const uint32_t c = static_cast<uint32_t>(colours[i]);
            const float a = static_cast<float>(c >> 24) / 255;
            return Stop{0, {static_cast<float>(c & 255) / 255 * a, static_cast<float>(c >> 8 & 255) / 255 * a, static_cast<float>(c >> 16 & 255) / 255 * a, a}, {}};
        };
        // The first colour begins at 0, the last goes on to the end, and no position is before the one ahead of it.
        stops_.push_back(word(0));
        for (int i = 0; i < count; ++i) {
            const float position = positions ? positions[i] : static_cast<float>(i) / static_cast<float>(count - 1);
            Stop &before = stops_.back(), next = word(i);
            next.from = position > before.from ? std::min(position, 1.0f) : before.from;
            if (next.from > before.from) {
                for (int k = 0; k < 4; ++k) before.slope[k] = (next.colour[k] - before.colour[k]) / (next.from - before.from);
                stops_.push_back(next);
            } else {
                before = next;
            }
        }
    }

    // Row `y` of the picture.
    void row(int y, int width, uint32_t* out) const {
        ColourBlock colours;
        float turn[kColourBlock];
        int32_t which[kColourBlock];
        for (int begin = 0; begin < width; begin += kColourBlock) {
            const int n = std::min(width - begin, kColourBlock);
            angles(static_cast<float>(begin) + 0.5f, static_cast<float>(y) + 0.5f, n, turn);
            std::fill_n(which, n, 0);
            for (size_t s = 1; s < stops_.size(); ++s) {
                const float from = stops_[s].from;
                for (int i = 0; i < n; ++i) which[i] += turn[i] >= from ? 1 : 0;
            }
            for (int i = 0; i < n; ++i) {
                const Stop& s = stops_[static_cast<size_t>(which[i])];
                const float past = turn[i] - s.from;
                for (int k = 0; k < 4; ++k) colours[k][i] = s.colour[k] + past * s.slope[k];
            }
            pack(colours, n, out + begin);
        }
    }

private:
    struct Stop {
        float from;
        float colour[4], slope[4];  // multiplied by the alpha, from here to the next stop
    };

    // How far round from the x axis, clockwise on the screen, between 0 and 1.
    void angles(float x, float y, int n, float* turn) const {
        const float x0 = m_[0] * x + m_[2] * y + m_[4], y0 = m_[1] * x + m_[3] * y + m_[5], dx = m_[0], dy = m_[1];
        // Without branches, so that compilers take several pixels at once: each `over` is 0 or 1.
        for (int i = 0; i < n; ++i) {
            const float at = static_cast<float>(i), px = x0 + dx * at, py = y0 + dy * at;
            const float ax = px > -px ? px : -px, ay = py > -py ? py : -py, less = ax < ay ? ax : ay, more = ax > ay ? ax : ay;
            const float slope = less / (more > kTiny ? more : kTiny), s = slope * slope;  // 0 at the centre
            float phi = slope * (0.15912117063999176025390625f + s * (-5.185396969318389892578125e-2f + s * (2.476101927459239959716796875e-2f + s * -7.0547382347285747528076171875e-3f)));
            const float over_eighth = static_cast<float>(ax < ay ? 1 : 0), over_quarter = static_cast<float>(px < 0 ? 1 : 0), over_half = static_cast<float>(py < 0 ? 1 : 0);
            phi += over_eighth * (0.25f - 2 * phi);
            phi += over_quarter * (0.5f - 2 * phi);
            turn[i] = phi + over_half * (1 - 2 * phi);
        }
    }

    static constexpr float kTiny = 1e-30f;
    const float* m_;
    std::vector<Stop> stops_;
};

}  // namespace axrb::hle
