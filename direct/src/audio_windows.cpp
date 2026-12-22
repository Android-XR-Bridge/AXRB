// The PC's sound on Windows (audio_device.h): one WASAPI shared-mode stream per
// AAudio stream. WASAPI converts format and rate (AUTOCONVERTPCM).

#include "audio_device.h"

#include "kernel.h"
#include "log.h"
#include "memory.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>

#include <algorithm>
#include <cstring>

namespace axrb {

namespace {

void ensure_com() {
    thread_local bool initialized = false;
    if (!initialized) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized = true;
    }
}

class WasapiDevice final : public AudioDevice {
public:
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    IAudioCaptureClient* capture = nullptr;
    IAudioClock* clock = nullptr;
    HANDLE event = nullptr;

    ~WasapiDevice() override {
        ensure_com();
        if (client && started_) client->Stop();
        if (clock) clock->Release();
        if (render) render->Release();
        if (capture) capture->Release();
        if (client) client->Release();
        if (event) CloseHandle(event);
    }
    bool start() override {
        ensure_com();
        return started_ = SUCCEEDED(client->Start());
    }
    void stop() override {
        ensure_com();
        if (started_) client->Stop();
        started_ = false;
        SetEvent(event);
    }
    void flush() override {
        ensure_com();
        client->Reset();
    }
    void wait(uint32_t milliseconds) override { WaitForSingleObject(event, milliseconds); }
    int32_t room() override {
        ensure_com();
        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) return kAudioDisconnected;
        return capacity - static_cast<int32_t>(padding);
    }
    bool write(uint64_t samples, int32_t frames) override {
        ensure_com();
        BYTE* buffer = nullptr;
        if (FAILED(render->GetBuffer(static_cast<UINT32>(frames), &buffer))) return false;
        guest_read(samples, buffer, static_cast<size_t>(frames) * frame_bytes);
        render->ReleaseBuffer(static_cast<UINT32>(frames), 0);
        return true;
    }
    void read(std::vector<uint8_t>& recorded) override {
        ensure_com();
        UINT32 waiting = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&waiting)) && waiting) {
            BYTE* data = nullptr;
            DWORD flags = 0;
            if (capture->GetBuffer(&data, &waiting, &flags, nullptr, nullptr) != S_OK) break;
            const size_t at = recorded.size(), bytes = static_cast<size_t>(waiting) * frame_bytes;
            recorded.resize(at + bytes);  // zeroes
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) std::memcpy(recorded.data() + at, data, bytes);
            capture->ReleaseBuffer(waiting);
        }
    }
    bool position(int64_t* out_frames, int64_t* out_time_ns) override {
        if (!clock) return false;
        ensure_com();
        UINT64 freq = 0, pos = 0, qpc = 0;
        clock->GetFrequency(&freq);
        clock->GetPosition(&pos, &qpc);
        *out_frames = freq ? static_cast<int64_t>(pos * static_cast<UINT64>(rate) / freq) : 0;
        const int64_t now = monotonic_ns();
        LARGE_INTEGER counter, frequency;
        QueryPerformanceCounter(&counter);
        QueryPerformanceFrequency(&frequency);
        const int64_t qpc_now_100ns = counter.QuadPart * 10000000 / frequency.QuadPart;
        *out_time_ns = now - (qpc_now_100ns - static_cast<int64_t>(qpc)) * 100;
        return true;
    }

private:
    bool started_ = false;
};

}  // namespace

