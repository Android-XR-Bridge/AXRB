// The decoders of the host asked for at once (src/hle/media/decoder_list.h)
// against asking for each type: the same for all of them, whatever this PC
// has installed, and also where Windows does not answer.

#include "hle/media/decoder_list.h"

#include <cstdarg>
#include <cstdio>

int logged = 0;
void axrb::log_write(LogLevel, const char* tag, const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::printf("[%s] ", tag);
    std::vprintf(format, args);
    std::printf("\n");
    va_end(args);
    ++logged;
}

using namespace axrb;

int main() {
    int failures = 0;
    const std::vector<bool> expected = hle::decoders_one_by_one();
    const auto check = [&](const char* what, const std::vector<bool>& found, int lines) {
        for (size_t i = 0; i < std::size(media::kMimes); ++i)
            if (found.size() != expected.size() || found[i] != expected[i])
                ++failures, std::printf("FAILED %s: %s is %d, one by one %d\n", what, media::kMimes[i].mime, i < found.size() && found[i], static_cast<int>(expected[i]));
        if (logged != lines) ++failures, std::printf("FAILED %s: %d lines logged\n", what, logged);
        logged = 0;
    };
    check("existing_decoders", hle::existing_decoders(), 0);
#ifdef _WIN32
    check("at once", hle::decoders_at_once(), 0);
    // A PC without some of them: only those are missing.
    const std::vector<bool> without = hle::decoders_at_once([](bool video, hle::DecoderInputs& inputs) {
        const bool answered = hle::decoder_inputs(video, inputs);
        std::erase_if(inputs, [](const MFT_REGISTER_TYPE_INFO& t) { return t.guidSubtype == MFVideoFormat_VP90 || t.guidSubtype == MFAudioFormat_Opus; });
        return answered;
    });
    for (size_t i = 0; i < std::size(media::kMimes); ++i) {
        const GUID& type = *media::kMimes[i].subtype;
        if (without[i] != (expected[i] && type != MFVideoFormat_VP90 && type != MFAudioFormat_Opus))
            ++failures, std::printf("FAILED without VP9 and Opus: %s is %d\n", media::kMimes[i].mime, static_cast<int>(without[i]));
    }
    check("no answer", hle::decoders_at_once([](bool, hle::DecoderInputs&) { return false; }), 1);
    check("no answer about sound", hle::decoders_at_once([](bool video, hle::DecoderInputs& inputs) { return video && hle::decoder_inputs(video, inputs); }), 1);
#endif
    int count = 0;
    for (const bool e : expected) count += e;
    std::printf("%s: %d of %zu types have a decoder\n", failures ? "DECODER_LIST_FAIL" : "DECODER_LIST_PASS", count, expected.size());
    return failures != 0;
}
