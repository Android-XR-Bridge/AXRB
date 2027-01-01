#pragma once
// android.media.AudioRecord: the microphone through audio.h, in the app's
// encoding.

#include <atomic>
#include <cstdint>
#include <vector>

namespace axrb::hle {

class PcmRecorder {
public:
    PcmRecorder(int rate, int channels, int encoding);  // AudioFormat.ENCODING_*, as PcmTrack's
    ~PcmRecorder();
    bool valid() const { return stream_ > 0; }

    void start();
    void stop();  // ends a blocked read
    // Bytes read. A blocking read returns early when recording stops.
    size_t read(uint8_t* out, size_t size, bool blocking);
    // Frames recorded, and when the last was (CLOCK_MONOTONIC).
    int64_t position(int64_t* time_ns);

private:
    const bool bytes_;  // 8-bit samples, which are 16-bit ones on the way here
    const size_t frame_bytes_;  // of the stream
    int64_t stream_ = 0;
    std::atomic<bool> recording_{false};
};

}  // namespace axrb::hle
