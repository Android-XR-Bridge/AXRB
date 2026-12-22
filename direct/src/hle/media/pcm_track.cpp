#include "pcm_track.h"

#include "../../audio.h"
#include "../../kernel.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace axrb::hle {

int PcmTrack::sample_bytes(int encoding) {
    switch (encoding) {
        case k8: return 1;
        case k16: return 2;
        case k24: return 3;
        case kFloat:
        case k32: return 4;
        default: return 0;
    }
}

PcmTrack::PcmTrack(int rate, int channels, int encoding, size_t buffer_bytes, bool fixed)
    : rate_(rate), channels_(channels), encoding_(encoding), frame_bytes_(static_cast<size_t>(sample_bytes(encoding)) * channels),
      capacity_(std::max<size_t>(buffer_bytes / frame_bytes_, 1) * frame_bytes_), fixed_(fixed), ring_(capacity_), last_(channels) {
    int32_t real_rate = 0, burst = 0, room = 0;
    stream_ = audio_open(rate, channels, 2, &real_rate, &burst, &room);
    if (stream_ > 0) thread_ = std::thread([this] { pump(); });
}

PcmTrack::~PcmTrack() {
    {
        std::lock_guard<std::mutex> held(lock_);
        quit_ = true;
        ++interruptions_;
        changed_.notify_all();
    }
    if (thread_.joinable()) thread_.join();
    if (stream_ > 0) {
        audio_stop(stream_);
        audio_close(stream_);
    }
}

size_t PcmTrack::write(const uint8_t* data, size_t size, bool blocking) {
    std::unique_lock<std::mutex> held(lock_);
    size -= size % frame_bytes_;
    if (fixed_) {
        const size_t n = std::min(size, capacity_);
        std::memcpy(ring_.data(), data, n);
        static_size_ = n;
        static_at_ = 0;
        return n;
    }
    const uint32_t interruptions = interruptions_;
    size_t done = 0;
    while (done < size) {
        size_t room = capacity_ - filled_;
        if (!room) {
            // A track that does not play yet never empties: Android's blocks
            // there too, but a write for a paused track returns.
            if (!blocking || state_ == State::kPaused || interruptions != interruptions_ || quit_) break;
            changed_.wait(held);
            if (interruptions != interruptions_) break;
            continue;
        }
        const size_t at = (read_ + filled_) % capacity_;
        const size_t n = std::min({room, size - done, capacity_ - at});
        std::memcpy(ring_.data() + at, data + done, n);
        filled_ += n;
        done += n;
        changed_.notify_all();
    }
    return done;
}

void PcmTrack::play() {
    std::lock_guard<std::mutex> held(lock_);
    if (state_ == State::kPlaying) return;
    if (state_ == State::kStopped || state_ == State::kDraining) {
        if (state_ == State::kStopped) {
            base_ = taken_ = sent_ = 0;
            phase_ = 0;
        }
        if (fixed_) static_at_ = 0;
    }
    state_ = State::kPlaying;
    audio_start(stream_);
    changed_.notify_all();
}

void PcmTrack::pause() {
    std::lock_guard<std::mutex> held(lock_);
    if (state_ != State::kPlaying && state_ != State::kDraining) return;
    state_ = State::kPaused;
    ++interruptions_;
    audio_stop(stream_);
    changed_.notify_all();
}

void PcmTrack::stop() {
    std::lock_guard<std::mutex> held(lock_);
    ++interruptions_;
    if (state_ == State::kPlaying) state_ = State::kDraining;
    else if (state_ == State::kPaused) {
        state_ = State::kStopped;
        read_ = filled_ = 0;
        audio_flush(stream_);
    }
    changed_.notify_all();
}

void PcmTrack::flush() {
    std::lock_guard<std::mutex> held(lock_);
    if (state_ == State::kPlaying) return;
    if (state_ == State::kDraining) {
        audio_stop(stream_);
        state_ = State::kStopped;
    }
    ++interruptions_;
    audio_flush(stream_);
    read_ = filled_ = 0;
    base_ = taken_ = sent_ = 0;
    phase_ = 0;
    changed_.notify_all();
}

void PcmTrack::set_volume(float left, float right) {
    std::lock_guard<std::mutex> held(lock_);
    left_ = std::clamp(left, 0.0f, 1.0f);
    right_ = std::clamp(right, 0.0f, 1.0f);
}

void PcmTrack::set_rate(double ratio) {
    std::lock_guard<std::mutex> held(lock_);
    if (ratio > 0.01 && ratio < 100) ratio_ = ratio;
}

void PcmTrack::set_loop(int64_t start, int64_t end, int count) {
    std::lock_guard<std::mutex> held(lock_);
    loop_start_ = start;
    loop_end_ = end;
    loops_ = count;
}

bool PcmTrack::set_position(int64_t frame) {
    std::lock_guard<std::mutex> held(lock_);
    if (!fixed_ || state_ == State::kPlaying || frame < 0 || static_cast<size_t>(frame) * frame_bytes_ > static_size_) return false;
    static_at_ = frame;
    return true;
}

