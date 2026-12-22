#pragma once
// android.media.AudioTrack: a buffer the app fills and a thread that plays it
// through audio.h, with volume, playback rate and a position that counts the
// app's frames.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace axrb::hle {

class PcmTrack {
public:
    // AudioFormat.ENCODING_*.
    enum Encoding { k16 = 2, k8 = 3, kFloat = 4, k24 = 21, k32 = 22 };
    static int sample_bytes(int encoding);

    // `fixed`: AudioTrack.MODE_STATIC, one buffer played from its start.
    PcmTrack(int rate, int channels, int encoding, size_t buffer_bytes, bool fixed);
    ~PcmTrack();
    bool valid() const { return stream_ > 0; }

    // Bytes taken. A blocking write returns early when the track is paused,
    // stopped, flushed or released.
    size_t write(const uint8_t* data, size_t size, bool blocking);
    void play();
    void pause();
    void stop();   // what was written still plays
    void flush();  // of a paused or stopped track
    void set_volume(float left, float right);
    void set_rate(double ratio);  // 1: the rate it was made with
    void set_loop(int64_t start, int64_t end, int count);  // frames; static tracks
    bool set_position(int64_t frame);  // static tracks
    // Frames of the app's that were heard, and when (CLOCK_MONOTONIC).
    int64_t position(int64_t* time_ns = nullptr);
    size_t buffer_frames() const { return capacity_ / frame_bytes_; }

private:
    void pump();
    size_t take(std::vector<float>& out, size_t frames);  // lock_ held

    const int rate_, channels_, encoding_;
    const size_t frame_bytes_;
    const size_t capacity_;
    const bool fixed_;
    int64_t stream_ = 0;
    std::thread thread_;

    std::mutex lock_;  // everything below
    std::condition_variable changed_;
    enum class State { kStopped, kPlaying, kPaused, kDraining } state_ = State::kStopped;
    bool quit_ = false;
    uint32_t interruptions_ = 0;  // ends blocking writes
    std::vector<uint8_t> ring_;
    size_t read_ = 0, filled_ = 0;
    size_t static_size_ = 0;
    int64_t static_at_ = 0, loop_start_ = 0, loop_end_ = 0;
    int loops_ = 0;
    float left_ = 1, right_ = 1;
    double ratio_ = 1, phase_ = 0;
    std::vector<float> last_;      // resampling: the frame before the next one
    int64_t base_ = 0;             // app frames before the stream's position 0
    int64_t taken_ = 0, sent_ = 0; // app frames taken, device frames sent since then
};

}  // namespace axrb::hle
