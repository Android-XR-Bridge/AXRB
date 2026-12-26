#pragma once
// Which of the engine's types (media_engine.h, kMimes) the host decodes.

#include "../../media_engine.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <thread>
#include <vector>

namespace axrb::hle {

// decoder_exists() for each of kMimes.
inline std::vector<bool> decoders_one_by_one() {
    std::vector<bool> found;
    for (const media::Mime& m : media::kMimes) found.push_back(media::decoder_exists(m));
    return found;
}

#ifdef _WIN32

using DecoderInputs = std::vector<MFT_REGISTER_TYPE_INFO>;

// What all of Windows' video or audio decoders read; false if one does not say.
inline bool decoder_inputs(bool video, DecoderInputs& inputs) {
    IMFActivate** decoders = nullptr;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(video ? MFT_CATEGORY_VIDEO_DECODER : MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT, nullptr, nullptr,
                         &decoders, &count)))
        return false;
    bool all = count != 0;
    for (UINT32 i = 0; i < count; ++i) {
        const std::vector<uint8_t> types = media::blob(decoders[i], MFT_INPUT_TYPES_Attributes);
        const size_t n = types.size() / sizeof(MFT_REGISTER_TYPE_INFO), before = inputs.size();
        all = all && n;
        inputs.resize(before + n);
        if (n) std::memcpy(&inputs[before], types.data(), n * sizeof(MFT_REGISTER_TYPE_INFO));
        decoders[i]->Release();
    }
    CoTaskMemFree(decoders);
    return all;
}

// The same as decoders_one_by_one() from one question for video and one for
// audio, asked side by side: each question takes 20 to 70 ms where a decoder
// comes from the Store, and there are 20 types.
inline std::vector<bool> decoders_at_once(bool (*ask)(bool video, DecoderInputs& inputs) = decoder_inputs) {
    using namespace media;
    DecoderInputs video, audio;
    bool video_known = false, audio_known = false;
    if (media_foundation()) {
        std::thread other;
        try {
            other = std::thread([&] {
                const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                audio_known = ask(false, audio);
                if (SUCCEEDED(com)) CoUninitialize();
            });
        } catch (const std::system_error&) {
            // No thread to be had: audio_known stays false.
        }
        video_known = ask(true, video);
        if (other.joinable()) other.join();
    }
    if (!video_known || !audio_known) {
        LOGW("media", "Windows does not list its decoders; asking for each type");
        return decoders_one_by_one();
    }
    std::vector<bool> found;
    for (const Mime& m : kMimes) {
        const GUID& major = m.video ? MFMediaType_Video : MFMediaType_Audio;
        const DecoderInputs& inputs = m.video ? video : audio;
        found.push_back(is_pcm(m) || std::any_of(inputs.begin(), inputs.end(), [&](const MFT_REGISTER_TYPE_INFO& t) {
                            return t.guidMajorType == major && t.guidSubtype == *m.subtype;
                        }));
    }
    return found;
}

#endif

// AXRB_DIRECT_CODEC_LIST=0: one by one, as before.
inline std::vector<bool> existing_decoders() {
#ifdef _WIN32
    const char* setting = std::getenv("AXRB_DIRECT_CODEC_LIST");
    if (!setting || setting[0] != '0') return decoders_at_once();
#endif
    return decoders_one_by_one();
}

}  // namespace axrb::hle