int64_t PcmTrack::position(int64_t* time_ns) {
    std::lock_guard<std::mutex> held(lock_);
    int64_t frames = 0, at = monotonic_ns();
    if (audio_position(stream_, &frames, &at) < 0) frames = 0;
    if (time_ns) *time_ns = at;
    // The device counts its own frames; more than were sent were silence.
    frames = std::min(frames, sent_);
    return sent_ ? base_ + static_cast<int64_t>(static_cast<double>(frames) / static_cast<double>(sent_) * static_cast<double>(taken_)) : base_;
}

// Up to `frames` of the app's frames as floats.
size_t PcmTrack::take(std::vector<float>& out, size_t frames) {
    size_t done = 0;
    out.resize(frames * channels_);
    while (done < frames) {
        size_t at = 0, n = frames - done;
        if (fixed_) {
            const int64_t end = loops_ && loop_end_ > loop_start_ ? loop_end_ : static_cast<int64_t>(static_size_ / frame_bytes_);
            if (static_at_ >= end) {
                if (!loops_ || loop_end_ <= loop_start_) break;
                if (loops_ > 0) --loops_;
                static_at_ = loop_start_;
                continue;
            }
            n = std::min<size_t>(n, static_cast<size_t>(end - static_at_));
            at = static_cast<size_t>(static_at_) * frame_bytes_;
            static_at_ += static_cast<int64_t>(n);
        } else {
            n = std::min({n, filled_ / frame_bytes_, (capacity_ - read_) / frame_bytes_});
            if (!n) break;
            at = read_;
            read_ = (read_ + n * frame_bytes_) % capacity_;
            filled_ -= n * frame_bytes_;
        }
        const uint8_t* in = ring_.data() + at;
        float* to = out.data() + done * channels_;
        for (size_t i = 0; i < n * channels_; ++i) {
            switch (encoding_) {
                case k8: to[i] = (in[i] - 128) / 128.0f; break;
                case k16: {
                    int16_t v;
                    std::memcpy(&v, in + i * 2, 2);
                    to[i] = v / 32768.0f;
                    break;
                }
                case k24: to[i] = static_cast<float>(static_cast<int32_t>(uint32_t{in[i * 3]} << 8 | uint32_t{in[i * 3 + 1]} << 16 | uint32_t{in[i * 3 + 2]} << 24)) / 2147483648.0f; break;
                case k32: {
                    int32_t v;
                    std::memcpy(&v, in + i * 4, 4);
                    to[i] = static_cast<float>(v) / 2147483648.0f;
                    break;
                }
                default: std::memcpy(to + i, in + i * 4, 4);
            }
        }
        done += n;
    }
    out.resize(done * channels_);
    return done;
}

void PcmTrack::pump() {
    std::vector<float> taken, sent;
    std::unique_lock<std::mutex> held(lock_);
    for (;;) {
        changed_.wait(held, [&] { return quit_ || state_ == State::kPlaying || state_ == State::kDraining; });
        if (quit_) return;
        held.unlock();
        const int32_t room = audio_wait(stream_, 20000000);
        held.lock();
        if (quit_ || (state_ != State::kPlaying && state_ != State::kDraining)) continue;
        const bool waiting = fixed_ ? static_size_ && (loops_ || static_cast<size_t>(static_at_) * frame_bytes_ < static_size_) : filled_ > 0;
        if (!waiting) {
            int64_t heard = 0, at = 0;
            if (state_ == State::kDraining && (audio_position(stream_, &heard, &at) < 0 || heard >= sent_)) {
                audio_stop(stream_);
                audio_flush(stream_);
                state_ = State::kStopped;
                changed_.notify_all();
                continue;
            }
            changed_.wait_for(held, std::chrono::milliseconds(5));
            continue;
        }
        if (room <= 0) {
            if (room < 0) changed_.wait_for(held, std::chrono::milliseconds(20));  // the device is gone
            continue;
        }
        const double ratio = ratio_;
        const size_t want = ratio == 1 ? static_cast<size_t>(room) : std::max<size_t>(1, static_cast<size_t>(room * ratio));
        const size_t got = take(taken, want);
        if (!got) continue;
        if (ratio == 1) {
            sent.assign(taken.begin(), taken.end());
        } else {
            // Linear interpolation between the frames around each output frame.
            sent.clear();
            double at = phase_;
            for (; at < static_cast<double>(got) && sent.size() / channels_ < static_cast<size_t>(room); at += ratio) {
                const auto i = static_cast<size_t>(at);
                const auto part = static_cast<float>(at - static_cast<double>(i));
                for (int c = 0; c < channels_; ++c) {
                    const float before = i ? taken[(i - 1) * channels_ + c] : last_[c];
                    sent.push_back(before + (taken[i * channels_ + c] - before) * part);
                }
            }
            phase_ = std::max(0.0, at - static_cast<double>(got));
        }
        std::copy(taken.end() - channels_, taken.end(), last_.begin());
        if (left_ != 1 || right_ != 1)
            for (size_t i = 0; i < sent.size(); ++i) sent[i] *= channels_ == 2 && i % 2 ? right_ : left_;
        taken_ += static_cast<int64_t>(got);
        const auto frames = static_cast<int32_t>(sent.size() / channels_);
        const int32_t written = audio_write(stream_, sent.data(), frames);
        if (written > 0) sent_ += written;
        changed_.notify_all();
    }
}

}  // namespace axrb::hle
