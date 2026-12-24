// libmediandk.so: the NDK's media API (developer.android.com/ndk/reference/group/media)
// on the same decoders, demuxer and picture queues as the Java classes. There
// are no encoders, no muxer and no DRM.

#include "codec_session.h"
#include "libmediandk.h"
#include "surface_queue.h"

#include "../hle.h"
#include "../jni_bridge.h"
#include "../libandroid.h"
#include "../libc.h"

#include "../../cpu.h"
#include "../../files.h"
#include "../../kernel.h"
#include "../../linux.h"
#include "../../log.h"

#include <map>
#include <set>
#include <variant>

namespace axrb::hle {

using namespace media;
using namespace linux_abi;

namespace {

enum Status : int32_t {
    kOk = 0, kUnknown = -10000, kMalformed = -10001, kUnsupported = -10002, kInvalidObject = -10003, kInvalidParameter = -10004,
    kInvalidOperation = -10005, kEndOfStream = -10006, kIo = -10007,
    kDrmNotProvisioned = -20001, kNoBuffer = -30001, kMaxImages = -30002
};

// The calling thread as one that can run guest code: a host thread becomes one.
GuestThread& guest_thread() {
    if (GuestThread* t = current_thread()) return *t;
    GuestThread* t = libc::adopt_current_thread();
    t->sigmask = ~0ull;  // signals are for the app's own threads
    return *t;
}
template <class... A>
uint64_t call(uint64_t function, A... args) {
    return function ? call_guest(guest_thread(), function, {static_cast<uint64_t>(args)...}) : 0;
}

// --- AMediaFormat ----------------------------------------------------------------------

struct Rect {
    int32_t left, top, right, bottom;
};
struct Format {
    using Value = std::variant<int32_t, int64_t, float, double, size_t, std::string, std::vector<uint8_t>, Rect>;
    std::map<std::string, Value> values;
    std::string text;  // of toString

    template <class T>
    const T* get(const char* name) const {
        const auto it = values.find(name ? name : "");
        return it == values.end() ? nullptr : std::get_if<T>(&it->second);
    }
    int32_t number(const char* name, int32_t otherwise = 0) const {
        if (const auto* v = get<int32_t>(name)) return *v;
        if (const auto* v = get<int64_t>(name)) return static_cast<int32_t>(*v);
        if (const auto* v = get<size_t>(name)) return static_cast<int32_t>(*v);
        return otherwise;
    }
};

Format* AMediaFormat_new_() { return new Format(); }
int AMediaFormat_delete_(Format* f) {
    delete f;
    return kOk;
}
template <class T>
bool get_value(Format* f, const char* name, T* out) {
    const T* v = f ? f->get<T>(name) : nullptr;
    if (v && out) *out = *v;
    return v != nullptr;
}
bool AMediaFormat_getInt32_(Format* f, const char* name, int32_t* out) { return get_value(f, name, out); }
bool AMediaFormat_getInt64_(Format* f, const char* name, int64_t* out) { return get_value(f, name, out); }
bool AMediaFormat_getFloat_(Format* f, const char* name, float* out) { return get_value(f, name, out); }
bool AMediaFormat_getDouble_(Format* f, const char* name, double* out) { return get_value(f, name, out); }
bool AMediaFormat_getSize_(Format* f, const char* name, size_t* out) { return get_value(f, name, out); }
bool AMediaFormat_getString_(Format* f, const char* name, const char** out) {
    const auto* v = f ? f->get<std::string>(name) : nullptr;
    if (v && out) *out = v->c_str();
    return v != nullptr;
}
bool AMediaFormat_getBuffer_(Format* f, const char* name, const void** data, size_t* size) {
    const auto* v = f ? f->get<std::vector<uint8_t>>(name) : nullptr;
    if (!v) return false;
    if (data) *data = v->data();
    if (size) *size = v->size();
    return true;
}
bool AMediaFormat_getRect_(Format* f, const char* name, int32_t* left, int32_t* top, int32_t* right, int32_t* bottom) {
    const auto* v = f ? f->get<Rect>(name) : nullptr;
    if (!v) return false;
    if (left) *left = v->left;
    if (top) *top = v->top;
    if (right) *right = v->right;
    if (bottom) *bottom = v->bottom;
    return true;
}
template <class T>
void set_value(Format* f, const char* name, T value) {
    if (f && name) f->values[name] = std::move(value);
}
void AMediaFormat_setInt32_(Format* f, const char* name, int32_t v) { set_value(f, name, v); }
void AMediaFormat_setInt64_(Format* f, const char* name, int64_t v) { set_value(f, name, v); }
void AMediaFormat_setFloat_(Format* f, const char* name, float v) { set_value(f, name, v); }
void AMediaFormat_setDouble_(Format* f, const char* name, double v) { set_value(f, name, v); }
void AMediaFormat_setSize_(Format* f, const char* name, size_t v) { set_value(f, name, v); }
void AMediaFormat_setString_(Format* f, const char* name, const char* v) { set_value(f, name, std::string(v ? v : "")); }
void AMediaFormat_setBuffer_(Format* f, const char* name, const uint8_t* data, size_t size) {
    set_value(f, name, data ? std::vector<uint8_t>(data, data + size) : std::vector<uint8_t>());
}
void AMediaFormat_setRect_(Format* f, const char* name, int32_t left, int32_t top, int32_t right, int32_t bottom) { set_value(f, name, Rect{left, top, right, bottom}); }
void AMediaFormat_clear_(Format* f) {
    if (f) f->values.clear();
}
int AMediaFormat_copy_(Format* to, const Format* from) {
    if (!to || !from) return kInvalidParameter;
    to->values = from->values;
    return kOk;
}
const char* AMediaFormat_toString_(Format* f) {
    if (!f) return nullptr;
    std::string out;
    for (const auto& [name, value] : f->values) {
        out += out.empty() ? "" : ", ";
        out += name + ": ";
        std::visit([&](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, std::string>) out += "string(" + v + ")";
            else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) out += "data(" + std::to_string(v.size()) + ")";
            else if constexpr (std::is_same_v<T, Rect>) out += "Rect(" + std::to_string(v.left) + ", " + std::to_string(v.top) + ", " + std::to_string(v.right) + ", " + std::to_string(v.bottom) + ")";
            else out += (std::is_same_v<T, int32_t> ? "int32(" : std::is_same_v<T, int64_t> ? "int64(" : std::is_same_v<T, float> ? "float(" : std::is_same_v<T, double> ? "double(" : "size(") + std::to_string(v) + ")";
        }, value);
    }
    f->text = std::move(out);
    return f->text.c_str();
}

