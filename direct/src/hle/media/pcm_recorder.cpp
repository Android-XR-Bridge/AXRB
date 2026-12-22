#include "pcm_recorder.h"

#include "pcm_track.h"

#include "../../audio.h"

#include <algorithm>
#include <cstring>

namespace axrb::hle {

namespace {
int stream_format(int encoding) {
    switch (encoding) {
        case PcmTrack::k16: case PcmTrack::k8: return 1;
        case PcmTrack::kFloat: return 2;
        case PcmTrack::k24: return 3;
        case PcmTrack::k32: return 4;
        default: return 0;
    }
}
}  // namespace

PcmRecorder::PcmRecorder(int rate, int channels, int encoding)
    : bytes_(encoding == PcmTrack::k8), frame_bytes_(static_cast<size_t>(channels) * (bytes_ ? 2 : PcmTrack::sample_bytes(encoding))) {
    int32_t given = 0, burst = 0, capacity = 0;
    if (stream_format(encoding) && channels > 0) stream_ = audio_open(rate, channels, stream_format(encoding), &given, &burst, &capacity, true);
}

PcmRecorder::~PcmRecorder() {
    if (valid()) audio_close(stream_);
}

void PcmRecorder::start() {
    if (!recording_.exchange(true)) audio_start(stream_);
}

void PcmRecorder::stop() {
    if (recording_.exchange(false)) audio_stop(stream_);
}

size_t PcmRecorder::read(uint8_t* out, size_t size, bool blocking) {
    const size_t frame = bytes_ ? frame_bytes_ / 2 : frame_bytes_;
    size_t done = 0;
    std::vector<int16_t> wide;
    while (done + frame <= size) {
        const int32_t waiting = audio_wait(stream_, blocking && recording_ ? 20'000'000 : 0);
        if (waiting < 0) break;
        const auto frames = static_cast<int32_t>(std::min<size_t>((size - done) / frame, static_cast<size_t>(waiting)));
        if (frames > 0 && bytes_) {
            wide.resize(frames * frame);
            audio_read(stream_, wide.data(), frames);
            for (const int16_t s : wide) out[done++] = static_cast<uint8_t>((s >> 8) + 128);
        } else if (frames > 0) {
            audio_read(stream_, out + done, frames);
            done += frames * frame;
        } else if (!blocking || !recording_) {
            break;
        }
    }
    return done;
}

int64_t PcmRecorder::position(int64_t* time_ns) {
    int64_t frames = 0;
    audio_position(stream_, &frames, time_ns);
    return frames;
}

}  // namespace axrb::hle
