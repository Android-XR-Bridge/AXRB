// The pixels of a bitmap in one pass between the canvas (premultiplied
// 0xAARRGGBB words, render.h) and the bytes that apps see. The results are
// those of Graphics::GetPixels, CopyPixels and StorePixels with a loop after
// or before them (tests/canvas/canvas_test.cpp compares them). The loops are
// plain so that every compiler vectorises them.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace axrb::hle {

enum class Colours {
    kStored,         // as the canvas has them
    kStraight,       // divided by the alpha, as Bitmap.getPixels gives them
    kPremultiplied,  // the same, multiplied again unless the bitmap is opaque
};

inline uint32_t swap_red_blue(uint32_t p) { return (p & 0xff00ff00) | (p & 0xff) << 16 | (p >> 16 & 0xff); }

inline uint32_t divided_by_alpha(uint32_t p) {
    const uint32_t a = p >> 24;
    if (a == 255) return p;
    if (a == 0) return 0;
    auto channel = [&](int shift) { return std::min<uint32_t>(255, ((p >> shift & 0xff) * 255 + a / 2) / a) << shift; };
    return a << 24 | channel(16) | channel(8) | channel(0);
}
// What is left of a pixel that is divided by its alpha and multiplied again.
inline uint32_t at_most_alpha(uint32_t p) {
    const uint32_t a = p >> 24;
    auto channel = [&](int shift) { return std::min(p >> shift & 0xff, a) << shift; };
    return a << 24 | channel(16) | channel(8) | channel(0);
}

