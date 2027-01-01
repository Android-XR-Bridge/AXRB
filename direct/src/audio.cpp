// Host audio output for the guest's libaaudio.so (direct/guest/proxy/libaaudio.c):
// one stream on the PC's default output device (audio_device.h) per AAudio
// stream. Without a device a stream is silent: it takes the samples at the rate
// a device would and drops them. Input streams record from the default input
// device the same way.

#include "audio.h"

#include "audio_device.h"

#include "cpu.h"
#include "kernel.h"
#include "log.h"
#include "memory.h"
#include "platform/os.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace axrb {

namespace {

struct Stream {
    std::unique_ptr<AudioDevice> device;  // null: silent
    int32_t capacity = 0;
    int32_t frame_bytes = 0;
    int32_t rate = 0;
    int32_t burst = 0;
    bool started = false;
    std::mutex lock;
    // A silent stream: frames taken, and played before the last start.
    int64_t written = 0, played = 0, started_at = 0;
    // Input: what was recorded and not read yet, and frames read.
    bool input = false;
    int32_t channels = 0, format = 0;
    std::vector<uint8_t> recorded;
    int64_t read = 0;

    int64_t silent_position() const {
        if (!started) return played;
        if (input) return played + (monotonic_ns() - started_at) / 1000 * rate / 1000000;
        return std::min(written, played + (monotonic_ns() - started_at) / 1000 * rate / 1000000);
    }
};

AudioOutput g_output = AudioOutput::kDevice;

std::mutex g_streams_lock;
std::unordered_map<int64_t, std::shared_ptr<Stream>> g_streams;
int64_t g_next_handle = 1;

std::shared_ptr<Stream> stream_of(int64_t handle) {
    std::lock_guard<std::mutex> held(g_streams_lock);
    auto it = g_streams.find(handle);
    return it == g_streams.end() ? nullptr : it->second;
}

int64_t add_stream(std::shared_ptr<Stream> s) {
    std::lock_guard<std::mutex> held(g_streams_lock);
    const int64_t handle = g_next_handle++;
    g_streams[handle] = std::move(s);
    return handle;
}

int64_t open_silent_stream(int32_t rate, int32_t channels, int32_t format, int32_t* out_rate, int32_t* out_burst, int32_t* out_capacity, bool input) {
    static const int32_t sample_bytes[] = {0, 2, 4, 3, 4};
    if (format < 1 || format > 4) return kAudioInvalidFormat;
    if (channels <= 0 || channels > 8) channels = input ? 1 : 2;
    auto s = std::make_shared<Stream>();
    s->input = input;
    s->channels = channels;
    s->format = format;
    s->rate = *out_rate = rate > 0 ? rate : 48000;
    s->burst = *out_burst = std::max(64, s->rate / 100);
    s->capacity = *out_capacity = s->burst * 4;
    s->frame_bytes = channels * sample_bytes[format];
    const int64_t handle = add_stream(s);
    LOGI("audio", "silent %s stream %lld: %d Hz, %d channels, format %d", input ? "input" : "output", (long long)handle, s->rate, channels, format);
    return handle;
}

// AXRB_MICROPHONE
bool microphone_is(const char* what) {
    const char* set = std::getenv("AXRB_MICROPHONE");
    return set && std::strcmp(set, what) == 0;
}

int64_t open_stream(int32_t rate, int32_t channels, int32_t format, int32_t* out_rate, int32_t* out_burst,
                    int32_t* out_capacity, bool input) {
    const auto silent = [&] { return open_silent_stream(rate, channels, format, out_rate, out_burst, out_capacity, input); };
    if (g_output == AudioOutput::kSilent || (input && (microphone_is("0") || microphone_is("tone")))) return silent();
    if (channels <= 0 || channels > 8) channels = input ? 1 : 2;
    int32_t error = 0;
    auto device = audio_device_open({rate, channels, format, input}, &error);
    if (!device) return error ? error : silent();
    auto s = std::make_shared<Stream>();
    s->input = input;
    s->channels = channels;
    s->format = format;
    s->rate = *out_rate = device->rate;
    s->burst = *out_burst = device->burst;
    s->capacity = *out_capacity = device->capacity;
    s->frame_bytes = device->frame_bytes;
    s->device = std::move(device);
    const int64_t handle = add_stream(s);
    LOGI("audio", "%s stream %lld: %d Hz, %d channels, format %d, burst %d, capacity %d", input ? "input" : "output", (long long)handle, s->rate,
         channels, format, s->burst, s->capacity);
    return handle;
}

// What was recorded since the last call goes to s->recorded; the frames in it.
int32_t recorded(const std::shared_ptr<Stream>& s) {
    std::lock_guard<std::mutex> held(s->lock);
    const auto frame = static_cast<size_t>(s->frame_bytes);
    const size_t limit = frame * s->rate;  // a second: older sound is lost, as in a device's buffer
    if (s->device) {
        s->device->read(s->recorded);
    } else {
        const int64_t now = s->silent_position();
        const bool tone = microphone_is("tone");
        for (; s->written < now; ++s->written) {
            uint8_t sample[4] = {};
            const double value = tone ? 0.5 * std::sin(6.283185307179586 * 440 * static_cast<double>(s->written % s->rate) / s->rate) : 0;
            if (s->format == 2) {
                const auto f = static_cast<float>(value);
                std::memcpy(sample, &f, 4);
            } else {  // the high bytes of 32
                const auto wide = static_cast<int32_t>(value * 2147483647);
                const size_t size = frame / s->channels;
                std::memcpy(sample, reinterpret_cast<const uint8_t*>(&wide) + 4 - size, size);
            }
            for (int32_t c = 0; c < s->channels; ++c) s->recorded.insert(s->recorded.end(), sample, sample + frame / s->channels);
        }
    }
    if (s->recorded.size() > limit) {
        s->read += static_cast<int64_t>((s->recorded.size() - limit) / frame);
        s->recorded.erase(s->recorded.begin(), s->recorded.end() - static_cast<ptrdiff_t>(limit));
    }
    return static_cast<int32_t>(s->recorded.size() / frame);
}

int32_t room(const std::shared_ptr<Stream>& s) {
    if (s->input) return recorded(s);
    if (!s->device) return static_cast<int32_t>(s->capacity - (s->written - s->silent_position()));
    return s->device->room();
}

}  // namespace

