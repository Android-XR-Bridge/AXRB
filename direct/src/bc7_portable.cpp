// The BC7 encoder for hosts that have none of ISPC's prebuilt objects (macOS):
// the functions of bc7e_ispc.h that astc_to_bc7.h uses, in plain C++. Only
// Macs with an Intel or AMD GPU need it; Apple's read ASTC themselves.
//
// Every block is mode 6: one pair of RGBA endpoints with 7 bits and a shared
// low bit each, 16 weights. The endpoints are the extremes of the texels along
// their principal axis, improved once by least squares.

#include "texture/bc7e/bc7e_ispc.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

constexpr int kWeights[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

struct Endpoints {
    int value[2][4];  // 8 bits, the lowest being the endpoint's p-bit
};

// The nearest endpoint whose four channels share their low bit.
void quantize(const float from[4], int out[4]) {
    float best = 1e30f;
    for (int p = 0; p < 2; ++p) {
        int q[4];
        float error = 0;
        for (int c = 0; c < 4; ++c) {
            q[c] = std::clamp(static_cast<int>(std::lround((from[c] - p) / 2)), 0, 127) * 2 + p;
            error += (from[c] - q[c]) * (from[c] - q[c]);
        }
        // Opaque blocks stay opaque.
        if (from[3] >= 255 && !p) error += 1e6f;
        if (error < best) {
            best = error;
            std::memcpy(out, q, sizeof q);
        }
    }
}

int select(const Endpoints& e, const uint8_t (*texels)[4], int index[16]) {
    int palette[16][4];
    for (int i = 0; i < 16; ++i)
        for (int c = 0; c < 4; ++c) palette[i][c] = ((64 - kWeights[i]) * e.value[0][c] + kWeights[i] * e.value[1][c] + 32) >> 6;
    int total = 0;
    for (int t = 0; t < 16; ++t) {
        int best = 1 << 30;
        for (int i = 0; i < 16; ++i) {
            int error = 0;
            for (int c = 0; c < 4; ++c) {
                const int d = palette[i][c] - texels[t][c];
                error += d * d;
            }
            if (error < best) best = error, index[t] = i;
        }
        total += best;
    }
    return total;
}

void encode(const uint8_t (*texels)[4], uint64_t out[2]) {
    float mean[4] = {}, low[4], high[4];
    for (int t = 0; t < 16; ++t)
        for (int c = 0; c < 4; ++c) mean[c] += texels[t][c] / 16.0f;
    float covariance[4][4] = {};
    for (int t = 0; t < 16; ++t)
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) covariance[i][j] += (texels[t][i] - mean[i]) * (texels[t][j] - mean[j]);
    // The principal axis, by power iteration.
    float axis[4] = {1, 1, 1, 1};
    for (int c = 0; c < 4; ++c) axis[c] = covariance[c][0] + covariance[c][1] + covariance[c][2] + covariance[c][3] + 1e-3f;
    for (int round = 0; round < 6; ++round) {
        float next[4] = {}, longest = 0;
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) next[i] += covariance[i][j] * axis[j];
            longest = std::max(longest, std::fabs(next[i]));
        }
        if (longest < 1e-6f) break;
        for (int c = 0; c < 4; ++c) axis[c] = next[c] / longest;
    }
    float length = 0, first = 1e30f, last = -1e30f;
    for (const float a : axis) length += a * a;
    for (int t = 0; t < 16; ++t) {
        float at = 0;
        for (int c = 0; c < 4; ++c) at += (texels[t][c] - mean[c]) * axis[c];
        at /= length;
        first = std::min(first, at);
        last = std::max(last, at);
    }
    for (int c = 0; c < 4; ++c) {
        low[c] = std::clamp(mean[c] + axis[c] * first, 0.0f, 255.0f);
        high[c] = std::clamp(mean[c] + axis[c] * last, 0.0f, 255.0f);
    }
    Endpoints best;
    int index[16];
    quantize(low, best.value[0]);
    quantize(high, best.value[1]);
    int error = select(best, texels, index);
    if (error) {
        // The endpoints that fit these weights best.
        float aa = 0, ab = 0, bb = 0, ax[4] = {}, bx[4] = {};
        for (int t = 0; t < 16; ++t) {
            const float b = kWeights[index[t]] / 64.0f, a = 1 - b;
            aa += a * a, ab += a * b, bb += b * b;
            for (int c = 0; c < 4; ++c) ax[c] += a * texels[t][c], bx[c] += b * texels[t][c];
        }
        const float determinant = aa * bb - ab * ab;
        if (std::fabs(determinant) > 1e-4f) {
            for (int c = 0; c < 4; ++c) {
                low[c] = std::clamp((ax[c] * bb - bx[c] * ab) / determinant, 0.0f, 255.0f);
                high[c] = std::clamp((bx[c] * aa - ax[c] * ab) / determinant, 0.0f, 255.0f);
            }
            Endpoints refined;
            int again[16];
            quantize(low, refined.value[0]);
            quantize(high, refined.value[1]);
            if (select(refined, texels, again) < error) {
                best = refined;
                std::memcpy(index, again, sizeof index);
            }
        }
    }
    // The first weight has three bits: its highest must be 0.
    if (index[0] & 8) {
        std::swap(best.value[0], best.value[1]);
        for (int& i : index) i = 15 - i;
    }
    out[0] = out[1] = 0;
    int at = 0;
    const auto put = [&](uint64_t value, int bits) {
        out[at / 64] |= value << (at % 64);
        if (at % 64 + bits > 64) out[at / 64 + 1] |= value >> (64 - at % 64);
        at += bits;
    };
    put(1u << 6, 7);
    for (int c = 0; c < 4; ++c)
        for (int e = 0; e < 2; ++e) put(static_cast<uint64_t>(best.value[e][c] >> 1), 7);
    for (int e = 0; e < 2; ++e) put(static_cast<uint64_t>(best.value[e][0] & 1), 1);
    for (int t = 0; t < 16; ++t) put(static_cast<uint64_t>(index[t]), t ? 4 : 3);
}

}  // namespace

namespace ispc {
extern "C" {

void bc7e_compress_block_init() {}

void bc7e_compress_block_params_init_ultrafast(bc7e_compress_block_params* p, bool perceptual) {
    std::memset(p, 0, sizeof *p);
    p->m_perceptual = perceptual;
}

void bc7e_compress_blocks(uint32_t count, uint64_t* blocks, const uint32_t* pixels, const bc7e_compress_block_params*) {
    for (uint32_t i = 0; i < count; ++i) encode(reinterpret_cast<const uint8_t(*)[4]>(pixels + size_t{16} * i), blocks + size_t{2} * i);
}

}  // extern "C"
}  // namespace ispc
