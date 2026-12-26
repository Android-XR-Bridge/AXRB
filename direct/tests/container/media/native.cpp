// The NDK's demuxer, decoder and image reader on the clip: synchronous, with
// callbacks, and with a data source of the app's own.
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/surface_texture.h>
#include <android/surface_texture_jni.h>
#include <jni.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaDataSource.h>
#include <media/NdkMediaExtractor.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <string>

#define REPORT(name, ...) __android_log_print(ANDROID_LOG_INFO, "Test", "RESULT " name "=" __VA_ARGS__)

namespace {

// Counts the threads that called back and ended since: their thread_locals go.
std::atomic<int> g_ended{0};
struct Caller {
    bool here = false;
    ~Caller() { g_ended += here; }
};
thread_local Caller t_caller;

struct Reader {
    std::atomic<int> images{0};
    std::string first, last;
    pthread_t thread{};
};

std::string colours(AImage* image) {
    std::string out;
    int32_t planes = 0;
    AImage_getNumberOfPlanes(image, &planes);
    static const int kAt[4][2] = {{80, 60}, {240, 60}, {80, 180}, {240, 180}};
    for (auto& at : kAt) {
        for (int c = 0; c < planes; ++c) {
            uint8_t* data = nullptr;
            int size = 0;
            int32_t pixel = 0, row = 0;
            AImage_getPlaneData(image, c, &data, &size);
            AImage_getPlanePixelStride(image, c, &pixel);
            AImage_getPlaneRowStride(image, c, &row);
            const int x = c ? at[0] / 2 : at[0], y = c ? at[1] / 2 : at[1];
            out += (c ? "," : out.empty() ? "" : " ") + std::to_string(data[y * row + x * pixel]);
        }
    }
    return out;
}

void on_image(void* context, AImageReader* reader) {
    auto* r = static_cast<Reader*>(context);
    t_caller.here = true;
    AImage* image = nullptr;
    if (AImageReader_acquireNextImage(reader, &image) != AMEDIA_OK) return;
    if (r->images++ == 0) {
        r->first = colours(image);
        AHardwareBuffer* buffer = nullptr;
        AHardwareBuffer_Desc desc{};
        AImage_getHardwareBuffer(image, &buffer);
        AHardwareBuffer_describe(buffer, &desc);
        REPORT("ndk_buffer", "%ux%u", desc.width, desc.height);
    }
    r->last = colours(image);
    AImage_delete(image);
}

int select_video(AMediaExtractor* extractor, AMediaFormat** format) {
    for (size_t i = 0; i < AMediaExtractor_getTrackCount(extractor); ++i) {
        AMediaFormat* f = AMediaExtractor_getTrackFormat(extractor, i);
        const char* mime = "";
        AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime);
        if (std::strncmp(mime, "video/", 6) == 0) {
            AMediaExtractor_selectTrack(extractor, i);
            *format = f;
            return static_cast<int>(i);
        }
        AMediaFormat_delete(f);
    }
    return -1;
}

int decode(AMediaExtractor* extractor, AMediaFormat* format, ANativeWindow* window) {
    AMediaCodec* codec = AMediaCodec_createDecoderByType("video/avc");
    if (AMediaCodec_configure(codec, format, window, nullptr, 0) != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK) return -1;
    int frames = 0;
    for (bool fed = false;;) {
        if (!fed) {
            const ssize_t in = AMediaCodec_dequeueInputBuffer(codec, 1000);
            if (in >= 0) {
                size_t capacity = 0;
                uint8_t* data = AMediaCodec_getInputBuffer(codec, in, &capacity);
                const ssize_t n = AMediaExtractor_readSampleData(extractor, data, capacity);
                fed = n < 0;
                AMediaCodec_queueInputBuffer(codec, in, 0, fed ? 0 : n, fed ? 0 : AMediaExtractor_getSampleTime(extractor), fed ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
                AMediaExtractor_advance(extractor);
            }
        }
        AMediaCodecBufferInfo info{};
        const ssize_t out = AMediaCodec_dequeueOutputBuffer(codec, &info, 1000);
        if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* f = AMediaCodec_getOutputFormat(codec);
            REPORT("ndk_format", "%s", AMediaFormat_toString(f));
            AMediaFormat_delete(f);
        }
        if (out < 0) continue;
        frames += info.size > 0;
        AMediaCodec_releaseOutputBuffer(codec, out, info.size > 0);
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
    }
    AMediaCodec_stop(codec);
    AMediaCodec_delete(codec);
    return frames;
}

// --- callbacks, and a source that reads the file itself ---

struct File {
    int fd;
    off64_t offset, length;
};
ssize_t read_at(void* user, off64_t offset, void* buffer, size_t size) {
    auto* f = static_cast<File*>(user);
    if (offset >= f->length) return -1;
    return pread64(f->fd, buffer, size < static_cast<size_t>(f->length - offset) ? size : f->length - offset, f->offset + offset);
}
ssize_t get_size(void* user) { return static_cast<File*>(user)->length; }

