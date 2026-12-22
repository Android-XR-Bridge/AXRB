// audio_device.h for hosts without a sound system of their own here (Linux,
// where the port is tested): streams are silent.

#include "audio_device.h"

namespace axrb {

std::unique_ptr<AudioDevice> audio_device_open(const AudioRequest&, int32_t* error) {
    *error = 0;
    return nullptr;
}

}  // namespace axrb
