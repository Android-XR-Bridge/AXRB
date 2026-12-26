#pragma once
// A decoded or drawn picture and its conversion to 8-bit RGBA. Pure: no
// codecs. Large pictures are converted by several threads.

#ifdef _WIN32
#include <emmintrin.h>
#include <ppl.h>
#elif defined(__APPLE__)
#include <dispatch/dispatch.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace axrb::media {

struct Picture;
// Where a picture's pixels are when Picture::bytes does not have them.
class PictureMemory {
public:
    virtual ~PictureMemory() = default;
    // Fills `out.bytes`, which has its size.
    virtual bool read(Picture& out) const = 0;
};

struct Picture {
    enum class Format { kNv12, kRgba, kBgra };
    Format format = Format::kNv12;
    // The stored size; what is to be shown is the crop rectangle in it.
    uint32_t width = 0, height = 0;
    uint32_t crop_x = 0, crop_y = 0, crop_width = 0, crop_height = 0;
    // Tightly packed: NV12 rows are `width` bytes, RGBA rows 4 * width.
    std::vector<uint8_t> bytes;
    std::shared_ptr<const PictureMemory> gpu;  // the pixels are there, and in `bytes` once somebody needed them
    int matrix = 0;            // 601, 709 or 2020; 0: by the size
    bool full_range = false;
    int64_t time_us = 0;       // the stream's
    int64_t show_at_ns = 0;    // CLOCK_MONOTONIC; 0: at once

    size_t stored_size() const {
        return format == Format::kNv12 ? size_t{width} * height + size_t{(width + 1) / 2} * 2 * ((height + 1) / 2) : size_t{width} * height * 4;
    }
    bool valid() const {
        return crop_width && crop_height && crop_x + crop_width <= width && crop_y + crop_height <= height && bytes.size() >= stored_size();
    }
};
using PicturePtr = std::shared_ptr<const Picture>;

// The picture with its pixels in `bytes`; null when they are lost.
inline PicturePtr picture_in_memory(PicturePtr p) {
    if (!p || !p->gpu || !p->bytes.empty()) return p;
    auto copy = std::make_shared<Picture>(*p);
    copy->bytes.resize(copy->stored_size());
    return copy->gpu->read(*copy) ? copy : nullptr;
}

// Objects that are used again, with the memory they have, once nobody holds
// them: new memory for each picture of a video costs more than filling it.
template <class T>
class Pool : public std::enable_shared_from_this<Pool<T>> {
public:
    explicit Pool(size_t kept) : kept_(kept) {}  // how many wait for their next use
    // A new one, or one as it was left.
    std::shared_ptr<T> take() {
        std::unique_ptr<T> object;
        {
            std::lock_guard<std::mutex> held(lock_);
            if (!free_.empty()) object = std::move(free_.back()), free_.pop_back();
        }
        if (!object) object = std::make_unique<T>();
        return {object.release(), [pool = this->shared_from_this()](T* done) { pool->give_back(std::unique_ptr<T>(done)); }};
    }

private:
    void give_back(std::unique_ptr<T> object) {
        std::lock_guard<std::mutex> held(lock_);
        if (free_.size() < kept_) free_.push_back(std::move(object));
    }

    const size_t kept_;
    std::mutex lock_;
    std::vector<std::unique_ptr<T>> free_;
};

// Y'CbCr to R'G'B' in units of 1/8192.
struct YuvMatrix {
    int16_t y, rv, gu, gv, bu;
    int16_t offset;
};
inline YuvMatrix yuv_matrix(const Picture& p) {
    const int matrix = p.matrix ? p.matrix : p.crop_height >= 720 ? 709 : 601;
    const double kr = matrix == 709 ? 0.2126 : matrix == 2020 ? 0.2627 : 0.299, kb = matrix == 709 ? 0.0722 : matrix == 2020 ? 0.0593 : 0.114;
    const double kg = 1 - kr - kb, ys = p.full_range ? 1.0 : 255.0 / 219.0, cs = p.full_range ? 1.0 : 255.0 / 224.0;
    const auto fixed = [](double v) { return static_cast<int16_t>(v * 8192 + 0.5); };
    return {fixed(ys), fixed(2 * (1 - kr) * cs), fixed(2 * (1 - kb) * kb / kg * cs), fixed(2 * (1 - kr) * kr / kg * cs), fixed(2 * (1 - kb) * cs),
            static_cast<int16_t>(p.full_range ? 0 : 16)};
}