// --- AMediaDataSource ----------------------------------------------------------------------

struct DataSource {
    uint64_t user = 0, read_at = 0, get_size = 0, close = 0;
    std::string uri;
};
DataSource* AMediaDataSource_new_() { return new DataSource(); }
DataSource* AMediaDataSource_newUri_(const char* uri, int, const char* const*) {
    if (!uri) return nullptr;
    auto* s = new DataSource();
    s->uri = uri;
    return s;
}
void AMediaDataSource_delete_(DataSource* s) { delete s; }
void AMediaDataSource_setUserdata_(DataSource* s, uint64_t v) { s->user = v; }
void AMediaDataSource_setReadAt_(DataSource* s, uint64_t v) { s->read_at = v; }
void AMediaDataSource_setGetSize_(DataSource* s, uint64_t v) { s->get_size = v; }
void AMediaDataSource_setClose_(DataSource* s, uint64_t v) { s->close = v; }
void AMediaDataSource_setGetAvailableSize_(DataSource*, uint64_t) {}
void AMediaDataSource_close_(DataSource* s) {
    if (s) call(s->close, s->user);
}

// The app's functions; called on the engine's threads.
class GuestSource final : public ByteSource {
public:
    GuestSource(const DataSource& source, uint64_t size) : source_(source), size_(size) {}
    uint64_t size() const override { return size_; }
    int64_t read(uint64_t at, void* to, uint64_t size) override {
        uint64_t done = 0;
        while (done < size) {
            const auto n = static_cast<int64_t>(call(source_.read_at, source_.user, at + done, reinterpret_cast<uint64_t>(to) + done, size - done));
            if (n <= 0) break;
            done += static_cast<uint64_t>(n);
        }
        return static_cast<int64_t>(done);
    }

private:
    const DataSource source_;
    const uint64_t size_;
};

// --- AMediaExtractor --------------------------------------------------------------------------

struct NdkExtractor {
    std::mutex lock;
    std::unique_ptr<Extractor> extractor;

    int opened(std::unique_ptr<Extractor> e, int64_t status) {
        std::lock_guard<std::mutex> held(lock);
        if (status != 0) return static_cast<int>(status);
        extractor = std::move(e);
        return kOk;
    }
};
#define EXTRACTOR(otherwise)                          \
    if (!x) return otherwise;                         \
    std::lock_guard<std::mutex> held(x->lock);        \
    Extractor* e = x->extractor.get();                \
    if (!e) return otherwise

