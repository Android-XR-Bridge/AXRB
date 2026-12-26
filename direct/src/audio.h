#pragma once

#include <cstdint>

namespace axrb {

// Where sound goes: the PC's default output device, or nowhere, at
// the pace a device would play it. A PC without an output device plays to
// nowhere as well.
enum class AudioOutput { kDevice, kSilent };
// Registers the host functions behind the guest's libaaudio.so.
void audio_init(AudioOutput output = AudioOutput::kDevice);
bool audio_active();
// Records from the PC's default input device, or silence without one, with
// AudioOutput::kSilent and with AXRB_MICROPHONE=0. AXRB_MICROPHONE=tone is 440 Hz.

// The streams behind it, for the host's own players. Formats: 1 16-bit,
// 2 float, 3 packed 24-bit, 4 32-bit. Results below 0 are AAudio's errors.
int64_t audio_open(int32_t rate, int32_t channels, int32_t format, int32_t* out_rate, int32_t* out_burst, int32_t* out_capacity,
                   bool input = false);
// One that plays to nowhere whatever the device is.
int64_t audio_open_silent(int32_t rate, int32_t channels, int32_t format, int32_t* out_rate, int32_t* out_burst, int32_t* out_capacity);
int32_t audio_start(int64_t stream);
int32_t audio_stop(int64_t stream);   // keeps what waits, for the next start
int32_t audio_flush(int64_t stream);  // of a stopped stream: drops it, position 0
// Waits until a burst has room (or was recorded); the frames there is room for
// (or that can be read).
int32_t audio_wait(int64_t stream, int64_t timeout_ns);
int32_t audio_write(int64_t stream, const void* samples, int32_t frames);
int32_t audio_read(int64_t stream, void* samples, int32_t frames);  // never waits
int32_t audio_position(int64_t stream, int64_t* frames, int64_t* time_ns);
void audio_close(int64_t stream);

}  // namespace axrb
