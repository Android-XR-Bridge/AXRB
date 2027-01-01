#include "hardware_buffer.h"

#include "surface_queue.h"

#include "../../files.h"
#include "../../linux_sockets.h"
#include "../hle.h"
#include "../jni_bridge.h"
#include "../jni_util.h"
#include "../libc.h"

#include <set>

namespace axrb::hle {

namespace {

std::mutex g_lock;
std::set<uint64_t>& live() {
    static auto& all = *new std::set<uint64_t>();
    return all;
}

// Bytes per pixel, 0 for what is not made of pixels.
uint32_t pixel_bytes(uint32_t format) {
    switch (format) {
        case kFormatRgba8: case kFormatRgbx8: case kFormatRgb10a2: case kFormatD24: case kFormatD24S8: case kFormatD32F: return 4;
        case kFormatRgb8: return 3;
        case kFormatRgb565Buffer: case kFormatD16: return 2;
        case kFormatRgbaF16: case kFormatD32FS8: return 8;
        case kFormatS8: case kFormatR8: case kFormatYuv420: case kFormatBlob: return 1;
        default: return 0;
    }
}

}  // namespace

bool HardwareBufferHle::supported(uint32_t format) { return pixel_bytes(format) != 0; }

HardwareBufferHle::HardwareBufferHle(const HardwareBufferDesc& desc) : desc_(desc), id_([] {
    static std::atomic<uint64_t> last{0};
    return ++last;
}()) {
    // Graphics memory has aligned rows; code that ignores the stride should find out here as well.
    desc_.stride = desc.format == kFormatBlob ? desc.width : (desc.width + 63) & ~63u;
    size_t size = size_t{desc_.stride} * desc.height * pixel_bytes(desc.format);
    if (desc.format == kFormatYuv420) size += size_t{desc_.stride} * ((desc.height + 1) / 2);
    bytes_.resize(size * desc.layers + 64);
}

size_t HardwareBufferHle::row_bytes() const { return size_t{desc_.stride} * pixel_bytes(desc_.format); }

HardwareBufferHle* HardwareBufferHle::create(const HardwareBufferDesc& desc) {
    if (!desc.width || !desc.height || !desc.layers || !supported(desc.format)) return nullptr;
    if (uint64_t{desc.width} * desc.height * desc.layers > uint64_t{1} << 30) return nullptr;
    auto* b = new HardwareBufferHle(desc);
    std::lock_guard<std::mutex> held(g_lock);
    live().insert(reinterpret_cast<uint64_t>(b));
    return b;
}

HardwareBufferHle* HardwareBufferHle::at(uint64_t address) {
    std::lock_guard<std::mutex> held(g_lock);
    return live().count(address) ? reinterpret_cast<HardwareBufferHle*>(address) : nullptr;
}

void HardwareBufferHle::release() {
    if (refs_.fetch_sub(1) != 1) return;
    {
        std::lock_guard<std::mutex> held(g_lock);
        live().erase(reinterpret_cast<uint64_t>(this));
    }
    delete this;
}

uint8_t* HardwareBufferHle::bytes() {
    std::lock_guard<std::mutex> held(lock_);
    if (copied_) return bytes_.data();
    copied_ = true;
    const media::Picture& p = *shown_;
    if (desc_.format == kFormatYuv420 && p.format == media::Picture::Format::kNv12) {
        const uint32_t width = std::min(desc_.width, p.width), height = std::min(desc_.height, p.height);
        for (uint32_t y = 0; y < height; ++y) std::memcpy(bytes_.data() + size_t{desc_.stride} * y, p.bytes.data() + size_t{p.width} * y, width);
        const uint8_t* chroma = p.bytes.data() + size_t{p.width} * p.height;
        uint8_t* to = bytes_.data() + size_t{desc_.stride} * desc_.height;
        const size_t row = size_t{(p.width + 1) / 2} * 2;
        for (uint32_t y = 0; y < (height + 1) / 2; ++y) std::memcpy(to + size_t{desc_.stride} * y, chroma + row * y, std::min<size_t>(row, desc_.stride));
    } else if ((desc_.format == kFormatRgba8 || desc_.format == kFormatRgbx8) && p.crop_width <= desc_.width && p.crop_height <= desc_.height) {
        media::picture_to_rgba(p, bytes_.data(), row_bytes());
    }
    return bytes_.data();
}

void HardwareBufferHle::changed() {
    std::lock_guard<std::mutex> held(lock_);
    shown_ = nullptr;
    copied_ = true;
    for (auto& [id, update] : mirrors_) update(*this);
}

void HardwareBufferHle::show(media::PicturePtr picture) {
    std::lock_guard<std::mutex> held(lock_);
    shown_ = std::move(picture);
    copied_ = false;
    for (auto& [id, update] : mirrors_) update(*this);
}

media::PicturePtr HardwareBufferHle::picture() {
    if (shown_) return shown_;
    const bool yuv = desc_.format == kFormatYuv420;
    if (!yuv && desc_.format != kFormatRgba8 && desc_.format != kFormatRgbx8) return nullptr;
    auto p = std::make_shared<media::Picture>();
    p->format = yuv ? media::Picture::Format::kNv12 : media::Picture::Format::kRgba;
    p->width = desc_.stride;
    p->height = desc_.height;
    p->crop_width = desc_.width;
    p->crop_height = desc_.height;
    p->bytes.assign(bytes_.begin(), bytes_.begin() + static_cast<ptrdiff_t>(p->stored_size()));
    return p;
}

int64_t HardwareBufferHle::add_mirror(std::function<void(HardwareBufferHle&)> update) {
    std::lock_guard<std::mutex> held(lock_);
    update(*this);
    mirrors_[++last_mirror_] = std::move(update);
    return last_mirror_;
}

void HardwareBufferHle::remove_mirror(int64_t mirror) {
    std::lock_guard<std::mutex> held(lock_);
    mirrors_.erase(mirror);
}

namespace {

// --- the NDK's functions --------------------------------------------------------------

constexpr int kInvalid = -22;  // -EINVAL

int AHardwareBuffer_allocate_(const HardwareBufferDesc* desc, uint64_t* out) {
    if (!desc || !out) return kInvalid;
    *out = reinterpret_cast<uint64_t>(HardwareBufferHle::create(*desc));
    return *out ? 0 : kInvalid;
}
void AHardwareBuffer_acquire_(uint64_t buffer) {
    if (auto* b = HardwareBufferHle::at(buffer)) b->acquire();
}
void AHardwareBuffer_release_(uint64_t buffer) {
    if (auto* b = HardwareBufferHle::at(buffer)) b->release();
}
void AHardwareBuffer_describe_(uint64_t buffer, HardwareBufferDesc* out) {
    const auto* b = HardwareBufferHle::at(buffer);
    if (b && out) *out = b->desc();
}
// Whether the lock in progress may write.
thread_local bool t_writes = false;
HardwareBufferHle* locked(uint64_t buffer, uint64_t usage) {
    t_writes = usage & 0xf0;  // AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK
    return HardwareBufferHle::at(buffer);
}
int AHardwareBuffer_lock_(uint64_t buffer, uint64_t usage, int, const void*, void** out) {
    auto* b = locked(buffer, usage);
    if (!b || !out) return kInvalid;
    *out = b->bytes();
    return 0;
}
int AHardwareBuffer_lockAndGetInfo_(uint64_t buffer, uint64_t usage, int, const void*, void** out, int32_t* pixel, int32_t* stride) {
    auto* b = locked(buffer, usage);
    if (!b || !out) return kInvalid;
    *out = b->bytes();
    if (pixel) *pixel = static_cast<int32_t>(b->row_bytes() / b->desc().stride);
    if (stride) *stride = static_cast<int32_t>(b->row_bytes());
    return 0;
}
struct Plane {
    void* data;
    uint32_t pixel_stride, row_stride;
};
struct Planes {
    uint32_t count;
    Plane planes[4];
};
int AHardwareBuffer_lockPlanes_(uint64_t buffer, uint64_t usage, int, const void*, Planes* out) {
    auto* b = locked(buffer, usage);
    if (!b || !out) return kInvalid;
    const HardwareBufferDesc& d = b->desc();
    if (d.format == kFormatYuv420) {
        uint8_t* chroma = b->bytes() + size_t{d.stride} * d.height;
        *out = {3, {{b->bytes(), 1, d.stride}, {chroma, 2, d.stride}, {chroma + 1, 2, d.stride}, {}}};
    } else {
        const auto row = static_cast<uint32_t>(b->row_bytes());
        *out = {1, {{b->bytes(), row / d.stride, row}, {}, {}, {}}};
    }
    return 0;
}
int AHardwareBuffer_unlock_(uint64_t buffer, int32_t* fence) {
    auto* b = HardwareBufferHle::at(buffer);
    if (!b) return kInvalid;
    if (fence) *fence = -1;
    if (t_writes) b->changed();
    return 0;
}
int AHardwareBuffer_isSupported_(const HardwareBufferDesc* desc) { return desc && desc->width && desc->height && desc->layers && HardwareBufferHle::supported(desc->format); }
int AHardwareBuffer_getId_(uint64_t buffer, uint64_t* out) {
    const auto* b = HardwareBufferHle::at(buffer);
    if (!b || !out) return kInvalid;
    *out = b->id();
    return 0;
}

// A descriptor of a buffer, like those in a gralloc handle, which the functions
// below send through a local socket. It keeps the buffer until it is closed.
class BufferFile final : public OpenFile {
public:
    explicit BufferFile(HardwareBufferHle& b) : buffer(b) { buffer.acquire(); }
    ~BufferFile() override { buffer.release(); }
    HardwareBufferHle& buffer;
};
// For sendmsg() and recvmsg(). (Android sends the buffer's sizes and format as well.)
struct BufferMessage {
    char text[16] = "AHardwareBuffer";
    linux_abi::kiovec part{reinterpret_cast<uint64_t>(text), sizeof text};
    struct {
        linux_abi::kcmsghdr head{sizeof(linux_abi::kcmsghdr) + sizeof(int32_t), linux_abi::SOL_SOCKET_, linux_abi::SCM_RIGHTS_};
        int32_t fd = -1, pad = 0;
    } control;
    linux_abi::kmsghdr msg{0, 0, 0, reinterpret_cast<uint64_t>(&part), 1, reinterpret_cast<uint64_t>(&control), sizeof control, 0, 0};
    int64_t call(uint64_t number, int socket, int flags) {
        for (;;) {
            const int64_t r = libc::sys_raw(number, static_cast<uint64_t>(socket), reinterpret_cast<uint64_t>(&msg), static_cast<uint64_t>(flags));
            if (r != -linux_abi::EINTR_) return r;
        }
    }
};
int AHardwareBuffer_sendHandleToUnixSocket_(uint64_t buffer, int socket) {
    auto* b = HardwareBufferHle::at(buffer);
    if (!b) return kInvalid;
    if (!linux_sockets) return -38;  // -ENOSYS: descriptors are not passed on
    if (!fds().get(socket)) return -linux_abi::EBADF_;
    BufferMessage m;
    m.control.fd = fds().install(std::make_shared<BufferFile>(*b), true);
    if (m.control.fd < 0) return m.control.fd;
    const int64_t r = m.call(211, socket, 0);
    fds().close(m.control.fd);
    return r < 0 ? static_cast<int>(r) : 0;
}
int AHardwareBuffer_recvHandleFromUnixSocket_(int socket, uint64_t* out) {
    if (!out) return kInvalid;
    if (!linux_sockets) return -38;
    BufferMessage m;
    const int64_t r = m.call(212, socket, linux_abi::MSG_CMSG_CLOEXEC_);
    if (r < 0) return static_cast<int>(r);
    if (!m.msg.msg_controllen) return kInvalid;
    const auto file = fds().get(m.control.fd);
    fds().close(m.control.fd);
    auto* received = dynamic_cast<BufferFile*>(file.get());
    if (!received) return kInvalid;
    received->buffer.acquire();
    *out = reinterpret_cast<uint64_t>(&received->buffer);
    return 0;
}

uint64_t AHardwareBuffer_fromHardwareBuffer_(uint64_t, jobject object) {
    JNIEnv* env = jni::host_env();
    if (!env || !object) return 0;
    static const jfieldID native = env->GetFieldID(env->FindClass("android/hardware/HardwareBuffer"), "mNativeObject", "J");
    return static_cast<uint64_t>(env->GetLongField(object, native));
}
jobject AHardwareBuffer_toHardwareBuffer_(uint64_t, uint64_t buffer) {
    JNIEnv* env = jni::host_env();
    if (!env || !HardwareBufferHle::at(buffer)) return nullptr;
    static const jclass cls = static_cast<jclass>(env->NewGlobalRef(env->FindClass("android/hardware/HardwareBuffer")));
    static const jmethodID make = env->GetStaticMethodID(cls, "ofNative", "(J)Landroid/hardware/HardwareBuffer;");
    return env->CallStaticObjectMethod(cls, make, static_cast<jlong>(buffer));
}

// --- android.hardware.HardwareBuffer -----------------------------------------------------

jlong JNICALL java_create(JNIEnv*, jclass, jint width, jint height, jint format, jint layers, jlong usage) {
    const HardwareBufferDesc desc{static_cast<uint32_t>(width), static_cast<uint32_t>(height), static_cast<uint32_t>(layers), static_cast<uint32_t>(format), static_cast<uint64_t>(usage)};
    return reinterpret_cast<jlong>(HardwareBufferHle::create(desc));
}
jboolean JNICALL java_supported(JNIEnv*, jclass, jint format, jint layers) { return layers > 0 && HardwareBufferHle::supported(static_cast<uint32_t>(format)); }
jlong JNICALL java_of_picture(JNIEnv*, jclass, jlong picture, jboolean yuv) {
    return reinterpret_cast<jlong>(held_hardware_buffer(picture, yuv != 0));
}
void JNICALL java_acquire(JNIEnv*, jclass, jlong buffer) { AHardwareBuffer_acquire_(static_cast<uint64_t>(buffer)); }
void JNICALL java_release(JNIEnv*, jclass, jlong buffer) { AHardwareBuffer_release_(static_cast<uint64_t>(buffer)); }
jlong JNICALL java_info(JNIEnv* env, jclass, jlong buffer, jintArray out) {
    const auto* b = HardwareBufferHle::at(static_cast<uint64_t>(buffer));
    if (!b) return 0;
    const HardwareBufferDesc& d = b->desc();
    const jint values[] = {static_cast<jint>(d.width), static_cast<jint>(d.height), static_cast<jint>(d.format), static_cast<jint>(d.layers)};
    env->SetIntArrayRegion(out, 0, 4, values);
    return static_cast<jlong>(d.usage);
}

}  // namespace

namespace {
HardwareBufferDesc desc_of(const media::Picture& p, bool yuv) {
    const bool planes = yuv && p.format == media::Picture::Format::kNv12;
    return {planes ? p.width : p.crop_width, planes ? p.height : p.crop_height, 1, planes ? kFormatYuv420 : kFormatRgba8, 0x103};
}
}  // namespace

HardwareBufferHle* hardware_buffer_of(const media::PicturePtr& picture, bool yuv) {
    if (!picture) return nullptr;
    auto* b = HardwareBufferHle::create(desc_of(*picture, yuv));
    if (b) b->show(picture);
    return b;
}

HardwareBufferPool::~HardwareBufferPool() {
    for (auto* b : buffers_) b->release();
}

HardwareBufferHle* HardwareBufferPool::take(const media::PicturePtr& picture, bool yuv) {
    if (!picture) return nullptr;
    const HardwareBufferDesc desc = desc_of(*picture, yuv);
    const auto fits = [&](const HardwareBufferHle& b) { return b.desc().width == desc.width && b.desc().height == desc.height && b.desc().format == desc.format; };
    std::lock_guard<std::mutex> held(lock_);
    std::erase_if(buffers_, [&](HardwareBufferHle* b) {  // of another size: the video changed
        if (b->references() != 1 || fits(*b)) return false;
        b->release();
        return true;
    });
    // The one that has been free the longest, so that the last picture stays while it is drawn.
    for (size_t i = 0; i < buffers_.size(); ++i) {
        auto* b = buffers_[i];
        if (buffers_.size() < 3 || b->references() != 1 || !fits(*b)) continue;
        buffers_.erase(buffers_.begin() + static_cast<ptrdiff_t>(i));
        buffers_.push_back(b);
        b->acquire();
        b->show(picture);
        return b;
    }
    auto* b = hardware_buffer_of(picture, yuv);
    if (b) {
        buffers_.push_back(b);
        b->acquire();
    }
    return b;
}

void register_hardware_buffers(HostLibrary& android, HostLibrary& windows) {
    for (HostLibrary* lib : {&android, &windows}) {
        lib->fn<&AHardwareBuffer_allocate_>("AHardwareBuffer_allocate");
        lib->fn<&AHardwareBuffer_acquire_>("AHardwareBuffer_acquire");
        lib->fn<&AHardwareBuffer_release_>("AHardwareBuffer_release");
        lib->fn<&AHardwareBuffer_describe_>("AHardwareBuffer_describe");
        lib->fn<&AHardwareBuffer_lock_>("AHardwareBuffer_lock");
        lib->fn<&AHardwareBuffer_lockAndGetInfo_>("AHardwareBuffer_lockAndGetInfo");
        lib->fn<&AHardwareBuffer_lockPlanes_>("AHardwareBuffer_lockPlanes");
        lib->fn<&AHardwareBuffer_unlock_>("AHardwareBuffer_unlock");
        lib->fn<&AHardwareBuffer_isSupported_>("AHardwareBuffer_isSupported");
        lib->fn<&AHardwareBuffer_getId_>("AHardwareBuffer_getId");
        lib->fn<&AHardwareBuffer_sendHandleToUnixSocket_>("AHardwareBuffer_sendHandleToUnixSocket");
        lib->fn<&AHardwareBuffer_recvHandleFromUnixSocket_>("AHardwareBuffer_recvHandleFromUnixSocket");
    }
    android.fn<&AHardwareBuffer_fromHardwareBuffer_>("AHardwareBuffer_fromHardwareBuffer");
    android.fn<&AHardwareBuffer_toHardwareBuffer_>("AHardwareBuffer_toHardwareBuffer");
}

bool register_hardware_buffer_natives(JNIEnv* env) {
    static const char kClass[] = "android/hardware/HardwareBuffer";
    const Native natives[] = {
        {kClass, "nativeCreate", "(IIIIJ)J", (void*)&java_create},
        {kClass, "nativeIsSupported", "(II)Z", (void*)&java_supported},
        {kClass, "nativeOfPicture", "(JZ)J", (void*)&java_of_picture},
        {kClass, "nativeAcquire", "(J)V", (void*)&java_acquire},
        {kClass, "nativeRelease", "(J)V", (void*)&java_release},
        {kClass, "nativeInfo", "(J[I)J", (void*)&java_info},
    };
    return register_natives(env, natives, std::size(natives));
}

}  // namespace axrb::hle