NdkExtractor* AMediaExtractor_new_() { return new NdkExtractor(); }
int AMediaExtractor_delete_(NdkExtractor* x) {
    delete x;
    return kOk;
}
int AMediaExtractor_setDataSourceFd_(NdkExtractor* x, int fd, int64_t offset, int64_t length) {
    const auto file = std::dynamic_pointer_cast<HostFile>(fds().get(fd));
    if (!x || !file || !file->mappable() || offset < 0) return kInvalidParameter;
    auto e = std::make_unique<Extractor>();
    const int64_t status = e->open_file(file->host_path(), static_cast<uint64_t>(offset), length > 0 ? static_cast<uint64_t>(length) : 0);
    return x->opened(std::move(e), status);
}
int open_location(NdkExtractor* x, const std::string& location) {
    if (location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0) {
        auto e = std::make_unique<Extractor>();
        const int64_t status = e->open_url(std::wstring(location.begin(), location.end()));
        return x->opened(std::move(e), status);
    }
    const std::string path = location.rfind("file://", 0) == 0 ? location.substr(7) : location;
    const int64_t fd = do_syscall(guest_thread(), 56, static_cast<uint64_t>(static_cast<int64_t>(AT_FDCWD_)), reinterpret_cast<uint64_t>(path.c_str()), O_RDONLY_ | O_CLOEXEC_, 0, 0, 0);
    if (fd < 0) return kIo;
    const int status = AMediaExtractor_setDataSourceFd_(x, static_cast<int>(fd), 0, 0);
    do_syscall(guest_thread(), 57, static_cast<uint64_t>(fd), 0, 0, 0, 0, 0);
    return status;
}
int AMediaExtractor_setDataSource_(NdkExtractor* x, const char* location) { return x && location ? open_location(x, location) : kInvalidParameter; }
int AMediaExtractor_setDataSourceCustom_(NdkExtractor* x, const DataSource* source) {
    if (!x || !source) return kInvalidParameter;
    if (!source->uri.empty()) return open_location(x, source->uri);
    if (!source->read_at) return kInvalidParameter;
    const auto size = source->get_size ? static_cast<int64_t>(call(source->get_size, source->user)) : -1;
    auto e = std::make_unique<Extractor>();
    const int64_t status = e->open_source(std::make_shared<GuestSource>(*source, size >= 0 ? static_cast<uint64_t>(size) : uint64_t{1} << 40));
    return x->opened(std::move(e), status);
}
size_t AMediaExtractor_getTrackCount_(NdkExtractor* x) {
    EXTRACTOR(0);
    return e->track_count();
}
Format* AMediaExtractor_getTrackFormat_(NdkExtractor* x, size_t index) {
    EXTRACTOR(nullptr);
    const auto* t = e->track(index);
    if (!t) return nullptr;
    const TrackInfo& i = t->info;
    auto* f = new Format();
    f->values["mime"] = std::string(i.mime);
    f->values["track-id"] = static_cast<int32_t>(index + 1);
    f->values["language"] = std::string("und");
    if (i.duration_us > 0) f->values["durationUs"] = int64_t{i.duration_us};
    const auto positive = [&](const char* name, int32_t value) {
        if (value > 0) f->values[name] = value;
    };
    positive("width", i.width);
    positive("height", i.height);
    positive("sample-rate", i.sample_rate);
    positive("channel-count", i.channels);
    positive("max-input-size", i.max_input_size);
    positive("frame-rate", i.frame_rate);
    positive("bitrate", i.bit_rate);
    positive("is-adts", i.is_adts);
    positive("rotation-degrees", i.rotation);
    if (!std::strcmp(i.mime, "audio/raw")) f->values["pcm-encoding"] = int32_t{2};
    for (size_t c = 0; c < t->csd.size(); ++c) f->values["csd-" + std::to_string(c)] = t->csd[c];
    return f;
}
Format* AMediaExtractor_getFileFormat_(NdkExtractor* x) {
    EXTRACTOR(nullptr);
    auto* f = new Format();
    f->values["mime"] = e->file_format();
    return f;
}
int select_track(NdkExtractor* x, size_t index, bool on) {
    EXTRACTOR(kInvalidObject);
    return index < e->track_count() ? static_cast<int>(e->select(index, on)) : kInvalidParameter;
}
int AMediaExtractor_selectTrack_(NdkExtractor* x, size_t index) { return select_track(x, index, true); }
int AMediaExtractor_unselectTrack_(NdkExtractor* x, size_t index) { return select_track(x, index, false); }
int64_t AMediaExtractor_readSampleData_(NdkExtractor* x, uint8_t* to, size_t capacity) {
    EXTRACTOR(-1);
    if (!e->current() || e->sample().size() > capacity) return -1;
    std::memcpy(to, e->sample().data(), e->sample().size());
    return static_cast<int64_t>(e->sample().size());
}
uint32_t AMediaExtractor_getSampleFlags_(NdkExtractor* x) {
    EXTRACTOR(~0u);
    return e->current() ? static_cast<uint32_t>(e->sample_flags()) : ~0u;
}
int AMediaExtractor_getSampleTrackIndex_(NdkExtractor* x) {
    EXTRACTOR(-1);
    return e->current() ? e->sample_track() : -1;
}
int64_t AMediaExtractor_getSampleTime_(NdkExtractor* x) {
    EXTRACTOR(-1);
    return e->current() ? e->time_us() : -1;
}
int64_t AMediaExtractor_getSampleSize_(NdkExtractor* x) {
    EXTRACTOR(-1);
    return e->current() ? static_cast<int64_t>(e->sample().size()) : -1;
}
bool AMediaExtractor_advance_(NdkExtractor* x) {
    EXTRACTOR(false);
    return e->advance();
}
int AMediaExtractor_seekTo_(NdkExtractor* x, int64_t time_us, int mode) {
    EXTRACTOR(kInvalidObject);
    if (mode < 0 || mode > 2) return kInvalidParameter;
    return static_cast<int>(e->seek(time_us, mode));
}
int64_t AMediaExtractor_getCachedDuration_(NdkExtractor*) { return -1; }
int AMediaExtractor_getSampleFormat_(NdkExtractor* x, Format* f) {
    EXTRACTOR(kInvalidObject);
    if (!f) return kInvalidParameter;
    f->values["timeUs"] = e->current() ? e->time_us() : int64_t{-1};
    return kOk;
}
uint64_t none() { return 0; }

// --- AMediaCodec -------------------------------------------------------------------------------

struct AsyncCallbacks {  // guest functions
    uint64_t input = 0, output = 0, format = 0, error = 0;
};
struct NdkCodec {
    std::shared_ptr<CodecSession> session;
    std::string mime;
    Format input;
    bool video = false;
    AsyncCallbacks callbacks;
    uint64_t user = 0, rendered = 0, rendered_user = 0;
    std::thread events;
    int64_t times[64] = {};
};
struct BufferInfo {
    int32_t offset, size;
    int64_t time_us;
    uint32_t flags;
};