// One row; `chroma` starts at the pair of the first pixel, which is even.
#ifndef _WIN32
inline void nv12_row(const uint8_t* luma, const uint8_t* chroma, uint8_t* out, uint32_t n, const YuvMatrix& m, bool bgra) {
    // The arithmetic of the SSE2 version below, for the compiler to make vectors of.
    const auto byte = [](int sum) { return static_cast<uint8_t>(std::clamp((sum + 8) >> 4, 0, 255)); };
    const int red = bgra ? 2 : 0, blue = 2 - red;
    for (uint32_t x = 0; x < n; ++x) {
        const int y = ((luma[x] - m.offset) * 128 * m.y) >> 16;
        const int u = (chroma[x & ~1u] - 128) * 128, v = (chroma[(x & ~1u) + 1] - 128) * 128;
        uint8_t* const pixel = out + size_t{x} * 4;
        pixel[red] = byte(y + ((v * m.rv) >> 16));
        pixel[1] = byte(y - ((u * m.gu) >> 16) - ((v * m.gv) >> 16));
        pixel[blue] = byte(y + ((u * m.bu) >> 16));
        pixel[3] = 255;
    }
}
#else
inline void nv12_row(const uint8_t* luma, const uint8_t* chroma, uint8_t* out, uint32_t n, const YuvMatrix& m, bool bgra) {
    const __m128i zero = _mm_setzero_si128(), offset = _mm_set1_epi16(m.offset), middle = _mm_set1_epi16(128), round = _mm_set1_epi16(8);
    const __m128i ky = _mm_set1_epi16(m.y), krv = _mm_set1_epi16(m.rv), kgu = _mm_set1_epi16(m.gu), kgv = _mm_set1_epi16(m.gv), kbu = _mm_set1_epi16(m.bu);
    const __m128i alpha = _mm_set1_epi8(-1);
    alignas(16) uint8_t y8[16], c8[16], rgba[32];
    for (uint32_t x = 0; x < n; x += 8) {
        __m128i yy, cc;
        const uint32_t left = n - x;
        if (left >= 8) {
            yy = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(luma + x));
            cc = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(chroma + x));
        } else {
            std::memset(y8, 0, sizeof y8);
            std::memset(c8, 128, sizeof c8);
            std::memcpy(y8, luma + x, left);
            std::memcpy(c8, chroma + x, (left + 1) & ~1u);
            yy = _mm_load_si128(reinterpret_cast<const __m128i*>(y8));
            cc = _mm_load_si128(reinterpret_cast<const __m128i*>(c8));
        }
        // 7 fraction bits in, 1/8 scale of the coefficient: 4 fraction bits out.
        const __m128i y = _mm_mulhi_epi16(_mm_slli_epi16(_mm_sub_epi16(_mm_unpacklo_epi8(yy, zero), offset), 7), ky);
        const __m128i c = _mm_slli_epi16(_mm_sub_epi16(_mm_unpacklo_epi8(cc, zero), middle), 7);  // u0 v0 u1 v1 ...
        const __m128i u = _mm_shufflehi_epi16(_mm_shufflelo_epi16(c, _MM_SHUFFLE(2, 2, 0, 0)), _MM_SHUFFLE(2, 2, 0, 0));
        const __m128i v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(c, _MM_SHUFFLE(3, 3, 1, 1)), _MM_SHUFFLE(3, 3, 1, 1));
        const auto finish = [&](__m128i sum) { return _mm_srai_epi16(_mm_adds_epi16(sum, round), 4); };
        const __m128i r = finish(_mm_adds_epi16(y, _mm_mulhi_epi16(v, krv)));
        const __m128i g = finish(_mm_subs_epi16(_mm_subs_epi16(y, _mm_mulhi_epi16(u, kgu)), _mm_mulhi_epi16(v, kgv)));
        const __m128i b = finish(_mm_adds_epi16(y, _mm_mulhi_epi16(u, kbu)));
        const __m128i r8 = _mm_packus_epi16(r, r), g8 = _mm_packus_epi16(g, g), b8 = _mm_packus_epi16(b, b);
        const __m128i first = _mm_unpacklo_epi8(bgra ? b8 : r8, g8), second = _mm_unpacklo_epi8(bgra ? r8 : b8, alpha);
        const __m128i low = _mm_unpacklo_epi16(first, second), high = _mm_unpackhi_epi16(first, second);
        if (left >= 8) {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x * 4), low);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x * 4 + 16), high);
        } else {
            _mm_store_si128(reinterpret_cast<__m128i*>(rgba), low);
            _mm_store_si128(reinterpret_cast<__m128i*>(rgba + 16), high);
            std::memcpy(out + x * 4, rgba, size_t{left} * 4);
        }
    }
}
#endif

