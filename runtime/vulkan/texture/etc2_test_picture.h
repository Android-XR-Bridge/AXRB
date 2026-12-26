#pragma once
// What the GPU has to transcode correctly before it gets a game's ETC2 and EAC
// textures (gpu_etc2.h): in each of the seven formats two slices of 9 x 7
// blocks out of a wider picture, whose bytes are the same for every format.
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>
#include "etc2_to_bc.h"

namespace axrb::texture {

struct Etc2TestPicture {
    static constexpr uint32_t kAcross = 9, kDown = 7, kSlices = 2, kRow = 11, kRows = 8;  // blocks
    static constexpr uint32_t kFormats = 7;                                                // Codec 1 to 7
    static constexpr uint32_t kBytes = kRow * kRows * kSlices * 16;

    // Random blocks, but also those that are rare among them: the modes made of
    // overflows, and one colour only.
    static std::vector<uint8_t> make() {
        std::mt19937_64 random(1);
        std::vector<uint8_t> out(kBytes);
        for (uint32_t i = 0; i < kBytes / 8; ++i) {
            uint64_t b = random();
            auto overflows = [&b](int channel) {  // a base colour of 5 bits plus a signed step of 3
                const int color = int(b >> (59 - 8 * channel) & 31) + (int(b >> (56 - 8 * channel) & 7) ^ 4) - 4;
                return color < 0 || color > 31;
            };
            auto mode = [&] { return !(b >> 33 & 1) ? 4u : overflows(0) ? 0u : overflows(1) ? 1u : overflows(2) ? 2u : 3u; };
            constexpr uint64_t oneIndex[4] = {0, 0xFFFF, 0xFFFF0000, 0xFFFFFFFF};
            if (i % 8 < 3) while (mode() != i % 8) b = random();  // T, H, planar
            if (i % 8 == 3)  // one colour: no steps, the same table twice, one index
                b = (b & 0xF8F8F8E000000000) | (b >> 37 & 7) << 34 | 1ull << 33 | oneIndex[i / 8 % 4];
            if (i % 8 == 4) b = (b & ~0x2FFFFFFFFull) | oneIndex[i / 8 % 4];  // two colours, or with 1-bit alpha none
            if (i % 8 == 5) b = (b & 0x00FFFFFF0000FFFF) | 0xF8ull << 56 | 1ull << 33;  // full red in every pixel
            if (i % 8 == 6) b = (b & 0x00FFFFFFFFFFFFFF) | 0x80ull << 56;  // the lowest signed EAC value, -128, which counts as -127
            for (uint32_t k = 0; k < 8; ++k) out[8 * i + k] = uint8_t(b >> (56 - 8 * k));
        }
        return out;
    }
    // Whether these are the CPU's blocks of every format, one after the other.
    static bool right(const uint8_t* made) {
        const std::vector<uint8_t> picture = make();
        for (uint32_t codec = 1; codec <= kFormats; ++codec)
            for (uint32_t i = 0; i < kAcross * kDown * kSlices; ++i) {
                const uint32_t bytes = block_bytes(Codec(codec)), x = i % kAcross, y = i / kAcross % kDown, z = i / (kAcross * kDown);
                uint8_t block[16];
                transcode_block(Codec(codec), &picture[((z * kRows + y) * kRow + x) * bytes], block);
                if (std::memcmp(made, block, bytes)) return false;
                made += bytes;
            }
        return true;
    }
};

} // namespace axrb::texture