NdkCodec* create_codec(const char* mime) {
    auto session = CodecSession::create(mime ? mime : "");
    if (!session) return nullptr;
    auto* c = new NdkCodec();
    c->session = std::move(session);
    c->mime = mime;
    c->video = c->session->video();
    return c;
}
NdkCodec* AMediaCodec_createDecoderByType_(const char* mime) { return create_codec(mime); }
NdkCodec* AMediaCodec_createCodecByName_(const char* name) {
    // The names MediaCodecInfo gives.
    for (const Mime& m : kMimes) {
        std::string type = m.mime;
        type = type.substr(type.find('/') + 1);
        if (const size_t vendor = type.find("x-vnd.on2."); vendor == 0) type = type.substr(10);
        if (name && name == "c2.axrb." + type + ".decoder") return create_codec(m.mime);
    }
    return nullptr;
}
void end_events(NdkCodec* c) {
    if (!c->events.joinable()) return;
    if (c->events.get_id() == std::this_thread::get_id()) c->events.detach();
    else c->events.join();
}
int AMediaCodec_delete_(NdkCodec* c) {
    if (!c) return kInvalidObject;
    c->session->release();
    end_events(c);
    delete c;
    return kOk;
}
int AMediaCodec_configure_(NdkCodec* c, const Format* f, uint64_t window, uint64_t crypto, uint32_t flags) {
    if (!c || !f) return kInvalidParameter;
    if (crypto || (flags & 1)) return kUnsupported;
    CodecSettings s;
    s.width = f->number("width"), s.height = f->number("height");
    s.sample_rate = f->number("sample-rate"), s.channels = f->number("channel-count");
    s.max_input_size = f->number("max-input-size"), s.adts = f->number("is-adts") != 0;
    for (int i = 0;; ++i) {
        const auto* csd = f->get<std::vector<uint8_t>>(("csd-" + std::to_string(i)).c_str());
        if (!csd) break;
        s.csd.push_back(*csd);
    }
    if (const NativeWindowHle* w = native_window(window)) s.surface = w->handle;
    s.async = c->callbacks.input != 0;
    if (!c->session->configure(s)) return kUnknown;
    c->input.values = f->values;
    return kOk;
}
Format* output_format(NdkCodec* c) {
    const OutputFormat o = c->session->output_format();
    auto* f = new Format();
    if (c->video) {
        f->values = {{"mime", std::string("video/raw")}, {"width", o.width}, {"height", o.height}, {"stride", o.stride}, {"slice-height", o.slice_height},
                     {"color-format", o.color_format}, {"crop", Rect{o.crop_left, o.crop_top, o.crop_right, o.crop_bottom}}};
        if (const int32_t rotation = c->input.number("rotation-degrees")) f->values["rotation-degrees"] = rotation;
    } else {
        f->values = {{"mime", std::string("audio/raw")}, {"sample-rate", o.sample_rate}, {"channel-count", o.channels}, {"pcm-encoding", o.pcm_encoding}};
    }
    return f;
}
void deliver_events(NdkCodec* c) {
    const auto session = c->session;
    GuestThread& t = guest_thread();
    const auto codec = reinterpret_cast<uint64_t>(c);
    for (;;) {
        const auto e = session->next_event();
        switch (e.kind) {
            case CodecSession::Event::kInput: call_guest(t, c->callbacks.input, {codec, c->user, static_cast<uint64_t>(e.index)}); break;
            case CodecSession::Event::kOutput: {
                BufferInfo info{e.info.offset, e.info.size, e.info.time_us, static_cast<uint32_t>(e.info.flags)};
                c->times[e.index] = info.time_us;
                call_guest(t, c->callbacks.output, {codec, c->user, static_cast<uint64_t>(e.index), reinterpret_cast<uint64_t>(&info)});
                break;
            }
            case CodecSession::Event::kFormat: call_guest(t, c->callbacks.format, {codec, c->user, reinterpret_cast<uint64_t>(output_format(c))}); break;  // the app's to delete
            case CodecSession::Event::kError: call_guest(t, c->callbacks.error, {codec, c->user, static_cast<uint64_t>(static_cast<int64_t>(kUnknown)), 0, reinterpret_cast<uint64_t>("cannot decode")}); break;
            default: return;
        }
    }
}
int AMediaCodec_start_(NdkCodec* c) {
    if (!c) return kInvalidObject;
    if (!c->session->start()) return kInvalidOperation;
    if (c->callbacks.input && !c->events.joinable())
        c->events = std::thread([c] {
            deliver_events(c);
            libc::release_adopted_thread();
        });
    return kOk;
}
int AMediaCodec_stop_(NdkCodec* c) {
    if (!c) return kInvalidObject;
    const bool stopped = c->session->stop();
    end_events(c);
    return stopped ? kOk : kInvalidOperation;
}
int AMediaCodec_flush_(NdkCodec* c) { return !c ? kInvalidObject : c->session->flush() ? kOk : kInvalidOperation; }
uint8_t* AMediaCodec_getInputBuffer_(NdkCodec* c, size_t index, size_t* size) { return c ? c->session->input_buffer(static_cast<int>(index), size) : nullptr; }
uint8_t* AMediaCodec_getOutputBuffer_(NdkCodec* c, size_t index, size_t* size) { return c ? c->session->output_buffer(static_cast<int>(index), size) : nullptr; }
int64_t AMediaCodec_dequeueInputBuffer_(NdkCodec* c, int64_t timeout_us) {
    if (!c) return kInvalidObject;
    const int index = c->session->dequeue_input(timeout_us);
    return index < 0 && c->session->failed() ? int64_t{kUnknown} : index;
}
int AMediaCodec_queueInputBuffer_(NdkCodec* c, size_t index, int64_t offset, size_t size, uint64_t time_us, uint32_t flags) {
    if (!c) return kInvalidObject;
    return offset >= 0 && c->session->queue_input(static_cast<int>(index), static_cast<size_t>(offset), size, static_cast<int64_t>(time_us), static_cast<int32_t>(flags)) ? kOk : kInvalidOperation;
}
int64_t AMediaCodec_dequeueOutputBuffer_(NdkCodec* c, BufferInfo* info, int64_t timeout_us) {
    if (!c) return kInvalidObject;
    CodecSession::BufferInfo b;
    const int index = c->session->dequeue_output(&b, timeout_us);
    if (index == CodecSession::kTryAgain && c->session->failed()) return kUnknown;
    if (index >= 0) {
        if (info) *info = {b.offset, b.size, b.time_us, static_cast<uint32_t>(b.flags)};
        c->times[index] = b.time_us;
    }
    return index;
}
int release_output(NdkCodec* c, size_t index, bool render, int64_t show_at_ns) {
    if (!c) return kInvalidObject;
    const int64_t time = index < std::size(c->times) ? c->times[index] : 0;
    if (!c->session->release_output(static_cast<int>(index), render, show_at_ns)) return kInvalidOperation;
    if (render && c->rendered) call(c->rendered, reinterpret_cast<uint64_t>(c), c->rendered_user, time, std::max(show_at_ns, monotonic_ns()));
    return kOk;
}
int AMediaCodec_releaseOutputBuffer_(NdkCodec* c, size_t index, bool render) { return release_output(c, index, render, 0); }
int AMediaCodec_releaseOutputBufferAtTime_(NdkCodec* c, size_t index, int64_t time_ns) { return release_output(c, index, true, time_ns); }
Format* AMediaCodec_getOutputFormat_(NdkCodec* c) { return c ? output_format(c) : nullptr; }
Format* AMediaCodec_getBufferFormat_(NdkCodec* c, size_t) { return c ? output_format(c) : nullptr; }
Format* AMediaCodec_getInputFormat_(NdkCodec* c) { return c ? new Format(c->input) : nullptr; }
int AMediaCodec_setOutputSurface_(NdkCodec* c, uint64_t window) {
    if (!c) return kInvalidObject;
    const NativeWindowHle* w = native_window(window);
    return w && c->session->set_surface(w->handle) ? kOk : kInvalidParameter;
}
int AMediaCodec_setParameters_(NdkCodec* c, const Format*) { return c ? kOk : kInvalidObject; }
int AMediaCodec_getName_(NdkCodec* c, char** out) {
    if (!c || !out) return kInvalidParameter;
    std::string type = c->mime.substr(c->mime.find('/') + 1);
    if (type.rfind("x-vnd.on2.", 0) == 0) type = type.substr(10);
    *out = libc::gstrdup(("c2.axrb." + type + ".decoder").c_str());
    return kOk;
}
void AMediaCodec_releaseName_(NdkCodec*, char* name) { libc::gfree(name); }
int AMediaCodec_setAsyncNotifyCallback_(NdkCodec* c, const AsyncCallbacks* callbacks, uint64_t user) {
    if (!c) return kInvalidObject;
    c->callbacks = callbacks ? *callbacks : AsyncCallbacks{};
    c->user = user;
    return kOk;
}
int AMediaCodec_setOnFrameRenderedCallback_(NdkCodec* c, uint64_t callback, uint64_t user) {
    if (!c) return kInvalidObject;
    c->rendered = callback;
    c->rendered_user = user;
    return kOk;
}
int unsupported() { return kUnsupported; }
int succeed() { return kOk; }
bool action_recoverable(int32_t) { return false; }
bool action_transient(int32_t) { return false; }