// The words of RGB_565, and the colour that Android makes of one.
inline uint16_t packed_565(uint32_t p) { return static_cast<uint16_t>((p >> 8 & 0xf800) | (p >> 5 & 0x07e0) | (p >> 3 & 0x001f)); }
inline uint32_t unpacked_565(uint32_t w) {
    const uint32_t r = w >> 11, g = w >> 5 & 63, b = w & 31;
    return 0xff000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

// The 16-bit floats of RGBA_F16: value / 255 to the nearest, and back. What is
// below 0, above 1 or not a number has no place in a byte.
constexpr uint16_t half_of(uint32_t value) {
    if (!value) return 0;
    int exponent = 15;
    for (; value < 255; value <<= 1) --exponent;
    return static_cast<uint16_t>((exponent << 10) + (value * 2048 / 255 + 1) / 2 - 1024);
}
constexpr uint8_t byte_of(uint32_t half) {
    const uint32_t exponent = half >> 10 & 31, mantissa = 1024 + (half & 1023);
    if (!exponent || half > 0x7c00) return 0;  // also with a sign
    if (exponent >= 15) return 255;
    return static_cast<uint8_t>((mantissa * 255 + (1u << (24 - exponent))) >> (25 - exponent));
}

// The words of RGBA_1010102: red in the lowest 10 bits, the alpha in the highest two.
constexpr uint32_t packed_1010102(uint32_t p) {
    auto channel = [&](int shift, uint32_t most) { return ((p >> shift & 255) * most + 127) / 255; };
    return channel(16, 1023) | channel(8, 1023) << 10 | channel(0, 1023) << 20 | channel(24, 3) << 30;
}
constexpr uint32_t unpacked_1010102(uint32_t w) {
    auto channel = [&](int shift) { return ((w >> shift & 1023) * 255 + 511) / 1023; };
    return (w >> 30) * 85 << 24 | channel(0) << 16 | channel(10) << 8 | channel(20);
}
// The layouts below go by the bytes of a pixel, but for this one, which has four as well.
constexpr int kFormat1010102 = 10;
constexpr int bytes_of(int format) { return format == kFormat1010102 ? 4 : format; }

constexpr int kPixelBlock = 256;  // so many at a time stay in the first cache

// Whether all pixels of a block are what `colours` asks for already. That is
// the rule: they are opaque, and no colour of the others is above its alpha.
inline bool already(const uint32_t* from, int count, Colours colours) {
    uint32_t all = ~0u;
    if (colours == Colours::kStraight) {
        for (int i = 0; i < count; ++i) all &= from[i];
        return all >> 24 == 255;
    }
    // Two channels at once: the bit above the alpha is lost if the colour is above it.
    if (colours == Colours::kPremultiplied) {
        for (int i = 0; i < count; ++i) {
            const uint32_t p = from[i], alpha = 0x01000100 | p >> 24 | (p >> 8 & 0x00ff0000);
            all &= (alpha - (p & 0x00ff00ff)) & (alpha - (p >> 8 & 0xff));
        }
        return (all & 0x01000100) == 0x01000100;
    }
    return true;
}

// One row of the canvas as `size` bytes per pixel: 8 are R, G, B, A as 16-bit
// floats, 4 are R, G, B, A, 3 are R, G, B, 2 a 5-6-5 word and 1 the alpha;
// kFormat1010102 is a word of that.
inline void read_row(const uint32_t* from, int width, bool has_alpha, Colours colours, uint8_t* to, int size) {
    const uint32_t opaque = has_alpha ? 0 : 0xff000000u;
    if (!has_alpha && colours == Colours::kPremultiplied) colours = Colours::kStraight;
    uint32_t block[kPixelBlock];
    for (int at = 0; at < width; at += kPixelBlock, from += kPixelBlock, to += kPixelBlock * bytes_of(size)) {
        const int count = std::min(kPixelBlock, width - at);
        const uint32_t* p = from;
        if (!already(from, count, colours)) {
            for (int i = 0; i < count; ++i) block[i] = colours == Colours::kStraight ? divided_by_alpha(from[i]) : at_most_alpha(from[i]);
            p = block;
        }
        if (size == 4) {
            uint32_t rgba[kPixelBlock];
            for (int i = 0; i < count; ++i) rgba[i] = swap_red_blue(p[i]) | opaque;
            std::memcpy(to, rgba, static_cast<size_t>(count) * 4);
        } else if (size == 3) {
            for (int i = 0; i < count; ++i) {
                to[3 * i] = static_cast<uint8_t>(p[i] >> 16);
                to[3 * i + 1] = static_cast<uint8_t>(p[i] >> 8);
                to[3 * i + 2] = static_cast<uint8_t>(p[i]);
            }
        } else if (size == 2) {
            uint16_t rgb[kPixelBlock];
            for (int i = 0; i < count; ++i) rgb[i] = packed_565(p[i]);
            std::memcpy(to, rgb, static_cast<size_t>(count) * 2);
        } else if (size == kFormat1010102) {
            uint32_t words[kPixelBlock];
            for (int i = 0; i < count; ++i) words[i] = packed_1010102(p[i] | opaque);
            std::memcpy(to, words, static_cast<size_t>(count) * 4);
        } else if (size == 8) {
            static constexpr auto kHalf = [] {
                std::array<uint16_t, 256> all{};
                for (uint32_t v = 0; v < 256; ++v) all[v] = half_of(v);
                return all;
            }();
            for (int i = 0; i < count; ++i) {
                const uint16_t rgba[4] = {kHalf[p[i] >> 16 & 255], kHalf[p[i] >> 8 & 255], kHalf[p[i] & 255], kHalf[(p[i] | opaque) >> 24]};
                std::memcpy(to + 8 * i, rgba, 8);
            }
        } else {
            for (int i = 0; i < count; ++i) to[i] = static_cast<uint8_t>((p[i] | opaque) >> 24);
        }
    }
}

// The same bytes as one row of the canvas; `size` is not 3. The canvas
// has more colours than RGB_565, and keeps its own where the word is the same.
inline void write_row(const uint8_t* from, int width, bool has_alpha, uint32_t* to, int size = 4) {
    const uint32_t opaque = has_alpha ? 0 : 0xff000000u;
    if (size == 1) {
        for (int i = 0; i < width; ++i) to[i] = static_cast<uint32_t>(from[i]) << 24 | opaque;
        return;
    }
    if (size == 2) {
        for (int i = 0; i < width; ++i) {
            uint16_t word;
            std::memcpy(&word, from + 2 * i, 2);
            to[i] = packed_565(to[i]) == word ? to[i] | 0xff000000u : unpacked_565(word);
        }
        return;
    }
    if (size == 8) {
        for (int i = 0; i < width; ++i) {
            uint16_t rgba[4];
            std::memcpy(rgba, from + 8 * i, 8);
            to[i] = static_cast<uint32_t>(byte_of(rgba[3])) << 24 | byte_of(rgba[0]) << 16 | byte_of(rgba[1]) << 8 | byte_of(rgba[2]) | opaque;
        }
        return;
    }
    if (size == kFormat1010102) {
        for (int i = 0; i < width; ++i) {
            uint32_t word;
            std::memcpy(&word, from + 4 * i, 4);
            to[i] = unpacked_1010102(word) | opaque;
        }
        return;
    }
    uint32_t block[kPixelBlock];
    for (int at = 0; at < width; at += kPixelBlock, from += sizeof block, to += kPixelBlock) {
        const int count = std::min(kPixelBlock, width - at);
        std::memcpy(block, from, static_cast<size_t>(count) * 4);
        for (int i = 0; i < count; ++i) to[i] = swap_red_blue(block[i]) | opaque;
    }
}

}  // namespace axrb::hle