struct Async {
    AMediaExtractor* extractor;
    std::atomic<int> frames{0}, formats{0}, errors{0};
    std::atomic<bool> ended{false};
    bool fed = false;
};
void on_input(AMediaCodec* codec, void* user, int32_t index) {
    auto* a = static_cast<Async*>(user);
    if (a->fed) return;
    size_t capacity = 0;
    uint8_t* data = AMediaCodec_getInputBuffer(codec, index, &capacity);
    const ssize_t n = AMediaExtractor_readSampleData(a->extractor, data, capacity);
    a->fed = n < 0;
    AMediaCodec_queueInputBuffer(codec, index, 0, a->fed ? 0 : n, a->fed ? 0 : AMediaExtractor_getSampleTime(a->extractor), a->fed ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
    AMediaExtractor_advance(a->extractor);
}
void on_output(AMediaCodec* codec, void* user, int32_t index, AMediaCodecBufferInfo* info) {
    auto* a = static_cast<Async*>(user);
    t_caller.here = true;
    a->frames += info->size > 0;
    const bool end = info->flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
    AMediaCodec_releaseOutputBuffer(codec, index, false);
    if (end) a->ended = true;
}
void on_format(AMediaCodec*, void* user, AMediaFormat* format) {
    ++static_cast<Async*>(user)->formats;
    AMediaFormat_delete(format);
}
void on_error(AMediaCodec*, void* user, media_status_t, int32_t, const char*) {
    ++static_cast<Async*>(user)->errors;
    static_cast<Async*>(user)->ended = true;
}

void asynchronous(int fd, off64_t offset, off64_t length) {
    File file{fd, offset, length};
    AMediaDataSource* source = AMediaDataSource_new();
    AMediaDataSource_setUserdata(source, &file);
    AMediaDataSource_setReadAt(source, read_at);
    AMediaDataSource_setGetSize(source, get_size);
    Async a;
    a.extractor = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceCustom(a.extractor, source) != AMEDIA_OK) {
        REPORT("ndk_async", "no source");
        return;
    }
    AMediaFormat* format = nullptr;
    select_video(a.extractor, &format);
    AMediaCodec* codec = AMediaCodec_createDecoderByType("video/avc");
    AMediaCodec_setAsyncNotifyCallback(codec, {on_input, on_output, on_format, on_error}, &a);
    AMediaCodec_configure(codec, format, nullptr, nullptr, 0);
    AMediaCodec_start(codec);
    for (int i = 0; i < 1000 && !a.ended; ++i) usleep(10000);
    REPORT("ndk_async", "%d/%d/%d", a.frames.load(), a.formats.load(), a.errors.load());
    AMediaCodec_delete(codec);
    AMediaFormat_delete(format);
    AMediaExtractor_delete(a.extractor);
    AMediaDataSource_delete(source);
}

}  // namespace

extern "C" JNIEXPORT jlong JNICALL Java_axrb_test_media_MainActivity_latch(JNIEnv* env, jclass, jobject texture, jfloatArray transform) {
    ASurfaceTexture* t = ASurfaceTexture_fromSurfaceTexture(env, texture);
    float values[16] = {};
    jlong time = -1;
    if (ASurfaceTexture_updateTexImage(t) == 0) {
        ASurfaceTexture_getTransformMatrix(t, values);
        env->SetFloatArrayRegion(transform, 0, 16, values);
        time = ASurfaceTexture_getTimestamp(t);
    }
    ANativeWindow* window = ASurfaceTexture_acquireANativeWindow(t);
    if (!window) time = -2;
    else ANativeWindow_release(window);
    ASurfaceTexture_release(t);
    return time;
}

extern "C" JNIEXPORT void JNICALL Java_axrb_test_media_MainActivity_ndk(JNIEnv*, jclass, jint fd, jlong offset, jlong length) {
    AMediaExtractor* extractor = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(extractor, fd, offset, length) != AMEDIA_OK) {
        REPORT("ndk", "no source");
        return;
    }
    AMediaFormat* format = nullptr;
    select_video(extractor, &format);
    int32_t width = 0, height = 0;
    int64_t duration = 0;
    AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &width);
    AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &height);
    AMediaFormat_getInt64(format, AMEDIAFORMAT_KEY_DURATION, &duration);
    Reader r;
    AImageReader* reader = nullptr;
    AImageReader_newWithUsage(width, height, AIMAGE_FORMAT_YUV_420_888, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, 4, &reader);
    AImageReader_ImageListener listener{&r, on_image};
    AImageReader_setImageListener(reader, &listener);
    ANativeWindow* window = nullptr;
    AImageReader_getWindow(reader, &window);
    const int frames = decode(extractor, format, window);
    usleep(300000);
    REPORT("ndk", "%dx%d %lld %d/%d/%s/%s", width, height, static_cast<long long>(duration / 1000), frames, r.images.load(), r.first.c_str(), r.last.c_str());
    AImageReader_delete(reader);
    AMediaFormat_delete(format);
    AMediaExtractor_delete(extractor);
    asynchronous(fd, offset, length);
    for (int i = 0; i < 500 && g_ended < 2; ++i) usleep(10000);
    REPORT("ndk_threads_ended", "%d", g_ended.load());
}
