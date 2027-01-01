// The PC's sound on macOS (audio_device.h): the default output's AudioUnit,
// which follows the user's choice of device and converts format and rate, and
// an AudioQueue for recording. macOS asks the user before an app may record;
// until then, and after a no, the recording is silence.

#include "audio_device.h"

#include "kernel.h"
#include "log.h"
#include "memory.h"
#include "platform/os.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreAudio/HostTime.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace axrb {

namespace {

AudioStreamBasicDescription description(int32_t rate, int32_t channels, int32_t format) {
    static constexpr uint32_t bytes[] = {0, 2, 4, 3, 4};
    AudioStreamBasicDescription d{};
    d.mSampleRate = rate;
    d.mFormatID = kAudioFormatLinearPCM;
    d.mFormatFlags = (format == 2 ? kAudioFormatFlagIsFloat : kAudioFormatFlagIsSignedInteger) | kAudioFormatFlagIsPacked;
    d.mChannelsPerFrame = static_cast<UInt32>(channels);
    d.mBitsPerChannel = bytes[format] * 8;
    d.mFramesPerPacket = 1;
    d.mBytesPerFrame = d.mBytesPerPacket = bytes[format] * d.mChannelsPerFrame;
    return d;
}

template <class T>
bool device_property(AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope, T* out) {
    const AudioObjectPropertyAddress address{selector, scope, 0};  // the main element
    UInt32 size = sizeof *out;
    return AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, out) == noErr;
}

AudioObjectID default_device(bool input) {
    AudioObjectID device = kAudioObjectUnknown;
    device_property(kAudioObjectSystemObject, input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice,
                    kAudioObjectPropertyScopeGlobal, &device);
    return device;
}

// Samples wait in a ring that the app fills and CoreAudio's thread, which
// must not block, empties. The counters only grow.
class OutputDevice final : public AudioDevice {
public:
    ~OutputDevice() override {
        if (unit_) {
            AudioOutputUnitStop(unit_);
            AudioUnitUninitialize(unit_);
            AudioComponentInstanceDispose(unit_);
        }
        os::event_close(taken_);
    }

    bool open(const AudioRequest& request, AudioObjectID device) {
        Float64 device_rate = 48000;
        device_property(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, &device_rate);
        UInt32 device_burst = 512;
        device_property(device, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, &device_burst);
        rate = request.rate > 0 ? request.rate : static_cast<int32_t>(device_rate);
        AudioComponentDescription wanted{};
        wanted.componentType = kAudioUnitType_Output;
        wanted.componentSubType = kAudioUnitSubType_DefaultOutput;
        wanted.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &wanted);
        if (!component || AudioComponentInstanceNew(component, &unit_) != noErr) return false;
        const AudioStreamBasicDescription format = description(rate, request.channels, request.format);
        OSStatus status = AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format, sizeof format);
        const AURenderCallbackStruct callback{&OutputDevice::render, this};
        if (status == noErr) status = AudioUnitSetProperty(unit_, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof callback);
        frame_bytes = static_cast<int32_t>(format.mBytesPerFrame);
        burst = std::max(64, static_cast<int32_t>(device_burst * static_cast<double>(rate) / device_rate + 0.5));
        capacity = std::max(burst * 4, rate / 25);  // 40 ms
        ring_.resize(static_cast<size_t>(capacity) * frame_bytes);
        if (status == noErr) status = AudioUnitInitialize(unit_);
        if (status != noErr) LOGW("audio", "no output of %d Hz, %d channels, format %d (%d)", rate, request.channels, request.format, static_cast<int>(status));
        return status == noErr;
    }

    bool start() override { return AudioOutputUnitStart(unit_) == noErr; }
    void stop() override {
        AudioOutputUnitStop(unit_);  // returns after the last callback
        os::event_set(taken_);
    }
    void flush() override {
        read_.store(0, std::memory_order_relaxed);
        written_.store(0, std::memory_order_relaxed);
        heard_frames_.store(0, std::memory_order_relaxed);
        heard_at_.store(0, std::memory_order_release);
    }
    void wait(uint32_t milliseconds) override { os::event_wait(taken_, static_cast<int64_t>(milliseconds) * 1000000); }
    int32_t room() override {
        return capacity - static_cast<int32_t>(written_.load(std::memory_order_relaxed) - read_.load(std::memory_order_acquire));
    }
    bool write(uint64_t samples, int32_t frames) override {
        const int64_t at = written_.load(std::memory_order_relaxed);
        const auto first = static_cast<int32_t>(at % capacity), before_end = std::min(frames, capacity - first);
        guest_read(samples, ring_.data() + static_cast<size_t>(first) * frame_bytes, static_cast<size_t>(before_end) * frame_bytes);
        guest_read(samples + static_cast<uint64_t>(before_end) * static_cast<uint64_t>(frame_bytes), ring_.data(),
                   static_cast<size_t>(frames - before_end) * frame_bytes);
        written_.store(at + frames, std::memory_order_release);
        return true;
    }
    void read(std::vector<uint8_t>&) override {}
    bool position(int64_t* frames, int64_t* time_ns) override {
        const int64_t at = heard_at_.load(std::memory_order_acquire);
        *frames = heard_frames_.load(std::memory_order_relaxed);
        *time_ns = at ? at : monotonic_ns();
        return true;
    }