// Encrypted samples' layout: kept for the app, never used.
struct CryptoInfo {
    int count;
    uint8_t key[16], iv[16];
    int mode;
    std::vector<size_t> clear, encrypted;
};
CryptoInfo* AMediaCodecCryptoInfo_new_(int count, const uint8_t* key, const uint8_t* iv, int mode, const size_t* clear, const size_t* encrypted) {
    if (count < 0 || !key || !iv || !clear || !encrypted) return nullptr;
    auto* i = new CryptoInfo{count, {}, {}, mode, {clear, clear + count}, {encrypted, encrypted + count}};
    std::memcpy(i->key, key, 16);
    std::memcpy(i->iv, iv, 16);
    return i;
}
int AMediaCodecCryptoInfo_delete_(CryptoInfo* i) {
    delete i;
    return kOk;
}
size_t AMediaCodecCryptoInfo_getNumSubSamples_(const CryptoInfo* i) { return i ? static_cast<size_t>(i->count) : 0; }
int AMediaCodecCryptoInfo_getMode_(const CryptoInfo* i) { return i ? i->mode : 0; }
int AMediaCodecCryptoInfo_getKey_(const CryptoInfo* i, uint8_t* out) { return i && out ? std::memcpy(out, i->key, 16), kOk : kInvalidObject; }
int AMediaCodecCryptoInfo_getIV_(const CryptoInfo* i, uint8_t* out) { return i && out ? std::memcpy(out, i->iv, 16), kOk : kInvalidObject; }
int AMediaCodecCryptoInfo_getClearBytes_(const CryptoInfo* i, size_t* out) { return i && out ? std::copy(i->clear.begin(), i->clear.end(), out), kOk : kInvalidObject; }
int AMediaCodecCryptoInfo_getEncryptedBytes_(const CryptoInfo* i, size_t* out) { return i && out ? std::copy(i->encrypted.begin(), i->encrypted.end(), out), kOk : kInvalidObject; }
int AMediaCodec_queueSecureInputBuffer_(NdkCodec* c, size_t index, int64_t offset, const CryptoInfo* i, uint64_t time_us, uint32_t flags) {
    if (!c || !i) return kInvalidObject;
    size_t size = 0;
    for (int s = 0; s < i->count; ++s) {
        if (i->encrypted[s] && i->mode) return kUnsupported;
        size += i->clear[s] + i->encrypted[s];
    }
    return AMediaCodec_queueInputBuffer_(c, index, offset, size, time_us, flags);
}

// --- AImageReader and AImage -----------------------------------------------------------------------

enum ImageFormat : int32_t { kRgba = 1, kRgbx = 2, kPrivate = 0x22, kYuv = 0x23 };

struct ImageListener {
    uint64_t context, function;
};
struct ImageReader {
    int32_t width, height, format, max_images;
    uint64_t surface = 0;  // global reference
    uint64_t window = 0, handle = 0;
    std::shared_ptr<PictureQueue> queue;

    // The listener is called on a thread of the reader's own, as documented.
    std::mutex lock;
    std::condition_variable changed;
    ImageListener listener{};
    int arrived = 0, held = 0;
    bool quit = false, calling = false, gone = false;
    std::thread thread;
};
struct ImageHle {
    ImageReader* reader;
    PicturePtr picture;
    std::vector<uint8_t> rgba;
    HardwareBufferHle* buffer = nullptr;

    bool yuv() const { return reader->format != kRgba && reader->format != kRgbx && picture->format == Picture::Format::kNv12; }
};

void tell_images(ImageReader* r) {
    std::unique_lock<std::mutex> held(r->lock);
    for (;;) {
        r->changed.wait(held, [&] { return r->quit || r->arrived > 0; });
        if (r->quit) return;
        --r->arrived;
        const ImageListener listener = r->listener;
        if (!listener.function) continue;
        r->calling = true;
        held.unlock();
        call(listener.function, listener.context, reinterpret_cast<uint64_t>(r));
        held.lock();
        r->calling = false;
        r->changed.notify_all();
    }
}

