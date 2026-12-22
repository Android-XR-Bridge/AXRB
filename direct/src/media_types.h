#pragma once
// What the media engine and its users exchange (media_engine.h).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace axrb::media {

struct TrackInfo {
    char mime[64];
    int64_t duration_us;
    int32_t width, height, sample_rate, channels, max_input_size, frame_rate, bit_rate, is_adts;
    int32_t csd_count, rotation;
};
struct SampleInfo {
    int64_t time_us;
    int32_t track, flags, size, reserved;
};
struct CodecConfig {
    int32_t width, height, sample_rate, channels, is_adts, reserved;
    uint64_t csd[2];
    int32_t csd_size[2];
};
struct OutputInfo {
    int64_t time_us;
    uint64_t sequence;
    int32_t size, flags;
};
struct OutputFormat {
    char mime[64];
    int32_t width, height, stride, slice_height, color_format;
    int32_t crop_left, crop_top, crop_right, crop_bottom;
    int32_t sample_rate, channels, pcm_encoding;
};
// media_status_t values and buffer flags of the NDK.
constexpr int64_t kErrorIo = -10007, kErrorUnknown = -10000, kErrorMalformed = -10001, kErrorUnsupported = -10002,
                  kErrorInvalidOperation = -10005;
constexpr int32_t kFlagCodecConfig = 2, kFlagEndOfStream = 4;
constexpr int32_t kColorYuv420SemiPlanar = 21;


// Where a media file's bytes come from when it is none of the PC's files.
// Read from the engine's threads, one at a time.
class ByteSource {
public:
    virtual ~ByteSource() = default;
    // Up to `size` bytes from `at`: how many, less only at the end, or < 0.
    virtual int64_t read(uint64_t at, void* to, uint64_t size) = 0;
    virtual uint64_t size() const = 0;  // more than there is when it is not known
};

inline void copy_string(char (&out)[64], const std::string& value) {
    std::memset(out, 0, sizeof out);
    std::memcpy(out, value.data(), std::min(value.size(), sizeof out - 1));
}

}  // namespace axrb::media
