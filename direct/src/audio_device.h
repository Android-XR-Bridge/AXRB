#pragma once
// The PC's sound device under audio.cpp: WASAPI (audio_windows.cpp), CoreAudio
// (audio_macos.cpp). One object per stream, on the default device; the system
// converts format and rate, so the app's samples are copied as they are.

#include <cstdint>
#include <memory>
#include <vector>

namespace axrb {

struct AudioRequest {
    int32_t rate = 0;      // 0: the device's
    int32_t channels = 0;  // 1..8
    int32_t format = 0;    // audio.h
    bool input = false;
};

// AAudio's errors.
constexpr int32_t kAudioUnavailable = -889, kAudioInvalidFormat = -883, kAudioInvalidHandle = -892, kAudioDisconnected = -899;

class AudioDevice {
public:
    virtual ~AudioDevice() = default;
    int32_t rate = 0, burst = 0, capacity = 0, frame_bytes = 0;

    virtual bool start() = 0;
    virtual void stop() = 0;   // keeps what waits; a waiting thread returns
    virtual void flush() = 0;  // stopped: drops it, position 0
    // Until the device took a burst (or recorded one), stop() or the time is up.
    virtual void wait(uint32_t milliseconds) = 0;
    // Output: frames there is room for, or an error; `frames` that fit, from guest memory.
    virtual int32_t room() = 0;
    virtual bool write(uint64_t samples, int32_t frames) = 0;
    // Input: appends what was recorded since the last call.
    virtual void read(std::vector<uint8_t>& recorded) = 0;
    // The frame that is heard at a time (os::ticks_now's clock in nanoseconds).
    virtual bool position(int64_t* frames, int64_t* time_ns) = 0;
};

// Null with `error` 0: there is no such device, or it is not for us to use,
// and the stream is to be silent; otherwise the error of the app's call.
std::unique_ptr<AudioDevice> audio_device_open(const AudioRequest& request, int32_t* error);

}  // namespace axrb