bool audio_active() {
    std::lock_guard guard(g_streams_lock);
    for (const auto& [id, stream] : g_streams) {
        std::lock_guard streamGuard(stream->lock);
        if (stream->started) return true;
    }
    return false;
}

int64_t audio_open(int32_t rate, int32_t channels, int32_t format, int32_t* out_rate, int32_t* out_burst, int32_t* out_capacity, bool input) {
    return open_stream(rate, channels, format, out_rate, out_burst, out_capacity, input);
}

int64_t audio_open_silent(int32_t rate, int32_t channels, int32_t format, int32_t* out_rate, int32_t* out_burst, int32_t* out_capacity) {
    return open_silent_stream(rate, channels, format, out_rate, out_burst, out_capacity, false);
}

int32_t audio_start(int64_t handle) {
    const auto s = stream_of(handle);
    if (!s) return kAudioInvalidHandle;
    std::lock_guard<std::mutex> held(s->lock);
    if (!s->started && !s->device) {
        s->started_at = monotonic_ns();
        s->started = true;
    } else if (!s->started) {
        s->started = s->device->start();
    }
    return s->started ? 0 : kAudioDisconnected;
}

int32_t audio_stop(int64_t handle) {
    const auto s = stream_of(handle);
    if (!s) return kAudioInvalidHandle;
    std::lock_guard<std::mutex> held(s->lock);
    if (s->device) s->device->stop();
    else if (s->started) s->played = s->silent_position();
    s->started = false;
    return 0;
}

int32_t audio_flush(int64_t handle) {
    const auto s = stream_of(handle);
    if (!s) return kAudioInvalidHandle;
    std::lock_guard<std::mutex> held(s->lock);
    if (!s->started && s->device) s->device->flush();
    else if (!s->started) s->played = s->written;
    return 0;
}

int32_t audio_wait(int64_t handle, int64_t timeout_ns) {
    const auto s = stream_of(handle);
    if (!s) return kAudioInvalidHandle;
    const int32_t r = room(s);
    if (r < 0 || r >= s->burst || !s->started || timeout_ns <= 0) return r;
    const auto ms = static_cast<uint32_t>(std::min<int64_t>((timeout_ns + 999999) / 1000000, 1000));
    if (s->device) s->device->wait(ms);
    else os::sleep_ms(std::min(ms, static_cast<uint32_t>((s->burst - r) * 1000 / s->rate + 1)));
    return room(s);
}