int AImageReader_newWithUsage_(int32_t width, int32_t height, int32_t format, uint64_t, int32_t max_images, ImageReader** out) {
    if (width < 1 || height < 1 || max_images < 1 || !out) return kInvalidParameter;
    JNIEnv* env = jni::host_env();
    if (!env) return kUnknown;
    auto r = std::make_unique<ImageReader>();
    r->width = width, r->height = height, r->format = format, r->max_images = max_images;
    jobject surface = surface_new(env, "AImageReader", width, height);
    if (!surface) return kUnknown;
    r->surface = reinterpret_cast<uint64_t>(env->NewGlobalRef(surface));
    r->handle = surface_handle(env, surface);
    r->window = native_window_open(env, surface);
    env->DeleteLocalRef(surface);
    r->queue = std::make_shared<PictureQueue>(static_cast<size_t>(max_images));
    surface_set_queue(r->handle, r->queue);
    *out = r.release();
    return kOk;
}
int AImageReader_new_(int32_t width, int32_t height, int32_t format, int32_t max_images, ImageReader** out) { return AImageReader_newWithUsage_(width, height, format, 0, max_images, out); }
int AImageReader_newWithDataSpace_(int32_t width, int32_t height, uint64_t usage, int32_t max_images, uint32_t format, int32_t, ImageReader** out) {
    return AImageReader_newWithUsage_(width, height, static_cast<int32_t>(format), usage, max_images, out);
}
void AImageReader_delete_(ImageReader* r) {
    if (!r) return;
    surface_set_queue(r->handle, nullptr);
    r->queue->close();
    r->queue->set_listener({});
    {
        std::lock_guard<std::mutex> held(r->lock);
        r->quit = true;
        r->changed.notify_all();
    }
    if (r->thread.joinable()) {
        if (r->thread.get_id() == std::this_thread::get_id()) r->thread.detach();
        else r->thread.join();
    }
    native_window_release(r->window);
    if (JNIEnv* env = jni::host_env()) {
        const auto surface = reinterpret_cast<jobject>(r->surface);
        surface_free(env, surface);
        env->DeleteGlobalRef(surface);
    }
    // Images the app still holds keep the reader's memory, not its function.
    std::unique_lock<std::mutex> held(r->lock);
    r->gone = true;
    const bool last = r->held == 0;
    held.unlock();
    if (last) delete r;
}
int AImageReader_getWindow_(ImageReader* r, uint64_t* out) {
    if (!r || !out) return kInvalidParameter;
    *out = r->window;
    return kOk;
}
template <int32_t ImageReader::*Member>
int reader_number(const ImageReader* r, int32_t* out) {
    if (!r || !out) return kInvalidParameter;
    *out = r->*Member;
    return kOk;
}
int acquire_image(ImageReader* r, ImageHle** out, bool latest) {
    if (!r || !out) return kInvalidParameter;
    *out = nullptr;
    std::lock_guard<std::mutex> held(r->lock);
    if (r->held >= r->max_images) return kMaxImages;
    auto picture = latest ? r->queue->latest(INT64_MAX) : r->queue->next();
    if (!picture) return kNoBuffer;
    ++r->held;
    *out = new ImageHle{r, std::move(picture)};
    return kOk;
}
int AImageReader_acquireNextImage_(ImageReader* r, ImageHle** out) { return acquire_image(r, out, false); }
int AImageReader_acquireLatestImage_(ImageReader* r, ImageHle** out) { return acquire_image(r, out, true); }
int AImageReader_acquireNextImageAsync_(ImageReader* r, ImageHle** out, int* fence) {
    if (fence) *fence = -1;  // ready
    return acquire_image(r, out, false);
}
int AImageReader_acquireLatestImageAsync_(ImageReader* r, ImageHle** out, int* fence) {
    if (fence) *fence = -1;
    return acquire_image(r, out, true);
}
int AImageReader_setImageListener_(ImageReader* r, const ImageListener* listener) {
    if (!r) return kInvalidParameter;
    {
        std::unique_lock<std::mutex> held(r->lock);
        r->listener = listener ? *listener : ImageListener{};
        if (r->thread.get_id() != std::this_thread::get_id()) r->changed.wait(held, [&] { return !r->calling; });
        if (listener && !r->thread.joinable())
            r->thread = std::thread([r] {
                tell_images(r);
                libc::release_adopted_thread();
            });
    }
    r->queue->set_listener([r] {
        std::lock_guard<std::mutex> held(r->lock);
        ++r->arrived;
        r->changed.notify_all();
    });
    return kOk;
}

