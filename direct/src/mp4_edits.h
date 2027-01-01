#pragma once
// The edit lists of an MP4 file (ISO/IEC 14496-12, 8.6.6): which time of each
// track's media is its presentation's 0. Encoders with reordered frames start
// video a few frames in; Media Foundation's MP4 source leaves that to its
// caller. Pure: reads through a function.

#include <cstdint>
#include <functional>
#include <vector>

namespace axrb::media {

struct Mp4Track {
    bool video = false, audio = false;
    int64_t start_us = 0;  // to be taken off the track's times
};

// `read(offset, to, size)` returns whether it read all of it.
class Mp4Edits {
public:
    using Read = std::function<bool(uint64_t offset, uint8_t* to, size_t size)>;

    static std::vector<Mp4Track> tracks(const Read& read, uint64_t size) {
        Mp4Edits p(read);
        p.boxes(0, size, 0);
        return std::move(p.tracks_);
    }

private:
    explicit Mp4Edits(const Read& read) : read_(read) {}

    static uint32_t u32(const uint8_t* b) { return uint32_t{b[0]} << 24 | uint32_t{b[1]} << 16 | uint32_t{b[2]} << 8 | b[3]; }
    static uint64_t u64(const uint8_t* b) { return uint64_t{u32(b)} << 32 | u32(b + 4); }
    static constexpr uint32_t type(const char (&t)[5]) {
        return uint32_t(uint8_t(t[0])) << 24 | uint32_t(uint8_t(t[1])) << 16 | uint32_t(uint8_t(t[2])) << 8 | uint8_t(t[3]);
    }

    void boxes(uint64_t at, uint64_t end, int depth) {
        for (int guard = 0; at + 8 <= end && guard < 100000; ++guard) {
            uint8_t head[16];
            if (!read_(at, head, 8)) return;
            uint64_t size = u32(head), start = at + 8;
            if (size == 1) {
                if (!read_(at + 8, head + 8, 8)) return;
                size = u64(head + 8);
                start += 8;
            } else if (size == 0) {
                size = end - at;
            }
            if (size < start - at || size > end - at) return;
            box(u32(head + 4), start, at + size, depth);
            at += size;
        }
    }

    void box(uint32_t name, uint64_t at, uint64_t end, int depth) {
        uint8_t b[40];
        if (name == type("moov") || name == type("mdia") || name == type("edts")) {
            if (depth < 8) boxes(at, end, depth + 1);
        } else if (name == type("trak")) {
            track_ = {};
            timescale_ = 0;
            media_time_ = 0;
            boxes(at, end, depth + 1);
            if (timescale_) track_.start_us = media_time_ * 1000000 / timescale_;
            tracks_.push_back(track_);
        } else if (name == type("mdhd") && end - at >= 24 && read_(at, b, 24)) {
            timescale_ = u32(b + (b[0] == 1 ? 20 : 12));
        } else if (name == type("hdlr") && end - at >= 12 && read_(at, b, 12)) {
            track_.video = u32(b + 8) == type("vide");
            track_.audio = u32(b + 8) == type("soun");
        } else if (name == type("elst") && end - at >= 8 && read_(at, b, 8)) {
            // Version, count, then duration, media time (-1: an empty edit) and rate.
            const bool wide = b[0] == 1;
            const uint64_t entry = wide ? 20 : 12;
            const uint32_t count = u32(b + 4);
            for (uint32_t i = 0; i < count && i < 16 && at + 8 + entry * (i + 1) <= end; ++i) {
                if (!read_(at + 8 + entry * i, b, static_cast<size_t>(entry))) return;
                const int64_t time = wide ? static_cast<int64_t>(u64(b + 8)) : static_cast<int32_t>(u32(b + 4));
                if (time < 0) continue;
                media_time_ = time;
                return;
            }
        }
    }

    const Read& read_;
    std::vector<Mp4Track> tracks_;
    Mp4Track track_;
    int64_t timescale_ = 0, media_time_ = 0;
};

}  // namespace axrb::media