int32_t audio_write(int64_t handle, const void* samples, int32_t count) {
    const auto s = stream_of(handle);
    if (!s) return kAudioInvalidHandle;
    if (s->input) return kAudioInvalidHandle;
    const int32_t frames = std::min<int32_t>(count, room(s));
    if (frames <= 0) return 0;
    if (!s->device) {
        std::lock_guard<std::mutex> held(s->lock);
        s->written += frames;
        return frames;
    }
    return s->device->write(reinterpret_cast<uint64_t>(samples), frames) ? frames : kAudioDisconnected;
}

int32_t audio_read(int64_t handle, void* samples, int32_t count) {
    const auto s = stream_of(handle);
    if (!s || !s->input) return kAudioInvalidHandle;
    const int32_t frames = std::min(count, recorded(s));
    if (frames <= 0) return 0;
    std::lock_guard<std::mutex> held(s->lock);
    const size_t bytes = static_cast<size_t>(frames) * s->frame_bytes;
    guest_write(reinterpret_cast<uint64_t>(samples), s->recorded.data(), bytes);
    s->recorded.erase(s->recorded.begin(), s->recorded.begin() + static_cast<ptrdiff_t>(bytes));
    s->read += frames;
    return frames;
}

int32_t audio_position(int64_t handle, int64_t* out_frames, int64_t* out_time_ns) {
    const auto s = stream_of(handle);
    if (s && s->input) {
        const int32_t waiting = recorded(s);
        *out_frames = s->read + waiting;
        *out_time_ns = monotonic_ns();
        return 0;
    }
    if (s && !s->device) {
        std::lock_guard<std::mutex> held(s->lock);
        *out_frames = s->silent_position();
        *out_time_ns = monotonic_ns();
        return 0;
    }
    return s && s->device->position(out_frames, out_time_ns) ? 0 : kAudioInvalidHandle;
}

void audio_close(int64_t handle) {
    std::shared_ptr<Stream> s;
    std::lock_guard<std::mutex> held(g_streams_lock);
    const auto it = g_streams.find(handle);
    if (it == g_streams.end()) return;
    s = std::move(it->second);  // let go of after the lock
    g_streams.erase(it);
}

void audio_init(AudioOutput output) {
    g_output = output;
    const auto handle = [](HostCall& c) { return static_cast<int64_t>(c.x(0)); };
    const auto value = [](int64_t v) { return static_cast<uint64_t>(v); };
    for (const bool input : {false, true}) register_named_function(input ? "audio.open_input" : "audio.open", [value, input](HostCall& c) {
        int32_t rate = 0, burst = 0, capacity = 0;
        const int64_t h = audio_open(static_cast<int32_t>(c.x(0)), static_cast<int32_t>(c.x(1)), static_cast<int32_t>(c.x(2)), &rate, &burst, &capacity, input);
        if (h > 0) {
            guest_write(c.x(3), &rate, 4);
            guest_write(c.x(4), &burst, 4);
            guest_write(c.x(5), &capacity, 4);
        }
        c.ret(value(h));
    });
    register_named_function("audio.start", [=](HostCall& c) { c.ret(value(audio_start(handle(c)))); });
    register_named_function("audio.stop", [=](HostCall& c) { c.ret(value(audio_stop(handle(c)))); });
    register_named_function("audio.flush", [=](HostCall& c) { c.ret(value(audio_flush(handle(c)))); });
    register_named_function("audio.wait", [=](HostCall& c) { c.ret(value(audio_wait(handle(c), static_cast<int64_t>(c.x(1))))); });
    register_named_function("audio.write", [=](HostCall& c) {
        c.ret(value(audio_write(handle(c), reinterpret_cast<const void*>(c.x(1)), static_cast<int32_t>(c.x(2)))));
    });
    register_named_function("audio.read", [=](HostCall& c) {
        c.ret(value(audio_read(handle(c), reinterpret_cast<void*>(c.x(1)), static_cast<int32_t>(c.x(2)))));
    });
    register_named_function("audio.position", [=](HostCall& c) {
        int64_t frames = 0, time_ns = 0;
        const int32_t r = audio_position(handle(c), &frames, &time_ns);
        if (r == 0) {
            guest_write(c.x(1), &frames, 8);
            guest_write(c.x(2), &time_ns, 8);
        }
        c.ret(value(r));
    });
    register_named_function("audio.close", [=](HostCall& c) { audio_close(handle(c)); });
}

}  // namespace axrb