void AImage_delete_(ImageHle* i) {
    if (!i) return;
    if (i->buffer) i->buffer->release();
    ImageReader* r = i->reader;
    delete i;
    std::unique_lock<std::mutex> held(r->lock);
    const bool last = --r->held == 0 && r->gone;
    held.unlock();
    if (last) delete r;
}
void AImage_deleteAsync_(ImageHle* i, int fence) {
    if (fence >= 0) do_syscall(guest_thread(), 57, static_cast<uint64_t>(fence), 0, 0, 0, 0, 0);
    AImage_delete_(i);
}
int AImage_getWidth_(const ImageHle* i, int32_t* out) {
    if (!i || !out) return kInvalidParameter;
    *out = static_cast<int32_t>(i->yuv() ? i->picture->width : i->picture->crop_width);
    return kOk;
}
int AImage_getHeight_(const ImageHle* i, int32_t* out) {
    if (!i || !out) return kInvalidParameter;
    *out = static_cast<int32_t>(i->yuv() ? i->picture->height : i->picture->crop_height);
    return kOk;
}
int AImage_getFormat_(const ImageHle* i, int32_t* out) {
    if (!i || !out) return kInvalidParameter;
    *out = i->reader->format;
    return kOk;
}
int AImage_getCropRect_(const ImageHle* i, Rect* out) {
    if (!i || !out) return kInvalidParameter;
    const Picture& p = *i->picture;
    const auto x = static_cast<int32_t>(i->yuv() ? p.crop_x : 0), y = static_cast<int32_t>(i->yuv() ? p.crop_y : 0);
    *out = {x, y, x + static_cast<int32_t>(p.crop_width), y + static_cast<int32_t>(p.crop_height)};
    return kOk;
}
int AImage_getTimestamp_(const ImageHle* i, int64_t* out) {
    if (!i || !out) return kInvalidParameter;
    *out = i->picture->show_at_ns ? i->picture->show_at_ns : i->picture->time_us * 1000;
    return kOk;
}
int AImage_getNumberOfPlanes_(const ImageHle* i, int32_t* out) {
    if (!i || !out) return kInvalidParameter;
    *out = i->reader->format == kPrivate ? 0 : i->yuv() ? 3 : 1;
    return kOk;
}
struct PlaneView {
    uint8_t* data = nullptr;
    int32_t size = 0, pixel = 0, row = 0;
};
PlaneView plane_of(ImageHle* i, int index) {
    if (!i || index < 0 || i->reader->format == kPrivate) return {};
    const Picture& p = *i->picture;
    if (!i->yuv()) {
        if (index > 0) return {};
        const size_t row = size_t{4} * p.crop_width;
        if (i->rgba.empty()) {
            i->rgba.resize(row * p.crop_height);
            picture_to_rgba(p, i->rgba.data(), row);
        }
        return {i->rgba.data(), static_cast<int32_t>(i->rgba.size()), 4, static_cast<int32_t>(row)};
    }
    if (index > 2) return {};
    auto* base = const_cast<uint8_t*>(p.bytes.data());
    const auto luma = static_cast<int32_t>(p.width * p.height), row = static_cast<int32_t>((p.width + 1) / 2 * 2);
    if (index == 0) return {base, luma, 1, static_cast<int32_t>(p.width)};
    return {base + luma + index - 1, row * static_cast<int32_t>((p.height + 1) / 2) - 1, 2, row};
}
int AImage_getPlanePixelStride_(ImageHle* i, int index, int32_t* out) {
    const PlaneView v = plane_of(i, index);
    if (!v.data || !out) return kInvalidParameter;
    *out = v.pixel;
    return kOk;
}
int AImage_getPlaneRowStride_(ImageHle* i, int index, int32_t* out) {
    const PlaneView v = plane_of(i, index);
    if (!v.data || !out) return kInvalidParameter;
    *out = v.row;
    return kOk;
}
int AImage_getPlaneData_(ImageHle* i, int index, uint8_t** data, int32_t* size) {
    const PlaneView v = plane_of(i, index);
    if (!v.data || !data) return kInvalidParameter;
    *data = v.data;
    if (size) *size = v.size;
    return kOk;
}
int AImage_getHardwareBuffer_(ImageHle* i, uint64_t* out) {
    if (!i || !out) return kInvalidParameter;
    if (!i->buffer) i->buffer = i->reader->queue->buffers()->take(i->picture, i->reader->format == kYuv);
    *out = reinterpret_cast<uint64_t>(i->buffer);
    return i->buffer ? kOk : kUnsupported;
}
int AImage_getDataSpace_(const ImageHle* i, int32_t* out) {
    if (!i || !out) return kInvalidParameter;
    *out = 0;
    return kOk;
}

struct Key {
    const char *symbol, *text;
};
constexpr Key kKeys[] = {
#include "../generated/media_keys.inc"
};

}  // namespace

