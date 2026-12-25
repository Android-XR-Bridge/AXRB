#pragma once
// Reading what the game wrote into mapped Vulkan memory.
//
// Games ask for upload memory that is host-visible and coherent, and on a
// desktop GPU that is write-combined memory: fast to write, but an ordinary
// load goes to memory on its own for every few bytes (about 300 MB/s, and
// 60 MB/s from device-local memory over PCIe). A streaming load fetches a
// whole cache line, several of them at a time, which is about 27 times as
// fast. On cached memory it is an ordinary load.
//
// For the HLE runtime (hle_textures.h); elsewhere these are memcpy and memcmp.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "hle_textures.h"
#if defined(_M_X64) || defined(__x86_64__)
#include <smmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#endif

namespace axrb::texture {

#if defined(_M_X64) || defined(__x86_64__)
inline bool streaming_loads() {
    static const bool available = [] {
#if defined(_MSC_VER)
        int leaf[4]{};
        __cpuid(leaf, 1);
        return (leaf[2] & (1 << 19)) != 0; // SSE4.1
#else
        return __builtin_cpu_supports("sse4.1") != 0;
#endif
    }();
    return available;
}
// `from` on a 16-byte boundary, `size` a multiple of 64.
#if !defined(_MSC_VER) || defined(__clang__)
__attribute__((target("sse4.1")))
#endif
inline void stream_lines(uint8_t* to, const uint8_t* from, size_t size) {
    // Streaming loads are not ordered with earlier writes to such memory.
    _mm_mfence();
    for (size_t i = 0; i < size; i += 64) {
        auto* in = reinterpret_cast<__m128i*>(const_cast<uint8_t*>(from + i));
        auto* out = reinterpret_cast<__m128i*>(to + i);
        const __m128i a = _mm_stream_load_si128(in), b = _mm_stream_load_si128(in + 1);
        const __m128i c = _mm_stream_load_si128(in + 2), d = _mm_stream_load_si128(in + 3);
        _mm_storeu_si128(out, a);
        _mm_storeu_si128(out + 1, b);
        _mm_storeu_si128(out + 2, c);
        _mm_storeu_si128(out + 3, d);
    }
}
#endif

// memcpy from mapped memory.
inline void copy_mapped(void* to, const void* from, size_t size) {
    auto* out = static_cast<uint8_t*>(to);
    auto* in = static_cast<const uint8_t*>(from);
#if defined(_M_X64) || defined(__x86_64__)
    if (size >= 128 && hle_textures() && streaming_loads()) {
        const size_t head = (0 - reinterpret_cast<uintptr_t>(in)) & 63;
        std::memcpy(out, in, head);
        const size_t lines = (size - head) & ~size_t(63);
        stream_lines(out + head, in + head, lines);
        out += head + lines;
        in += head + lines;
        size -= head + lines;
    }
#endif
    std::memcpy(out, in, size);
}

// Whether mapped memory still holds the bytes of `copy`.
inline bool mapped_equals(const void* mapped, const void* copy, size_t size) {
    if (!hle_textures()) return std::memcmp(mapped, copy, size) == 0;
    auto* in = static_cast<const uint8_t*>(mapped);
    auto* expected = static_cast<const uint8_t*>(copy);
    alignas(64) uint8_t part[4096];
    while (size) {
        // Every part but the first starts on a cache line.
        const size_t bytes = std::min(sizeof(part) - (reinterpret_cast<uintptr_t>(in) & 63), size);
        copy_mapped(part, in, bytes);
        if (std::memcmp(part, expected, bytes)) return false;
        in += bytes;
        expected += bytes;
        size -= bytes;
    }
    return true;
}

} // namespace axrb::texture