// Calls f(0) .. f(count - 1), on several threads where the system has a pool.
template <class F>
void for_each_part(uint32_t count, const F& f) {
#if defined(_WIN32)
    concurrency::parallel_for(0u, count, f);
#elif defined(__APPLE__)
    dispatch_apply_f(count, DISPATCH_APPLY_AUTO, const_cast<F*>(&f), [](void* self, size_t i) { (*static_cast<const F*>(self))(static_cast<uint32_t>(i)); });
#else
    for (uint32_t i = 0; i < count; ++i) f(i);
#endif
}

// The shown part of `p` as crop_width x crop_height pixels of R, G, B, A bytes
// (B, G, R, A with `bgra`), rows `stride` bytes apart. `whole`: all that is stored.
inline void picture_to_rgba(const Picture& p, uint8_t* out, size_t stride, bool bgra = false, bool whole = false) {
    if (!p.valid()) return;
    const uint32_t left = whole ? 0 : p.crop_x, top = whole ? 0 : p.crop_y, width = whole ? p.width : p.crop_width, height = whole ? p.height : p.crop_height;
    const YuvMatrix m = yuv_matrix(p);
    const auto rows = [&](uint32_t from, uint32_t to) {
        for (uint32_t y = from; y < to; ++y) {
            uint8_t* line = out + stride * y;
            const uint32_t sy = y + top;
            if (p.format == Picture::Format::kNv12) {
                const uint32_t x = left & ~1u;  // chroma is shared by pairs
                const uint8_t* chroma = p.bytes.data() + size_t{p.width} * p.height + size_t{(p.width + 1) / 2} * 2 * (sy / 2) + x;
                nv12_row(p.bytes.data() + size_t{p.width} * sy + x, chroma, line, width, m, bgra);
            } else {
                const uint8_t* in = p.bytes.data() + (size_t{p.width} * sy + left) * 4;
                if (bgra == (p.format == Picture::Format::kBgra)) {
                    std::memcpy(line, in, size_t{width} * 4);
                } else {
                    for (uint32_t x = 0; x < width; ++x) {
                        uint32_t v;
                        std::memcpy(&v, in + size_t{x} * 4, 4);
                        v = (v & 0xff00ff00u) | (v >> 16 & 0xff) | (v & 0xff) << 16;
                        std::memcpy(line + size_t{x} * 4, &v, 4);
                    }
                }
            }
        }
    };
    constexpr uint32_t kRows = 64;
    if (uint64_t{width} * height < 640 * 480) return rows(0, height);
    for_each_part((height + kRows - 1) / kRows, [&](uint32_t i) { rows(i * kRows, std::min(height, (i + 1) * kRows)); });
}

}  // namespace axrb::media