void register_libmediandk() {
    HostLibrary& lib = host_library("libmediandk.so");
    constexpr auto R = HostCallMode::RunLoop;  // waits, or calls the app
    for (const Key& key : kKeys) *reinterpret_cast<uint64_t*>(lib.data(key.symbol, 8, 8)) = reinterpret_cast<uint64_t>(key.text);

#define EXPORT(name, ...) lib.fn<&name##_>(#name, ##__VA_ARGS__)
    EXPORT(AMediaFormat_new);
    EXPORT(AMediaFormat_delete);
    EXPORT(AMediaFormat_toString);
    EXPORT(AMediaFormat_getInt32);
    EXPORT(AMediaFormat_getInt64);
    EXPORT(AMediaFormat_getFloat);
    EXPORT(AMediaFormat_getDouble);
    EXPORT(AMediaFormat_getSize);
    EXPORT(AMediaFormat_getString);
    EXPORT(AMediaFormat_getBuffer);
    EXPORT(AMediaFormat_getRect);
    EXPORT(AMediaFormat_setInt32);
    EXPORT(AMediaFormat_setInt64);
    EXPORT(AMediaFormat_setFloat);
    EXPORT(AMediaFormat_setDouble);
    EXPORT(AMediaFormat_setSize);
    EXPORT(AMediaFormat_setString);
    EXPORT(AMediaFormat_setBuffer);
    EXPORT(AMediaFormat_setRect);
    EXPORT(AMediaFormat_clear);
    EXPORT(AMediaFormat_copy);

    EXPORT(AMediaDataSource_new);
    EXPORT(AMediaDataSource_newUri);
    EXPORT(AMediaDataSource_delete);
    EXPORT(AMediaDataSource_setUserdata);
    EXPORT(AMediaDataSource_setReadAt);
    EXPORT(AMediaDataSource_setGetSize);
    EXPORT(AMediaDataSource_setClose);
    EXPORT(AMediaDataSource_setGetAvailableSize);
    EXPORT(AMediaDataSource_close, R);

    EXPORT(AMediaExtractor_new);
    EXPORT(AMediaExtractor_delete, R);
    EXPORT(AMediaExtractor_setDataSourceFd, R);
    EXPORT(AMediaExtractor_setDataSource, R);
    EXPORT(AMediaExtractor_setDataSourceCustom, R);
    EXPORT(AMediaExtractor_getTrackCount);
    EXPORT(AMediaExtractor_getTrackFormat);
    EXPORT(AMediaExtractor_getFileFormat);
    EXPORT(AMediaExtractor_selectTrack);
    EXPORT(AMediaExtractor_unselectTrack);
    EXPORT(AMediaExtractor_readSampleData, R);
    EXPORT(AMediaExtractor_getSampleFlags, R);
    EXPORT(AMediaExtractor_getSampleTrackIndex, R);
    EXPORT(AMediaExtractor_getSampleTime, R);
    EXPORT(AMediaExtractor_getSampleSize, R);
    EXPORT(AMediaExtractor_advance, R);
    EXPORT(AMediaExtractor_seekTo);
    EXPORT(AMediaExtractor_getCachedDuration);
    EXPORT(AMediaExtractor_getSampleFormat, R);
    lib.fn<&none>("AMediaExtractor_getPsshInfo");
    lib.fn<&none>("AMediaExtractor_getSampleCryptoInfo");

    EXPORT(AMediaCodec_createDecoderByType);
    EXPORT(AMediaCodec_createCodecByName);
    lib.fn<&none>("AMediaCodec_createEncoderByType");
    EXPORT(AMediaCodec_delete, R);
    EXPORT(AMediaCodec_configure, R);
    EXPORT(AMediaCodec_start, R);
    EXPORT(AMediaCodec_stop, R);
    EXPORT(AMediaCodec_flush, R);
    EXPORT(AMediaCodec_getInputBuffer);
    EXPORT(AMediaCodec_getOutputBuffer);
    EXPORT(AMediaCodec_dequeueInputBuffer, R);
    EXPORT(AMediaCodec_queueInputBuffer);
    EXPORT(AMediaCodec_queueSecureInputBuffer);
    EXPORT(AMediaCodec_dequeueOutputBuffer, R);
    EXPORT(AMediaCodec_releaseOutputBuffer, R);
    EXPORT(AMediaCodec_releaseOutputBufferAtTime, R);
    EXPORT(AMediaCodec_getOutputFormat);
    EXPORT(AMediaCodec_getBufferFormat);
    EXPORT(AMediaCodec_getInputFormat);
    EXPORT(AMediaCodec_setOutputSurface);
    EXPORT(AMediaCodec_setParameters);
    EXPORT(AMediaCodec_getName);
    EXPORT(AMediaCodec_releaseName);
    EXPORT(AMediaCodec_setAsyncNotifyCallback);
    EXPORT(AMediaCodec_setOnFrameRenderedCallback);
    lib.fn<&unsupported>("AMediaCodec_createInputSurface");
    lib.fn<&unsupported>("AMediaCodec_createPersistentInputSurface");
    lib.fn<&unsupported>("AMediaCodec_setInputSurface");
    lib.fn<&unsupported>("AMediaCodec_signalEndOfInputStream");
    lib.fn<&succeed>("AMediaCodec_releaseCrypto");
    lib.fn<&action_recoverable>("AMediaCodecActionCode_isRecoverable");
    lib.fn<&action_transient>("AMediaCodecActionCode_isTransient");
    EXPORT(AMediaCodecCryptoInfo_new);
    EXPORT(AMediaCodecCryptoInfo_delete);
    EXPORT(AMediaCodecCryptoInfo_getNumSubSamples);
    EXPORT(AMediaCodecCryptoInfo_getMode);
    EXPORT(AMediaCodecCryptoInfo_getKey);
    EXPORT(AMediaCodecCryptoInfo_getIV);
    EXPORT(AMediaCodecCryptoInfo_getClearBytes);
    EXPORT(AMediaCodecCryptoInfo_getEncryptedBytes);
    lib.fn<&succeed>("AMediaCodecCryptoInfo_setPattern");

    EXPORT(AImageReader_new);
    EXPORT(AImageReader_newWithUsage);
    EXPORT(AImageReader_newWithDataSpace);
    EXPORT(AImageReader_delete, R);
    EXPORT(AImageReader_getWindow);
    lib.fn<&reader_number<&ImageReader::width>>("AImageReader_getWidth");
    lib.fn<&reader_number<&ImageReader::height>>("AImageReader_getHeight");
    lib.fn<&reader_number<&ImageReader::format>>("AImageReader_getFormat");
    lib.fn<&reader_number<&ImageReader::max_images>>("AImageReader_getMaxImages");
    EXPORT(AImageReader_acquireNextImage);
    EXPORT(AImageReader_acquireLatestImage);
    EXPORT(AImageReader_acquireNextImageAsync);
    EXPORT(AImageReader_acquireLatestImageAsync);
    EXPORT(AImageReader_setImageListener, R);
    lib.fn<&succeed>("AImageReader_setBufferRemovedListener");
    EXPORT(AImage_delete);
    EXPORT(AImage_deleteAsync, R);
    EXPORT(AImage_getWidth);
    EXPORT(AImage_getHeight);
    EXPORT(AImage_getFormat);
    EXPORT(AImage_getCropRect);
    EXPORT(AImage_getTimestamp);
    EXPORT(AImage_getNumberOfPlanes);
    EXPORT(AImage_getPlanePixelStride);
    EXPORT(AImage_getPlaneRowStride);
    EXPORT(AImage_getPlaneData);
    EXPORT(AImage_getHardwareBuffer);
    EXPORT(AImage_getDataSpace);
#undef EXPORT

    // No scheme of content protection is there, no encoder and no muxer.
    lib.fn<&none>("AMediaCrypto_isCryptoSchemeSupported");
    lib.fn<&none>("AMediaCrypto_requiresSecureDecoderComponent");
    lib.fn<&none>("AMediaCrypto_new");
    lib.fn<&none>("AMediaCrypto_delete");
    lib.fn<&none>("AMediaDrm_isCryptoSchemeSupported");
    lib.fn<&none>("AMediaDrm_createByUUID");
    lib.fn<&none>("AMediaDrm_release");
    lib.fn<&none>("AMediaMuxer_new");
    lib.set_resolver([](const std::string& name) -> uint64_t {
        if (name.rfind("AMediaDrm_", 0) != 0 && name.rfind("AMediaMuxer_", 0) != 0) return 0;
        static const uint64_t refuse = host_trampoline("mediandk:unsupported", bind<&unsupported>(), HostCallMode::InJit);
        return refuse;
    });
}

}  // namespace axrb::hle
