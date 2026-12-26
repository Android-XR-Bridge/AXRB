// com.axrb.runtime.MediaHost: the demuxer, the decoders, sound and the picture
// queues for the framework's android.media and SurfaceTexture classes.
//
// Java holds numbers, not pointers: an object released by one thread while
// another still uses it is gone for later calls and lives on for those that
// are under way.

#include "codec_session.h"
#include "decoder_list.h"
#include "java_stream.h"
#include "pcm_recorder.h"
#include "pcm_track.h"
#include "surface_queue.h"

#include "../display.h"
#include "../jni_bridge.h"
#include "../jni_util.h"
#include "../video_texture.h"

#include "../../files.h"
#include "../../kernel.h"
#include "../../log.h"
#include "../../platform/text.h"
#include "../../vfs.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>

namespace axrb::hle {

using namespace media;

namespace {

template <class T>
class Handles {
public:
    jlong add(std::shared_ptr<T> object) {
        std::lock_guard<std::mutex> held(lock_);
        objects_[++last_] = std::move(object);
        return last_;
    }
    std::shared_ptr<T> get(jlong id) {
        std::lock_guard<std::mutex> held(lock_);
        const auto it = objects_.find(id);
        return it == objects_.end() ? nullptr : it->second;
    }
    std::shared_ptr<T> take(jlong id) {
        std::lock_guard<std::mutex> held(lock_);
        const auto it = objects_.find(id);
        if (it == objects_.end()) return nullptr;
        auto object = std::move(it->second);
        objects_.erase(it);
        return object;
    }

private:
    std::mutex lock_;
    std::map<jlong, std::shared_ptr<T>> objects_;
    jlong last_ = 0;
};

template <class T>
Handles<T>& handles() {
    static auto& all = *new Handles<T>();  // outlives threads that still run at exit
    return all;
}

void set_longs(JNIEnv* env, jlongArray out, std::initializer_list<jlong> values) {
    if (out) env->SetLongArrayRegion(out, 0, std::min(env->GetArrayLength(out), static_cast<jsize>(values.size())), values.begin());
}
std::vector<uint8_t> bytes_of(JNIEnv* env, jbyteArray array) {
    std::vector<uint8_t> out(array ? env->GetArrayLength(array) : 0);
    if (!out.empty()) env->GetByteArrayRegion(array, 0, static_cast<jsize>(out.size()), reinterpret_cast<jbyte*>(out.data()));
    return out;
}

// --- decoders ------------------------------------------------------------------------

jobjectArray JNICALL codec_types(JNIEnv* env, jclass) {
    std::vector<const char*> names;
    const std::vector<bool> exists = existing_decoders();
    for (size_t i = 0; i < exists.size(); ++i)
        if (exists[i] && std::none_of(names.begin(), names.end(), [&](const char* n) { return !std::strcmp(n, kMimes[i].mime); })) names.push_back(kMimes[i].mime);
    jobjectArray out = env->NewObjectArray(static_cast<jsize>(names.size()), env->FindClass("java/lang/String"), nullptr);
    for (size_t i = 0; i < names.size(); ++i) env->SetObjectArrayElement(out, static_cast<jsize>(i), env->NewStringUTF(names[i]));
    return out;
}
jlong JNICALL codec_create(JNIEnv* env, jclass, jstring mime) {
    auto codec = CodecSession::create(utf8(env, mime));
    return codec ? handles<CodecSession>().add(std::move(codec)) : 0;
}
jboolean JNICALL codec_configure(JNIEnv* env, jclass, jlong id, jintArray numbers, jobjectArray csd, jlong surface, jboolean async) {
    const auto codec = handles<CodecSession>().get(id);
    jint n[6] = {};
    if (!codec || env->GetArrayLength(numbers) < 6) return JNI_FALSE;
    env->GetIntArrayRegion(numbers, 0, 6, n);
    CodecSettings s;
    s.width = n[0], s.height = n[1], s.sample_rate = n[2], s.channels = n[3], s.max_input_size = n[4], s.adts = n[5] != 0;
    s.surface = static_cast<uint64_t>(surface);
    s.async = async != 0;
    for (jsize i = 0; csd && i < env->GetArrayLength(csd); ++i) s.csd.push_back(bytes_of(env, static_cast<jbyteArray>(env->GetObjectArrayElement(csd, i))));
    return codec->configure(s);
}
jboolean JNICALL codec_start(JNIEnv*, jclass, jlong id) {
    const auto codec = handles<CodecSession>().get(id);
    return codec && codec->start();
}
jboolean JNICALL codec_stop(JNIEnv*, jclass, jlong id) {
    const auto codec = handles<CodecSession>().get(id);
    return codec && codec->stop();
}
jboolean JNICALL codec_flush(JNIEnv*, jclass, jlong id) {
    const auto codec = handles<CodecSession>().get(id);
    return codec && codec->flush();
}
void JNICALL codec_release(JNIEnv*, jclass, jlong id) {
    if (const auto codec = handles<CodecSession>().take(id)) codec->release();
}
jboolean JNICALL codec_failed(JNIEnv*, jclass, jlong id) {
    const auto codec = handles<CodecSession>().get(id);
    return codec && codec->failed();
}
jint JNICALL codec_dequeue_input(JNIEnv*, jclass, jlong id, jlong timeout_us) {
    const auto codec = handles<CodecSession>().get(id);
    return codec ? codec->dequeue_input(timeout_us) : -1;
}
jobject JNICALL codec_input_buffer(JNIEnv* env, jclass, jlong id, jint index) {
    const auto codec = handles<CodecSession>().get(id);
    size_t capacity = 0;
    uint8_t* data = codec ? codec->input_buffer(index, &capacity) : nullptr;
    return data ? env->NewDirectByteBuffer(data, static_cast<jlong>(capacity)) : nullptr;
}
jboolean JNICALL codec_queue_input(JNIEnv*, jclass, jlong id, jint index, jint offset, jint size, jlong time_us, jint flags) {
    const auto codec = handles<CodecSession>().get(id);
    return codec && offset >= 0 && size >= 0 && codec->queue_input(index, offset, size, time_us, flags);
}
jint JNICALL codec_dequeue_output(JNIEnv* env, jclass, jlong id, jlongArray info, jlong timeout_us) {
    const auto codec = handles<CodecSession>().get(id);
    if (!codec) return -1;
    CodecSession::BufferInfo b;
    const int index = codec->dequeue_output(&b, timeout_us);
    if (index >= 0) set_longs(env, info, {b.offset, b.size, b.time_us, b.flags});
    return index;
}
jobject JNICALL codec_output_buffer(JNIEnv* env, jclass, jlong id, jint index) {
    const auto codec = handles<CodecSession>().get(id);
    size_t size = 0;
    uint8_t* data = codec ? codec->output_buffer(index, &size) : nullptr;
    return data ? env->NewDirectByteBuffer(data, static_cast<jlong>(size)) : nullptr;
}
jboolean JNICALL codec_release_output(JNIEnv*, jclass, jlong id, jint index, jboolean render, jlong show_at_ns) {
    const auto codec = handles<CodecSession>().get(id);
    return codec && codec->release_output(index, render != 0, show_at_ns);
}
jboolean JNICALL codec_set_surface(JNIEnv*, jclass, jlong id, jlong surface) {
    const auto codec = handles<CodecSession>().get(id);
    return codec && codec->set_surface(static_cast<uint64_t>(surface));
}
// width, height, stride, slice height, colour format, crop left, top, right,
// bottom, sample rate, channels, PCM encoding
jintArray JNICALL codec_output_format(JNIEnv* env, jclass, jlong id) {
    const auto codec = handles<CodecSession>().get(id);
    if (!codec) return nullptr;
    const OutputFormat f = codec->output_format();
    const jint values[] = {f.width, f.height, f.stride, f.slice_height, f.color_format, f.crop_left, f.crop_top, f.crop_right, f.crop_bottom, f.sample_rate, f.channels, f.pcm_encoding};
    jintArray out = env->NewIntArray(static_cast<jsize>(std::size(values)));
    env->SetIntArrayRegion(out, 0, static_cast<jsize>(std::size(values)), values);
    return out;
}
// The kind of the next event of an asynchronous codec; `info` gets its buffer
// (index, offset, size, time, flags). Blocks.
jint JNICALL codec_next_event(JNIEnv* env, jclass, jlong id, jlongArray info) {
    const auto codec = handles<CodecSession>().get(id);
    if (!codec) return CodecSession::Event::kClosed;
    const auto e = codec->next_event();
    set_longs(env, info, {e.index, e.info.offset, e.info.size, e.info.time_us, e.info.flags});
    return e.kind;
}

// --- pictures --------------------------------------------------------------------------

struct HeldPicture {
    PicturePtr picture;
    std::shared_ptr<HardwareBufferPool> buffers;  // null: not from a queue
    std::vector<uint8_t> rgba;
};
jlong hold(PicturePtr picture, std::shared_ptr<HardwareBufferPool> buffers = nullptr) {
    if (!picture) return 0;
    auto held = std::make_shared<HeldPicture>();
    held->picture = std::move(picture);
    held->buffers = std::move(buffers);
    return handles<HeldPicture>().add(std::move(held));
}
jlong JNICALL codec_picture(JNIEnv*, jclass, jlong id, jint index) {
    const auto codec = handles<CodecSession>().get(id);
    return codec ? hold(codec->output_picture(index)) : 0;
}
// stored width, height, crop x, y, width, height, time (us), show at (ns), whether it is NV12
void JNICALL picture_info(JNIEnv* env, jclass, jlong id, jlongArray out) {
    const auto held = handles<HeldPicture>().get(id);
    if (!held) return;
    const Picture& p = *held->picture;
    set_longs(env, out, {p.width, p.height, p.crop_x, p.crop_y, p.crop_width, p.crop_height, p.time_us, p.show_at_ns, p.format == Picture::Format::kNv12});
}
// The pixels as they are stored, or converted to tightly packed RGBA (the crop only).
jobject JNICALL picture_bytes(JNIEnv* env, jclass, jlong id, jboolean rgba) {
    const auto held = handles<HeldPicture>().get(id);
    if (!held) return nullptr;
    const Picture& p = *held->picture;
    if (!rgba) return env->NewDirectByteBuffer(const_cast<uint8_t*>(p.bytes.data()), static_cast<jlong>(p.bytes.size()));
    if (held->rgba.empty()) {
        held->rgba.resize(size_t{p.crop_width} * p.crop_height * 4);
        picture_to_rgba(p, held->rgba.data(), size_t{p.crop_width} * 4);
    }
    return env->NewDirectByteBuffer(held->rgba.data(), static_cast<jlong>(held->rgba.size()));
}
void JNICALL picture_release(JNIEnv*, jclass, jlong id) { handles<HeldPicture>().take(id); }

// --- queues ------------------------------------------------------------------------------

jlong JNICALL queue_create(JNIEnv*, jclass, jlong surface, jint capacity, jboolean textures) {
    auto queue = std::make_shared<PictureQueue>(static_cast<size_t>(std::max<jint>(capacity, 1)));
    queue->takes_gpu_pictures = textures;  // for textureShow (libgles.cpp)
    surface_set_queue(static_cast<uint64_t>(surface), queue);
    return handles<PictureQueue>().add(std::move(queue));
}
void JNICALL queue_listen(JNIEnv* env, jclass, jlong id, jboolean on) {
    const auto queue = handles<PictureQueue>().get(id);
    if (!queue) return;
    if (!on) return queue->set_listener({});
    static const jclass host = static_cast<jclass>(env->NewGlobalRef(env->FindClass("com/axrb/runtime/MediaHost")));
    static const jmethodID arrived = env->GetStaticMethodID(host, "pictureArrived", "(J)V");
    queue->set_listener([id] {
        JNIEnv* e = jni::host_env();
        if (!e || e->ExceptionCheck()) return;
        e->CallStaticVoidMethod(host, arrived, id);
        if (e->ExceptionCheck()) e->ExceptionDescribe(), e->ExceptionClear();
    });
}
jlong JNICALL queue_next(JNIEnv*, jclass, jlong id, jboolean latest) {
    const auto queue = handles<PictureQueue>().get(id);
    return queue ? hold(latest ? queue->latest(INT64_MAX) : queue->next(), queue->buffers()) : 0;
}
void JNICALL queue_close(JNIEnv*, jclass, jlong surface, jlong id) {
    const auto queue = handles<PictureQueue>().take(id);
    if (!queue) return;
    if (surface_queue(static_cast<uint64_t>(surface)) == queue) surface_set_queue(static_cast<uint64_t>(surface), nullptr);
    queue->close();
    queue->set_listener({});
    video_textures_trim();
}

// --- demuxer -----------------------------------------------------------------------------

jlong opened(std::shared_ptr<Extractor> extractor, int64_t status) { return status == 0 ? handles<Extractor>().add(std::move(extractor)) : 0; }

// `length` < 0: to the end of the file.
jlong JNICALL extractor_open_fd(JNIEnv*, jclass, jint fd, jlong offset, jlong length) {
    const auto file = std::dynamic_pointer_cast<HostFile>(fds().get(fd));
    auto extractor = std::make_shared<Extractor>();
    if (file && file->mappable()) {
        return opened(extractor, extractor->open_file(file->host_path(), static_cast<uint64_t>(std::max<jlong>(offset, 0)), length > 0 ? static_cast<uint64_t>(length) : 0));
    }
    return 0;
}
jlong JNICALL extractor_open_url(JNIEnv* env, jclass, jstring url) {
    if (!url) return 0;
    const jchar* chars = env->GetStringChars(url, nullptr);
    const std::wstring text = from_utf16(reinterpret_cast<const char16_t*>(chars), static_cast<size_t>(env->GetStringLength(url)));
    env->ReleaseStringChars(url, chars);
    auto extractor = std::make_shared<Extractor>();
    return opened(extractor, extractor->open_url(text));
}
jlong JNICALL extractor_open_source(JNIEnv* env, jclass, jobject source) {
    const auto bytes = java_stream(env, source);
    if (!bytes) return 0;
    auto extractor = std::make_shared<Extractor>();
    return opened(extractor, extractor->open_source(bytes));
}
void JNICALL extractor_release(JNIEnv*, jclass, jlong id) {
    if (const auto extractor = handles<Extractor>().take(id)) std::lock_guard<std::mutex> last(extractor->calls);
}
#define EXTRACTOR(otherwise)                                 \
    const auto extractor = handles<Extractor>().get(id);     \
    if (!extractor) return otherwise;                        \
    std::lock_guard<std::mutex> held(extractor->calls)

jint JNICALL extractor_tracks(JNIEnv*, jclass, jlong id) {
    EXTRACTOR(0);
    return static_cast<jint>(extractor->track_count());
}
jstring JNICALL extractor_container(JNIEnv* env, jclass, jlong id) {
    EXTRACTOR(nullptr);
    return env->NewStringUTF(extractor->file_format().c_str());
}
jstring JNICALL extractor_mime(JNIEnv* env, jclass, jlong id, jint index) {
    EXTRACTOR(nullptr);
    const auto* t = extractor->track(index);
    return t ? env->NewStringUTF(t->info.mime) : nullptr;
}
// duration (us), width, height, sample rate, channels, largest input, frame
// rate, bit rate, whether ADTS, rotation
jlongArray JNICALL extractor_numbers(JNIEnv* env, jclass, jlong id, jint index) {
    EXTRACTOR(nullptr);
    const auto* t = extractor->track(index);
    if (!t) return nullptr;
    const TrackInfo& i = t->info;
    jlongArray out = env->NewLongArray(10);
    set_longs(env, out, {i.duration_us, i.width, i.height, i.sample_rate, i.channels, i.max_input_size, i.frame_rate, i.bit_rate, i.is_adts, i.rotation});
    return out;
}
jobjectArray JNICALL extractor_csd(JNIEnv* env, jclass, jlong id, jint index) {
    EXTRACTOR(nullptr);
    const auto* t = extractor->track(index);
    if (!t) return nullptr;
    jobjectArray out = env->NewObjectArray(static_cast<jsize>(t->csd.size()), env->FindClass("[B"), nullptr);
    for (size_t i = 0; i < t->csd.size(); ++i) {
        const auto size = static_cast<jsize>(t->csd[i].size());
        jbyteArray bytes = env->NewByteArray(size);
        env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(t->csd[i].data()));
        env->SetObjectArrayElement(out, static_cast<jsize>(i), bytes);
    }
    return out;
}
void JNICALL extractor_select(JNIEnv*, jclass, jlong id, jint index, jboolean on) {
    EXTRACTOR((void)0);
    if (index >= 0) extractor->select(index, on != 0);
}
void JNICALL extractor_seek(JNIEnv*, jclass, jlong id, jlong time_us, jint mode) {
    EXTRACTOR((void)0);
    extractor->seek(time_us, mode);
}
jboolean JNICALL extractor_advance(JNIEnv*, jclass, jlong id) {
    EXTRACTOR(JNI_FALSE);
    return extractor->advance();
}
// track, time (us), flags, size of the current sample; false at the end
jboolean JNICALL extractor_sample(JNIEnv* env, jclass, jlong id, jlongArray out) {
    EXTRACTOR(JNI_FALSE);
    if (!extractor->current()) return JNI_FALSE;
    set_longs(env, out, {extractor->sample_track(), extractor->time_us(), extractor->sample_flags(), static_cast<jlong>(extractor->sample().size())});
    return JNI_TRUE;
}
// Bytes copied to `buffer` (direct, or `array` from `offset`); -1: no sample, -2: no room.
jint JNICALL extractor_read(JNIEnv* env, jclass, jlong id, jobject buffer, jbyteArray array, jint offset, jint room) {
    EXTRACTOR(-1);
    if (!extractor->current()) return -1;
    const auto& sample = extractor->sample();
    if (offset < 0 || sample.size() > static_cast<size_t>(std::max<jint>(room, 0))) return -2;
    if (array) {
        env->SetByteArrayRegion(array, offset, static_cast<jsize>(sample.size()), reinterpret_cast<const jbyte*>(sample.data()));
    } else {
        auto* to = static_cast<uint8_t*>(env->GetDirectBufferAddress(buffer));
        if (!to) return -2;
        std::memcpy(to + offset, sample.data(), sample.size());
    }
    return static_cast<jint>(sample.size());
}

// --- sound ---------------------------------------------------------------------------------

jlong JNICALL record_create(JNIEnv*, jclass, jint rate, jint channels, jint encoding) {
    auto recorder = std::make_shared<PcmRecorder>(rate, channels, encoding);
    return recorder->valid() ? handles<PcmRecorder>().add(std::move(recorder)) : 0;
}
void JNICALL record_release(JNIEnv*, jclass, jlong id) {
    if (const auto recorder = handles<PcmRecorder>().take(id)) recorder->stop();
}
void JNICALL record_run(JNIEnv*, jclass, jlong id, jboolean on) {
    if (const auto recorder = handles<PcmRecorder>().get(id)) on ? recorder->start() : recorder->stop();
}
jint JNICALL record_read(JNIEnv* env, jclass, jlong id, jobject buffer, jobject array, jint offset, jint size, jboolean blocking) {
    const auto recorder = handles<PcmRecorder>().get(id);
    if (!recorder || offset < 0 || size < 0) return -3;
    if (!array) {
        auto* data = static_cast<uint8_t*>(env->GetDirectBufferAddress(buffer));
        return data ? static_cast<jint>(recorder->read(data + offset, static_cast<size_t>(size), blocking != 0)) : -2;
    }
    std::vector<uint8_t> copy(static_cast<size_t>(size));
    const size_t got = recorder->read(copy.data(), copy.size(), blocking != 0);
    void* data = env->GetPrimitiveArrayCritical(static_cast<jarray>(array), nullptr);
    if (!data) return -1;
    std::memcpy(static_cast<uint8_t*>(data) + offset, copy.data(), got);
    env->ReleasePrimitiveArrayCritical(static_cast<jarray>(array), data, 0);
    return static_cast<jint>(got);
}
jlong JNICALL record_position(JNIEnv* env, jclass, jlong id, jlongArray time) {
    const auto recorder = handles<PcmRecorder>().get(id);
    if (!recorder) return 0;
    int64_t at = 0;
    const int64_t frames = recorder->position(&at);
    set_longs(env, time, {at});
    return frames;
}
jlong JNICALL track_create(JNIEnv*, jclass, jint rate, jint channels, jint encoding, jint bytes, jboolean fixed) {
    // AXRB_DIRECT_TRACK_THREAD=0: the app's thread opens, starts and closes the stream, as before.
    static const char* const setting = std::getenv("AXRB_DIRECT_TRACK_THREAD");
    auto track = PcmTrack::make(rate, channels, encoding, static_cast<size_t>(std::max<jint>(bytes, 0)), fixed != 0, !setting || setting[0] != '0');
    return track ? handles<PcmTrack>().add(std::move(track)) : 0;
}
void JNICALL track_release(JNIEnv*, jclass, jlong id) {
    if (const auto track = handles<PcmTrack>().take(id)) track->release();
}
jint JNICALL track_write(JNIEnv* env, jclass, jlong id, jobject buffer, jobject array, jint offset, jint size, jboolean blocking) {
    const auto track = handles<PcmTrack>().get(id);
    if (!track || offset < 0 || size < 0) return -3;
    display_keep_thread_pace();
    if (!array) {
        const auto* data = static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer));
        return data ? static_cast<jint>(track->write(data + offset, static_cast<size_t>(size), blocking != 0)) : -2;
    }
    std::vector<uint8_t> copy(static_cast<size_t>(size));
    void* data = env->GetPrimitiveArrayCritical(static_cast<jarray>(array), nullptr);
    if (!data) return -1;
    std::memcpy(copy.data(), static_cast<const uint8_t*>(data) + offset, copy.size());
    env->ReleasePrimitiveArrayCritical(static_cast<jarray>(array), data, JNI_ABORT);
    return static_cast<jint>(track->write(copy.data(), copy.size(), blocking != 0));
}
enum TrackCommand { kPlay, kPause, kStop, kFlush };
void JNICALL track_command(JNIEnv*, jclass, jlong id, jint command) {
    const auto track = handles<PcmTrack>().get(id);
    if (!track) return;
    switch (command) {
        case kPlay: return track->play();
        case kPause: return track->pause();
        case kStop: return track->stop();
        case kFlush: return track->flush();
    }
}
void JNICALL track_volume(JNIEnv*, jclass, jlong id, jfloat left, jfloat right) {
    if (const auto track = handles<PcmTrack>().get(id)) track->set_volume(left, right);
}
void JNICALL track_rate(JNIEnv*, jclass, jlong id, jdouble ratio) {
    if (const auto track = handles<PcmTrack>().get(id)) track->set_rate(ratio);
}
void JNICALL track_loop(JNIEnv*, jclass, jlong id, jint start, jint end, jint count) {
    if (const auto track = handles<PcmTrack>().get(id)) track->set_loop(start, end, count);
}
jboolean JNICALL track_seek(JNIEnv*, jclass, jlong id, jint frame) {
    const auto track = handles<PcmTrack>().get(id);
    return track && track->set_position(frame);
}
jlong JNICALL track_position(JNIEnv* env, jclass, jlong id, jlongArray time) {
    const auto track = handles<PcmTrack>().get(id);
    if (!track) return 0;
    int64_t at = 0;
    const int64_t frames = track->position(&at);
    set_longs(env, time, {at});
    return frames;
}

}  // namespace

