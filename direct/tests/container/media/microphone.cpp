// The microphone through AAudio (read and callback) and OpenSL ES. With
// AXRB_MICROPHONE=tone all of them hear 440 Hz.
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <jni.h>
#include <unistd.h>

#include <atomic>
#include <vector>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "Test", "RESULT " __VA_ARGS__)

// Full waves in half a second of 48 kHz.
template <class T>
static int waves(const std::vector<T>& samples) {
    int n = 0;
    for (size_t i = 1; i < samples.size(); ++i) n += samples[i - 1] < 0 && samples[i] >= 0;
    return n;
}

struct Heard {
    std::vector<float> samples;
    std::atomic<bool> full{false};
};
static aaudio_data_callback_result_t hear(AAudioStream*, void* user, void* data, int32_t frames) {
    auto* h = static_cast<Heard*>(user);
    const auto* in = static_cast<const float*>(data);
    if (h->samples.size() < 24000) h->samples.insert(h->samples.end(), in, in + frames);
    h->full = h->samples.size() >= 24000;
    return h->full ? AAUDIO_CALLBACK_RESULT_STOP : AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void aaudio(bool callback) {
    AAudioStreamBuilder* builder = nullptr;
    AAudioStream* stream = nullptr;
    Heard heard;
    AAudio_createStreamBuilder(&builder);
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSampleRate(builder, 48000);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setFormat(builder, callback ? AAUDIO_FORMAT_PCM_FLOAT : AAUDIO_FORMAT_PCM_I16);
    if (callback) AAudioStreamBuilder_setDataCallback(builder, hear, &heard);
    const auto r = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (r != AAUDIO_OK) return (void)RESULT("microphone_aaudio=%s", AAudio_convertResultToText(r));
    AAudioStream_requestStart(stream);
    if (callback) {
        for (int i = 0; i < 200 && !heard.full; ++i) usleep(10000);
        RESULT("microphone_callback=%d", waves(heard.samples));
    } else {
        std::vector<int16_t> samples(24000);
        const int got = AAudioStream_read(stream, samples.data(), 24000, 2'000'000'000);
        RESULT("microphone_aaudio=%d %d %lld", got, waves(samples), static_cast<long long>(AAudioStream_getFramesRead(stream)));
    }
    AAudioStream_requestStop(stream);
    AAudioStream_close(stream);
}

static void opensles() {
    SLObjectItf engine_object = nullptr, recorder = nullptr;
    SLEngineItf engine = nullptr;
    SLRecordItf record = nullptr;
    SLAndroidSimpleBufferQueueItf queue = nullptr;
    slCreateEngine(&engine_object, 0, nullptr, 0, nullptr, nullptr);
    (*engine_object)->Realize(engine_object, SL_BOOLEAN_FALSE);
    (*engine_object)->GetInterface(engine_object, SL_IID_ENGINE, &engine);
    SLDataLocator_IODevice device{SL_DATALOCATOR_IODEVICE, SL_IODEVICE_AUDIOINPUT, SL_DEFAULTDEVICEID_AUDIOINPUT, nullptr};
    SLDataSource source{&device, nullptr};
    SLDataLocator_AndroidSimpleBufferQueue locator{SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
    SLDataFormat_PCM pcm{SL_DATAFORMAT_PCM, 1, SL_SAMPLINGRATE_48, SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16, SL_SPEAKER_FRONT_CENTER, SL_BYTEORDER_LITTLEENDIAN};
    SLDataSink sink{&locator, &pcm};
    const SLInterfaceID ids[] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE, SL_IID_ANDROIDCONFIGURATION};
    const SLboolean required[] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE};
    if (const auto r = (*engine)->CreateAudioRecorder(engine, &recorder, &source, &sink, 2, ids, required)) return (void)RESULT("microphone_opensles=%u", r);
    (*recorder)->Realize(recorder, SL_BOOLEAN_FALSE);
    (*recorder)->GetInterface(recorder, SL_IID_RECORD, &record);
    (*recorder)->GetInterface(recorder, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &queue);
    std::vector<int16_t> samples(24000);
    std::atomic<int> filled{0};
    (*queue)->RegisterCallback(queue, [](SLAndroidSimpleBufferQueueItf, void* n) { ++*static_cast<std::atomic<int>*>(n); }, &filled);
    (*queue)->Enqueue(queue, samples.data(), 24000);
    (*queue)->Enqueue(queue, samples.data() + 12000, 24000);
    (*record)->SetRecordState(record, SL_RECORDSTATE_RECORDING);
    for (int i = 0; i < 200 && filled < 2; ++i) usleep(10000);
    (*record)->SetRecordState(record, SL_RECORDSTATE_STOPPED);
    RESULT("microphone_opensles=%d", waves(samples));
    (*recorder)->Destroy(recorder);
    (*engine_object)->Destroy(engine_object);
}

extern "C" JNIEXPORT void JNICALL Java_axrb_test_media_MainActivity_microphone(JNIEnv*, jclass) {
    aaudio(false);
    aaudio(true);
    opensles();
}