std::unique_ptr<AudioDevice> audio_device_open(const AudioRequest& request, int32_t* error) {
    const bool input = request.input;
    const int32_t channels = request.channels, format = request.format;
    int32_t rate = request.rate;
    *error = 0;
    ensure_com();
    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&enumerator)))) {
        *error = kAudioUnavailable;
        return nullptr;
    }
    IMMDevice* device = nullptr;
    HRESULT hr = enumerator->GetDefaultAudioEndpoint(input ? eCapture : eRender, input ? eCommunications : eConsole, &device);
    enumerator->Release();
    if (FAILED(hr)) {
        LOGW("audio", "no default %s device (0x%08lx)", input ? "input" : "output", hr);
        return nullptr;
    }
    auto s = std::make_unique<WasapiDevice>();
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&s->client));
    device->Release();
    if (FAILED(hr)) {
        if (!input) *error = kAudioUnavailable;
        else LOGW("audio", "the microphone cannot be used (0x%08lx): Windows' privacy settings?", hr);
        return nullptr;
    }
    WAVEFORMATEX* mix = nullptr;
    s->client->GetMixFormat(&mix);
    if (rate <= 0) rate = mix ? static_cast<int32_t>(mix->nSamplesPerSec) : 48000;
    if (mix) CoTaskMemFree(mix);

    WAVEFORMATEXTENSIBLE fmt{};
    fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt.Format.nChannels = static_cast<WORD>(channels);
    fmt.Format.nSamplesPerSec = static_cast<DWORD>(rate);
    fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    switch (format) {
        case 1: fmt.Format.wBitsPerSample = 16; fmt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM; break;
        case 2: fmt.Format.wBitsPerSample = 32; fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT; break;
        case 3: fmt.Format.wBitsPerSample = 24; fmt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM; break;
        case 4: fmt.Format.wBitsPerSample = 32; fmt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM; break;
        default: *error = kAudioInvalidFormat; return nullptr;
    }
    fmt.Samples.wValidBitsPerSample = fmt.Format.wBitsPerSample;
    fmt.Format.nBlockAlign = static_cast<WORD>(channels * fmt.Format.wBitsPerSample / 8);
    fmt.Format.nAvgBytesPerSec = fmt.Format.nSamplesPerSec * fmt.Format.nBlockAlign;
    static const DWORD masks[] = {0, SPEAKER_FRONT_CENTER, KSAUDIO_SPEAKER_STEREO, KSAUDIO_SPEAKER_STEREO | SPEAKER_FRONT_CENTER,
                                  KSAUDIO_SPEAKER_QUAD, KSAUDIO_SPEAKER_QUAD | SPEAKER_FRONT_CENTER, KSAUDIO_SPEAKER_5POINT1,
                                  KSAUDIO_SPEAKER_5POINT1 | SPEAKER_BACK_CENTER, KSAUDIO_SPEAKER_7POINT1_SURROUND};
    fmt.dwChannelMask = masks[channels];

    // 40 ms; what was recorded waits longer for an app that reads once in a while.
    const REFERENCE_TIME duration = input ? 5000000 : 400000;
    hr = s->client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                               AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                   AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                               duration, 0, &fmt.Format, nullptr);
    if (FAILED(hr)) {
        LOGW("audio", "IAudioClient::Initialize(%d Hz, %d ch, format %d) failed: 0x%08lx", rate, channels, format, hr);
        if (!input || hr != E_ACCESSDENIED) *error = kAudioInvalidFormat;
        return nullptr;
    }
    s->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    s->client->SetEventHandle(s->event);
    UINT32 frames = 0;
    s->client->GetBufferSize(&frames);
    if (input) s->client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&s->capture));
    else s->client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&s->render));
    s->client->GetService(__uuidof(IAudioClock), reinterpret_cast<void**>(&s->clock));
    REFERENCE_TIME period = 0;
    s->client->GetDevicePeriod(&period, nullptr);
    s->rate = rate;
    s->frame_bytes = fmt.Format.nBlockAlign;
    s->capacity = static_cast<int32_t>(frames);
    s->burst = std::max<int32_t>(64, static_cast<int32_t>(period * rate / 10000000));
    if (!s->render && !s->capture) {
        *error = kAudioUnavailable;
        return nullptr;
    }
    return s;
}

}  // namespace axrb
