// libandroid.so, continued: ASurfaceTexture (over the framework's
// SurfaceTexture), ASharedMemory, and the parts a PC has nothing behind (OBB
// mounting, system fonts, surface controls), which answer as a device without
// them does. libcamera2ndk.so (no cameras), libamidi.so and libOpenMAXAL.so
// (no devices, no engine) for the same reason.
//
// From the NDK's reference: https://developer.android.com/ndk/reference

#include "libandroid.h"

#include "hle.h"
#include "jni_bridge.h"
#include "libc.h"

#include "../log.h"

#include <jni.h>

#include <atomic>

namespace axrb::hle {
using namespace linux_abi;
using libc::i64;
using libc::sys;
using libc::sys_raw;
using libc::u64;

namespace {

// --- ASurfaceTexture -----------------------------------------------------------------

struct SurfaceTextureHle {
    jobject object;  // global reference
};

constexpr int kInvalidOperation = -38, kBadValue = -22;

// Calls `method` of the SurfaceTexture; false (and no pending exception) if it threw.
template <class... Args>
bool call_texture(SurfaceTextureHle* t, const char* method, const char* signature, Args... args) {
    if (!t) return false;
    JNIEnv* env = jni::host_env();
    jclass cls = env->GetObjectClass(t->object);
    if (jmethodID m = env->GetMethodID(cls, method, signature)) env->CallVoidMethod(t->object, m, args...);
    env->DeleteLocalRef(cls);
    if (!env->ExceptionCheck()) return true;
    env->ExceptionDescribe();
    env->ExceptionClear();
    return false;
}

uint64_t ASurfaceTexture_fromSurfaceTexture_(uint64_t, uint64_t object) {
    if (!object) return 0;
    JNIEnv* env = jni::host_env();
    return reinterpret_cast<uint64_t>(new SurfaceTextureHle{env->NewGlobalRef(reinterpret_cast<jobject>(object))});
}
void ASurfaceTexture_release_(SurfaceTextureHle* t) {
    if (!t) return;
    jni::host_env()->DeleteGlobalRef(t->object);
    delete t;
}
uint64_t ASurfaceTexture_acquireANativeWindow_(SurfaceTextureHle* t) {
    if (!t) return 0;
    JNIEnv* env = jni::host_env();
    jclass cls = env->FindClass("android/view/Surface");
    jmethodID make = cls ? env->GetMethodID(cls, "<init>", "(Landroid/graphics/SurfaceTexture;)V") : nullptr;
    jobject surface = make ? env->NewObject(cls, make, t->object) : nullptr;
    uint64_t window = 0;
    if (surface && !env->ExceptionCheck()) window = native_window_open(env, surface);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
    if (surface) env->DeleteLocalRef(surface);
    if (cls) env->DeleteLocalRef(cls);
    return window;
}
int ASurfaceTexture_attachToGLContext_(SurfaceTextureHle* t, uint32_t name) {
    return call_texture(t, "attachToGLContext", "(I)V", static_cast<jint>(name)) ? 0 : kInvalidOperation;
}
int ASurfaceTexture_detachFromGLContext_(SurfaceTextureHle* t) {
    return call_texture(t, "detachFromGLContext", "()V") ? 0 : kInvalidOperation;
}
int ASurfaceTexture_updateTexImage_(SurfaceTextureHle* t) { return call_texture(t, "updateTexImage", "()V") ? 0 : kInvalidOperation; }
void ASurfaceTexture_getTransformMatrix_(SurfaceTextureHle* t, float* out) {
    if (!t || !out) return;
    JNIEnv* env = jni::host_env();
    jfloatArray values = env->NewFloatArray(16);
    if (call_texture(t, "getTransformMatrix", "([F)V", values)) env->GetFloatArrayRegion(values, 0, 16, out);
    env->DeleteLocalRef(values);
}
int64_t ASurfaceTexture_getTimestamp_(SurfaceTextureHle* t) {
    if (!t) return 0;
    JNIEnv* env = jni::host_env();
    jclass cls = env->GetObjectClass(t->object);
    jmethodID m = env->GetMethodID(cls, "getTimestamp", "()J");
    const int64_t at = m ? env->CallLongMethod(t->object, m) : 0;
    env->DeleteLocalRef(cls);
    return at;
}

// --- ASharedMemory -----------------------------------------------------------------------

int ASharedMemory_create_(const char* name, size_t size) {
    if (!size) {
        libc::set_errno(EINVAL_);
        return -1;
    }
    const i64 fd = sys(279, reinterpret_cast<u64>(name ? name : "none"), 1 /* MFD_CLOEXEC */);
    if (fd < 0) return -1;
    if (sys(46, static_cast<u64>(fd), size) < 0) {
        sys_raw(57, static_cast<u64>(fd));
        return -1;
    }
    return static_cast<int>(fd);
}
size_t ASharedMemory_getSize_(int fd) {
    const i64 at = sys_raw(62, static_cast<u64>(static_cast<i64>(fd)), 0, 1);
    const i64 end = sys_raw(62, static_cast<u64>(static_cast<i64>(fd)), 0, 2);
    if (at >= 0) sys_raw(62, static_cast<u64>(static_cast<i64>(fd)), static_cast<u64>(at), 0);
    return end > 0 ? static_cast<size_t>(end) : 0;
}
int ASharedMemory_setProt_(int, int) { return 0; }  // only this process has it
int ASharedMemory_dupFromJava_(uint64_t, uint64_t) { return -1; }

// --- opaque binary blobs, fonts --------------------------------------------------------------

uint64_t AStorageManager_new_() { return reinterpret_cast<uint64_t>(libc::gcalloc(1, 16)); }
void free_object(uint64_t p) { libc::gfree(reinterpret_cast<void*>(p)); }
void AStorageManager_mountObb_(CallArg call, uint64_t, uint64_t file, uint64_t, uint64_t callback, uint64_t data) {
    constexpr u64 kCouldNotMount = 21;  // AOBB_STATE_ERROR_COULD_NOT_MOUNT
    if (callback) call_guest(call->thread(), callback, {file, kCouldNotMount, data});
}
void AStorageManager_unmountObb_(CallArg call, uint64_t, uint64_t file, int, uint64_t callback, uint64_t data) {
    constexpr u64 kNotMounted = 23;  // AOBB_STATE_ERROR_NOT_MOUNTED
    if (callback) call_guest(call->thread(), callback, {file, kNotMounted, data});
}

// The fonts main.cpp puts at /system/fonts.
struct FontFile {
    const char* path;
    int weight;
    bool italic;
};
constexpr FontFile kFonts[] = {
    {"/system/fonts/Roboto-Regular.ttf", 400, false}, {"/system/fonts/Roboto-Bold.ttf", 700, false},
    {"/system/fonts/Roboto-Italic.ttf", 400, true}, {"/system/fonts/Roboto-BoldItalic.ttf", 700, true},
    {"/system/fonts/DroidSansMono.ttf", 400, false},
};
uint64_t new_font(const FontFile& f) {
    auto* copy = static_cast<FontFile*>(libc::gcalloc(1, sizeof(FontFile)));
    *copy = f;
    copy->path = libc::gstrdup(f.path);
    return reinterpret_cast<uint64_t>(copy);
}
void AFont_close_(FontFile* f) {
    if (!f) return;
    libc::gfree(const_cast<char*>(f->path));
    libc::gfree(f);
}
const char* AFont_getFontFilePath_(const FontFile* f) { return f->path; }
int AFont_getWeight_(const FontFile* f) { return f->weight; }
bool AFont_isItalic_(const FontFile* f) { return f->italic; }
uint64_t zero_() { return 0; }
uint64_t ASystemFontIterator_open_() { return reinterpret_cast<uint64_t>(libc::gcalloc(1, 8)); }
uint64_t ASystemFontIterator_next_(uint64_t* at) { return at && *at < std::size(kFonts) ? new_font(kFonts[(*at)++]) : 0; }
struct FontStyle {
    int weight;
    int italic;
};
uint64_t AFontMatcher_create_() {
    auto* s = static_cast<FontStyle*>(libc::gcalloc(1, sizeof(FontStyle)));
    s->weight = 400;
    return reinterpret_cast<uint64_t>(s);
}
void AFontMatcher_setStyle_(FontStyle* s, uint16_t weight, bool italic) { *s = {weight, italic}; }
uint64_t AFontMatcher_match_(const FontStyle* s, uint64_t, uint64_t, uint32_t length, uint32_t* run) {
    if (run) *run = length;
    return new_font(kFonts[(s->italic ? 2 : 0) + (s->weight >= 600 ? 1 : 0)]);
}

int minus_one_() { return -1; }
int bad_value_() { return kBadValue; }

// --- cameras: none -------------------------------------------------------------------------

struct CameraIdList {
    int32_t count;
    uint64_t ids;
};
constexpr int kCameraInvalidParameter = -10001;
int ACameraManager_getCameraIdList_(uint64_t, uint64_t* out) {
    if (!out) return kCameraInvalidParameter;
    *out = reinterpret_cast<uint64_t>(libc::gcalloc(1, sizeof(CameraIdList) + 8));
    return 0;
}
int camera_error_() { return kCameraInvalidParameter; }

int xa_unsupported_() { return 12; }  // XA_RESULT_FEATURE_UNSUPPORTED
int midi_error_() { return -10000; }  // AMEDIA_ERROR_UNKNOWN

void* sync_file_info_(int) { return nullptr; }

}  // namespace

void register_libandroid_more() {
    constexpr auto R = HostCallMode::RunLoop;
    HostLibrary& lib = host_library("libandroid.so");
    lib.fn<&ASurfaceTexture_fromSurfaceTexture_>("ASurfaceTexture_fromSurfaceTexture", R);
    lib.fn<&ASurfaceTexture_release_>("ASurfaceTexture_release", R);
    lib.fn<&ASurfaceTexture_acquireANativeWindow_>("ASurfaceTexture_acquireANativeWindow", R);
    lib.fn<&ASurfaceTexture_attachToGLContext_>("ASurfaceTexture_attachToGLContext", R);
    lib.fn<&ASurfaceTexture_detachFromGLContext_>("ASurfaceTexture_detachFromGLContext", R);
    lib.fn<&ASurfaceTexture_updateTexImage_>("ASurfaceTexture_updateTexImage", R);
    lib.fn<&ASurfaceTexture_getTransformMatrix_>("ASurfaceTexture_getTransformMatrix", R);
    lib.fn<&ASurfaceTexture_getTimestamp_>("ASurfaceTexture_getTimestamp", R);

    lib.fn<&ASharedMemory_create_>("ASharedMemory_create");
    lib.fn<&ASharedMemory_getSize_>("ASharedMemory_getSize");
    lib.fn<&ASharedMemory_setProt_>("ASharedMemory_setProt");
    lib.fn<&ASharedMemory_dupFromJava_>("ASharedMemory_dupFromJava");

    lib.fn<&AStorageManager_new_>("AStorageManager_new");
    lib.fn<&free_object>("AStorageManager_delete");
    lib.fn<&AStorageManager_mountObb_>("AStorageManager_mountObb", R);
    lib.fn<&AStorageManager_unmountObb_>("AStorageManager_unmountObb", R);
    for (const char* name : {"AStorageManager_isObbMounted", "AStorageManager_getMountedObbPath", "AObbScanner_getObbInfo",
                             "AObbInfo_delete", "AObbInfo_getFlags", "AObbInfo_getPackageName", "AObbInfo_getVersion"})
        lib.fn<&zero_>(name);

    lib.fn<&ASystemFontIterator_open_>("ASystemFontIterator_open");
    lib.fn<&ASystemFontIterator_next_>("ASystemFontIterator_next");
    lib.fn<&free_object>("ASystemFontIterator_close");
    lib.fn<&AFontMatcher_create_>("AFontMatcher_create");
    lib.fn<&free_object>("AFontMatcher_destroy");
    lib.fn<&AFontMatcher_setStyle_>("AFontMatcher_setStyle");
    lib.fn<&AFontMatcher_match_>("AFontMatcher_match");
    lib.fn<&AFont_close_>("AFont_close");
    lib.fn<&AFont_getFontFilePath_>("AFont_getFontFilePath");
    lib.fn<&AFont_getWeight_>("AFont_getWeight");
    lib.fn<&AFont_isItalic_>("AFont_isItalic");
    for (const char* name : {"AFontMatcher_setLocales", "AFontMatcher_setFamilyVariant", "AFont_getLocale", "AFont_getCollectionIndex",
                             "AFont_getAxisCount", "AFont_getAxisTag", "AFont_getAxisValue"})
        lib.fn<&zero_>(name);

    // Layers of the system compositor: ASurfaceControl_create's null is its
    // documented failure, after which apps draw to their window.
    for (const char* name :
         {"ASurfaceControl_create", "ASurfaceControl_createFromWindow", "ASurfaceControl_acquire", "ASurfaceControl_release",
          "ASurfaceTransaction_create", "ASurfaceTransaction_delete", "ASurfaceTransaction_apply", "ASurfaceTransaction_reparent",
          "ASurfaceTransaction_setBuffer", "ASurfaceTransaction_setBufferAlpha", "ASurfaceTransaction_setBufferDataSpace",
          "ASurfaceTransaction_setBufferTransparency", "ASurfaceTransaction_setColor", "ASurfaceTransaction_setDamageRegion",
          "ASurfaceTransaction_setDesiredPresentTime", "ASurfaceTransaction_setGeometry", "ASurfaceTransaction_setHdrMetadata_cta861_3",
          "ASurfaceTransaction_setHdrMetadata_smpte2086", "ASurfaceTransaction_setOnComplete", "ASurfaceTransaction_setOnCommit",
          "ASurfaceTransaction_setVisibility", "ASurfaceTransaction_setZOrder", "ASurfaceTransaction_setCrop",
          "ASurfaceTransaction_setPosition", "ASurfaceTransaction_setBufferTransform", "ASurfaceTransaction_setScale",
          "ASurfaceTransaction_setFrameRate", "ASurfaceTransactionStats_getASurfaceControls",
          "ASurfaceTransactionStats_getAcquireTime", "ASurfaceTransactionStats_getLatchTime",
          "ASurfaceTransactionStats_releaseASurfaceControls"})
        lib.fn<&zero_>(name);
    lib.fn<&minus_one_>("ASurfaceTransactionStats_getPresentFenceFd");
    lib.fn<&minus_one_>("ASurfaceTransactionStats_getPreviousReleaseFenceFd");

    for (const char* name : {"ASensorManager_getDefaultSensorEx", "ASensorManager_destroyDirectChannel", "ASensor_getFifoMaxEventCount",
                             "ASensor_getFifoReservedEventCount", "ASensor_getHandle", "ASensor_getHighestDirectReportRateLevel",
                             "ASensor_getStringType", "ASensor_isDirectChannelTypeSupported", "ASensor_isWakeUpSensor",
                             "ATrace_beginAsyncSection", "ATrace_endAsyncSection", "AHardwareBuffer_getNativeHandle",
                             "android_setsocknetwork", "android_setprocnetwork", "android_res_cancel"})
        lib.fn<&zero_>(name);
    lib.fn<&minus_one_>("ASensor_getReportingMode");
    for (const char* name : {"ASensorEventQueue_registerSensor", "ASensorEventQueue_requestAdditionalInfoEvents",
                             "ASensorManager_configureDirectReport", "ASensorManager_createSharedMemoryDirectChannel",
                             "ASensorManager_createHardwareBufferDirectChannel"})
        lib.fn<&bad_value_>(name);
    for (const char* name : {"android_res_nquery", "android_res_nresult", "android_res_nsend"}) lib.fn<&minus_one_>(name);

    HostLibrary& camera = host_library("libcamera2ndk.so");
    camera.fn<&AStorageManager_new_>("ACameraManager_create");
    camera.fn<&free_object>("ACameraManager_delete");
    camera.fn<&ACameraManager_getCameraIdList_>("ACameraManager_getCameraIdList");
    camera.fn<&free_object>("ACameraManager_deleteCameraIdList");
    for (const char* name : {"ACameraManager_registerAvailabilityCallback", "ACameraManager_unregisterAvailabilityCallback",
                             "ACameraManager_registerExtendedAvailabilityCallback", "ACameraManager_unregisterExtendedAvailabilityCallback",
                             "ACameraMetadata_free", "ACaptureRequest_free", "ACaptureSessionOutput_free",
                             "ACaptureSessionOutputContainer_free", "ACameraOutputTarget_free"})
        camera.fn<&zero_>(name);
    for (const char* name : {"ACameraManager_openCamera", "ACameraManager_getCameraCharacteristics", "ACaptureSessionOutputContainer_create",
                             "ACaptureSessionOutput_create", "ACaptureSessionSharedOutput_create", "ACaptureSessionPhysicalOutput_create",
                             "ACameraOutputTarget_create", "ACameraDevice_createCaptureRequest", "ACameraDevice_createCaptureSession"})
        camera.fn<&camera_error_>(name);

    HostLibrary& sync = host_library("libsync.so");
    sync.fn<&minus_one_>("sync_merge");
    sync.fn<&sync_file_info_>("sync_file_info");
    sync.fn<&zero_>("sync_file_info_free");

    host_library("libOpenMAXAL.so").fn<&xa_unsupported_>("xaCreateEngine");
    host_library("libamidi.so").fn<&midi_error_>("AMidiDevice_fromJava");
}

}  // namespace axrb::hle