private:
    static OSStatus render(void* self, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* time, UInt32, UInt32 frames, AudioBufferList* out) {
        static_cast<OutputDevice*>(self)->render(flags, *time, frames, out->mBuffers[0]);
        return noErr;
    }
    void render(AudioUnitRenderActionFlags* flags, const AudioTimeStamp& time, UInt32 frames, AudioBuffer& out) {
        const int64_t at = read_.load(std::memory_order_relaxed);
        const auto waiting = static_cast<int32_t>(written_.load(std::memory_order_acquire) - at);
        const int32_t count = std::min(waiting, static_cast<int32_t>(frames));
        auto* const to = static_cast<uint8_t*>(out.mData);
        const auto first = static_cast<int32_t>(at % capacity), before_end = std::min(count, capacity - first);
        std::memcpy(to, ring_.data() + static_cast<size_t>(first) * frame_bytes, static_cast<size_t>(before_end) * frame_bytes);
        std::memcpy(to + static_cast<size_t>(before_end) * frame_bytes, ring_.data(), static_cast<size_t>(count - before_end) * frame_bytes);
        std::memset(to + static_cast<size_t>(count) * frame_bytes, 0, (static_cast<size_t>(frames) - static_cast<size_t>(count)) * frame_bytes);
        if (!count) *flags |= kAudioUnitRenderAction_OutputIsSilence;
        // The time stamp is when the first of these frames is heard.
        if (count && (time.mFlags & kAudioTimeStampHostTimeValid)) {
            heard_frames_.store(at, std::memory_order_relaxed);
            heard_at_.store(static_cast<int64_t>(AudioConvertHostTimeToNanos(time.mHostTime)), std::memory_order_release);
        }
        read_.store(at + count, std::memory_order_release);
        os::event_set(taken_);
    }

    AudioUnit unit_ = nullptr;
    std::vector<uint8_t> ring_;
    std::atomic<int64_t> written_{0}, read_{0}, heard_frames_{0}, heard_at_{0};
    const os::Event taken_ = os::event_create();
};

class InputDevice final : public AudioDevice {
public:
    ~InputDevice() override {
        if (queue_) AudioQueueDispose(queue_, true);
        os::event_close(came_);
    }

    bool open(const AudioRequest& request) {
        rate = request.rate > 0 ? request.rate : 48000;
        const AudioStreamBasicDescription format = description(rate, request.channels, request.format);
        frame_bytes = static_cast<int32_t>(format.mBytesPerFrame);
        burst = std::max(64, rate / 100);
        capacity = rate / 2;
        // Its callbacks come on a thread of the queue's own.
        OSStatus status = AudioQueueNewInput(&format, &InputDevice::recorded, this, nullptr, nullptr, 0, &queue_);
        for (int i = 0; status == noErr && i < 4; ++i) {
            AudioQueueBufferRef buffer = nullptr;
            status = AudioQueueAllocateBuffer(queue_, static_cast<UInt32>(burst * frame_bytes), &buffer);
            if (status == noErr) status = AudioQueueEnqueueBuffer(queue_, buffer, 0, nullptr);
        }
        if (status != noErr) LOGW("audio", "no input of %d Hz, %d channels, format %d (%d)", rate, request.channels, request.format, static_cast<int>(status));
        return status == noErr;
    }

    bool start() override { return AudioQueueStart(queue_, nullptr) == noErr; }
    void stop() override {
        AudioQueuePause(queue_);
        os::event_set(came_);
    }
    void flush() override {
        std::lock_guard<std::mutex> held(lock_);
        bytes_.clear();
    }
    void wait(uint32_t milliseconds) override { os::event_wait(came_, static_cast<int64_t>(milliseconds) * 1000000); }
    int32_t room() override { return 0; }
    bool write(uint64_t, int32_t) override { return false; }
    void read(std::vector<uint8_t>& out) override {
        std::lock_guard<std::mutex> held(lock_);
        out.insert(out.end(), bytes_.begin(), bytes_.end());
        bytes_.clear();
    }
    bool position(int64_t*, int64_t*) override { return false; }  // audio.cpp counts what was read

private:
    static void recorded(void* self, AudioQueueRef queue, AudioQueueBufferRef buffer, const AudioTimeStamp*, UInt32, const AudioStreamPacketDescription*) {
        auto* const d = static_cast<InputDevice*>(self);
        {
            std::lock_guard<std::mutex> held(d->lock_);
            // Half a second for an app that reads once in a while.
            const size_t limit = static_cast<size_t>(d->capacity) * d->frame_bytes;
            const auto* bytes = static_cast<const uint8_t*>(buffer->mAudioData);
            d->bytes_.insert(d->bytes_.end(), bytes, bytes + buffer->mAudioDataByteSize);
            if (d->bytes_.size() > limit) d->bytes_.erase(d->bytes_.begin(), d->bytes_.end() - static_cast<ptrdiff_t>(limit));
        }
        os::event_set(d->came_);
        AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);  // fails once the queue is disposed of
    }

    AudioQueueRef queue_ = nullptr;
    std::mutex lock_;
    std::vector<uint8_t> bytes_;
    const os::Event came_ = os::event_create();
};

}  // namespace

std::unique_ptr<AudioDevice> audio_device_open(const AudioRequest& request, int32_t* error) {
    *error = 0;
    if (request.format < 1 || request.format > 4) {
        *error = kAudioInvalidFormat;
        return nullptr;
    }
    const AudioObjectID device = default_device(request.input);
    if (device == kAudioObjectUnknown) {
        LOGW("audio", "no default %s device", request.input ? "input" : "output");
        return nullptr;
    }
    if (request.input) {
        auto input = std::make_unique<InputDevice>();
        if (input->open(request)) return input;
        return nullptr;
    }
    auto output = std::make_unique<OutputDevice>();
    if (output->open(request, device)) return output;
    *error = kAudioInvalidFormat;
    return nullptr;
}

}  // namespace axrb