PicturePtr held_picture(int64_t id) {
    const auto held = handles<HeldPicture>().get(id);
    return held ? held->picture : nullptr;
}

HardwareBufferHle* held_hardware_buffer(int64_t id, bool yuv) {
    const auto held = handles<HeldPicture>().get(id);
    if (!held) return nullptr;
    return held->buffers ? held->buffers->take(held->picture, yuv) : hardware_buffer_of(held->picture, yuv);
}

bool register_media_natives(JNIEnv* env) {
    static const char kHost[] = "com/axrb/runtime/MediaHost";
    const Native natives[] = {
        {kHost, "codecTypes", "()[Ljava/lang/String;", (void*)&codec_types},
        {kHost, "codecCreate", "(Ljava/lang/String;)J", (void*)&codec_create},
        {kHost, "codecConfigure", "(J[I[[BJZ)Z", (void*)&codec_configure},
        {kHost, "codecStart", "(J)Z", (void*)&codec_start},
        {kHost, "codecStop", "(J)Z", (void*)&codec_stop},
        {kHost, "codecFlush", "(J)Z", (void*)&codec_flush},
        {kHost, "codecRelease", "(J)V", (void*)&codec_release},
        {kHost, "codecFailed", "(J)Z", (void*)&codec_failed},
        {kHost, "codecDequeueInput", "(JJ)I", (void*)&codec_dequeue_input},
        {kHost, "codecInputBuffer", "(JI)Ljava/nio/ByteBuffer;", (void*)&codec_input_buffer},
        {kHost, "codecQueueInput", "(JIIIJI)Z", (void*)&codec_queue_input},
        {kHost, "codecDequeueOutput", "(J[JJ)I", (void*)&codec_dequeue_output},
        {kHost, "codecOutputBuffer", "(JI)Ljava/nio/ByteBuffer;", (void*)&codec_output_buffer},
        {kHost, "codecReleaseOutput", "(JIZJ)Z", (void*)&codec_release_output},
        {kHost, "codecSetSurface", "(JJ)Z", (void*)&codec_set_surface},
        {kHost, "codecOutputFormat", "(J)[I", (void*)&codec_output_format},
        {kHost, "codecNextEvent", "(J[J)I", (void*)&codec_next_event},
        {kHost, "codecPicture", "(JI)J", (void*)&codec_picture},
        {kHost, "pictureInfo", "(J[J)V", (void*)&picture_info},
        {kHost, "pictureBytes", "(JZ)Ljava/nio/ByteBuffer;", (void*)&picture_bytes},
        {kHost, "pictureRelease", "(J)V", (void*)&picture_release},
        {kHost, "queueCreate", "(JIZ)J", (void*)&queue_create},
        {kHost, "queueListen", "(JZ)V", (void*)&queue_listen},
        {kHost, "queueNext", "(JZ)J", (void*)&queue_next},
        {kHost, "queueClose", "(JJ)V", (void*)&queue_close},
        {kHost, "extractorOpen", "(IJJ)J", (void*)&extractor_open_fd},
        {kHost, "extractorOpen", "(Ljava/lang/String;)J", (void*)&extractor_open_url},
        {kHost, "extractorOpen", "(Landroid/media/MediaDataSource;)J", (void*)&extractor_open_source},
        {kHost, "extractorRelease", "(J)V", (void*)&extractor_release},
        {kHost, "extractorTracks", "(J)I", (void*)&extractor_tracks},
        {kHost, "extractorContainer", "(J)Ljava/lang/String;", (void*)&extractor_container},
        {kHost, "extractorMime", "(JI)Ljava/lang/String;", (void*)&extractor_mime},
        {kHost, "extractorNumbers", "(JI)[J", (void*)&extractor_numbers},
        {kHost, "extractorCsd", "(JI)[[B", (void*)&extractor_csd},
        {kHost, "extractorSelect", "(JIZ)V", (void*)&extractor_select},
        {kHost, "extractorSeek", "(JJI)V", (void*)&extractor_seek},
        {kHost, "extractorAdvance", "(J)Z", (void*)&extractor_advance},
        {kHost, "extractorSample", "(J[J)Z", (void*)&extractor_sample},
        {kHost, "extractorRead", "(JLjava/nio/ByteBuffer;[BII)I", (void*)&extractor_read},
        {kHost, "recordCreate", "(III)J", (void*)&record_create},
        {kHost, "recordRelease", "(J)V", (void*)&record_release},
        {kHost, "recordRun", "(JZ)V", (void*)&record_run},
        {kHost, "recordRead", "(JLjava/nio/ByteBuffer;Ljava/lang/Object;IIZ)I", (void*)&record_read},
        {kHost, "recordPosition", "(J[J)J", (void*)&record_position},
        {kHost, "trackCreate", "(IIIIZ)J", (void*)&track_create},
        {kHost, "trackRelease", "(J)V", (void*)&track_release},
        {kHost, "trackWrite", "(JLjava/nio/ByteBuffer;Ljava/lang/Object;IIZ)I", (void*)&track_write},
        {kHost, "trackCommand", "(JI)V", (void*)&track_command},
        {kHost, "trackVolume", "(JFF)V", (void*)&track_volume},
        {kHost, "trackRate", "(JD)V", (void*)&track_rate},
        {kHost, "trackLoop", "(JIII)V", (void*)&track_loop},
        {kHost, "trackSeek", "(JI)Z", (void*)&track_seek},
        {kHost, "trackPosition", "(J[J)J", (void*)&track_position},
    };
    return register_natives(env, natives, std::size(natives));
}

}  // namespace axrb::hle
