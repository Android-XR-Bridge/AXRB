// Video into an application's SurfaceTexture (Direct mode with OpenGL ES).
//
// MediaPlayer and AMediaCodec decode on the host into RGBA frames held per
// surface handle. A Surface made from a SurfaceTexture is named after it
// (Surface.mName = SurfaceTexture.toString()), so producer and consumer agree
// on a handle by that name (HostMedia.handleForName). updateTexImage() uploads
// the newest frame into a 2D texture of our own, which an EGLImage makes the
// storage of the application's GL_TEXTURE_EXTERNAL_OES texture, and leaves that
// texture bound as GLConsumer does. There are no gralloc buffers to queue, so
// the platform's BufferQueue stays empty; its SurfaceTexture still exists for
// Surface(SurfaceTexture).
#include "../guest/axrb_guest.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "AXRB.Video", __VA_ARGS__)

extern long axrb_media_frame(long surface, long address, int width, int height, long previous);  // art_media.c
extern long axrb_media_frame_size(long surface);
AXRB_HOST_FUNCTION(axrb_media_frame_size, "art.media_frame_size");

static jclass backend;        // com.axrb.runtime.HostMedia
static jmethodID handle_for_name, handle_for_surface;
static jmethodID to_string;
typedef void (*InitFn)(JNIEnv*, jobject, jboolean, jint, jboolean, jobject);
static InitFn original_init;

// One application SurfaceTexture.
struct Texture {
    jweak owner;
    GLuint name;         // the application's external texture (0: detached)
    GLuint storage;      // our 2D texture holding the frame
    EGLImageKHR image;
    EGLContext context;  // where storage and image live
    int width, height;   // of storage
    long handle;         // host media surface
    long serial;
    int64_t timestamp;
    uint8_t* pixels;
    struct Texture* next;
};
static struct Texture* textures;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static struct {
    int ready;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC target_texture;
} gl;

static int gl_ready(void) {
    if (gl.ready) return gl.ready > 0;
    gl.create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    gl.destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    gl.target_texture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    gl.ready = gl.create_image && gl.destroy_image && gl.target_texture ? 1 : -1;
    if (gl.ready < 0) LOG("no EGL image support: SurfaceTexture video is not shown");
    return gl.ready > 0;
}

static struct Texture* find(JNIEnv* e, jobject self, int create) {
    struct Texture** link = &textures;
    struct Texture* found = NULL;
    while (*link) {
        struct Texture* t = *link;
        if ((*e)->IsSameObject(e, t->owner, NULL)) {
            // Collected: its GL objects went with its context or leak with it.
            *link = t->next;
            (*e)->DeleteWeakGlobalRef(e, t->owner);
            free(t->pixels);
            free(t);
            continue;
        }
        if (!found && (*e)->IsSameObject(e, t->owner, self)) found = t;
        link = &t->next;
    }
    if (!found && create) {
        found = calloc(1, sizeof *found);
        if (!found) return NULL;
        found->owner = (*e)->NewWeakGlobalRef(e, self);
        found->next = textures;
        textures = found;
    }
    return found;
}

static long media_handle(JNIEnv* e, jobject self) {
    jstring name = (jstring)(*e)->CallObjectMethod(e, self, to_string);
    if ((*e)->ExceptionCheck(e) || !name) { (*e)->ExceptionClear(e); return 0; }
    const long handle = (long)(*e)->CallStaticLongMethod(e, backend, handle_for_name, name);
    (*e)->DeleteLocalRef(e, name);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); return 0; }
    return handle;
}

static void drop_storage(struct Texture* t) {
    if (t->image != EGL_NO_IMAGE_KHR && gl.destroy_image) gl.destroy_image(eglGetCurrentDisplay(), t->image);
    if (t->storage) glDeleteTextures(1, &t->storage);
    t->image = EGL_NO_IMAGE_KHR;
    t->storage = 0;
    t->width = t->height = 0;
}

// The application's texture shows `storage` (width x height), in the current context.
static int bind_storage(struct Texture* t, int width, int height) {
    if (t->storage && t->width == width && t->height == height && t->context == eglGetCurrentContext()) return 1;
    if (t->context == eglGetCurrentContext()) drop_storage(t);
    t->image = EGL_NO_IMAGE_KHR;
    t->storage = 0;
    GLint previous = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    glGenTextures(1, &t->storage);
    glBindTexture(GL_TEXTURE_2D, t->storage);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
    const EGLint attributes[] = {EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    t->image = gl.create_image(eglGetCurrentDisplay(), eglGetCurrentContext(), EGL_GL_TEXTURE_2D_KHR,
                               (EGLClientBuffer)(uintptr_t)t->storage, attributes);
    if (t->image == EGL_NO_IMAGE_KHR) {
        LOG("eglCreateImageKHR failed: 0x%x", eglGetError());
        glDeleteTextures(1, &t->storage);
        t->storage = 0;
        return 0;
    }
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, t->name);
    gl.target_texture(GL_TEXTURE_EXTERNAL_OES, t->image);
    t->context = eglGetCurrentContext();
    t->width = width;
    t->height = height;
    LOG("SurfaceTexture %u shows host video surface %ld (%dx%d)", t->name, t->handle, width, height);
    return 1;
}

static void st_init(JNIEnv* e, jobject self, jboolean detached, jint name, jboolean single, jobject weak) {
    original_init(e, self, detached, name, single, weak);
    if ((*e)->ExceptionCheck(e)) return;
    pthread_mutex_lock(&lock);
    struct Texture* t = find(e, self, 1);
    if (t) t->name = detached ? 0 : (GLuint)name;
    pthread_mutex_unlock(&lock);
}

static void st_update(JNIEnv* e, jobject self) {
    pthread_mutex_lock(&lock);
    struct Texture* t = find(e, self, 0);
    if (!t || !t->name || eglGetCurrentContext() == EGL_NO_CONTEXT || !gl_ready()) {
        pthread_mutex_unlock(&lock);
        return;
    }
    if (!t->handle) t->handle = media_handle(e, self);
    const long size = t->handle ? axrb_media_frame_size(t->handle) : 0;
    const int width = (int)(size & 0xffffffff), height = (int)(size >> 32);
    if (width > 0 && height > 0 && width <= 8192 && height <= 8192) {
        uint8_t* pixels = realloc(t->pixels, (size_t)width * height * 4);
        if (pixels) {
            t->pixels = pixels;
            const long serial = axrb_media_frame(t->handle, (long)(uintptr_t)pixels, width, height, t->serial);
            if (serial != t->serial && bind_storage(t, width, height)) {
                GLint previous = 0, alignment = 4, unpack = 0, row = 0;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
                glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
                glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack);
                glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                glBindTexture(GL_TEXTURE_2D, t->storage);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
                glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)unpack);
                glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
                t->serial = serial;
                struct timespec now;
                clock_gettime(CLOCK_MONOTONIC, &now);
                t->timestamp = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
            }
        }
    }
    // GLConsumer leaves the texture bound to the external target.
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, t->name);
    pthread_mutex_unlock(&lock);
}

static void st_transform(JNIEnv* e, jobject self, jfloatArray matrix) {
    (void)self;
    // Top-down rows: the standard vertical flip of an uncropped, unrotated buffer.
    static const jfloat flip[16] = {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1};
    if (matrix && (*e)->GetArrayLength(e, matrix) >= 16) (*e)->SetFloatArrayRegion(e, matrix, 0, 16, flip);
}

static jlong st_timestamp(JNIEnv* e, jobject self) {
    pthread_mutex_lock(&lock);
    struct Texture* t = find(e, self, 0);
    const jlong value = t ? t->timestamp : 0;
    pthread_mutex_unlock(&lock);
    return value;
}

static jint st_detach(JNIEnv* e, jobject self) {
    pthread_mutex_lock(&lock);
    struct Texture* t = find(e, self, 0);
    if (t) {
        if (t->context == eglGetCurrentContext()) {
            drop_storage(t);
            if (t->name) glDeleteTextures(1, &t->name);
        }
        t->name = 0;
        t->context = EGL_NO_CONTEXT;
        t->serial = 0;
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static jint st_attach(JNIEnv* e, jobject self, jint name) {
    pthread_mutex_lock(&lock);
    struct Texture* t = find(e, self, 1);
    if (t) {
        t->name = (GLuint)name;
        t->context = EGL_NO_CONTEXT;
        t->image = EGL_NO_IMAGE_KHR;
        t->storage = 0;
        t->width = t->height = 0;
        t->serial = 0;
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static void st_release_image(JNIEnv* e, jobject self) { (void)e; (void)self; }

// The JNI function ART registered for `method` (ArtMethod data_), if it lies
// in libandroid_runtime.so.
static void* registered_native(JNIEnv* e, jclass type, const char* name, const char* signature) {
    jclass class_class = (*e)->FindClass(e, "java/lang/Class");
    jclass executable = (*e)->FindClass(e, "java/lang/reflect/Executable");
    jclass class_array = (*e)->FindClass(e, "[Ljava/lang/Class;");
    if (!class_class || !executable || !class_array) { (*e)->ExceptionClear(e); return NULL; }
    jmethodID declared = (*e)->GetMethodID(e, class_class, "getDeclaredMethods", "()[Ljava/lang/reflect/Method;");
    jfieldID art_method = (*e)->GetFieldID(e, executable, "artMethod", "J");
    jmethodID get_name = (*e)->GetMethodID(e, executable, "getName", "()Ljava/lang/String;");
    if (!declared || !art_method || !get_name) { (*e)->ExceptionClear(e); return NULL; }
    jobjectArray methods = (jobjectArray)(*e)->CallObjectMethod(e, type, declared);
    if (!methods) { (*e)->ExceptionClear(e); return NULL; }
    void* result = NULL;
    (void)signature;
    for (jsize i = 0; i < (*e)->GetArrayLength(e, methods) && !result; ++i) {
        jobject method = (*e)->GetObjectArrayElement(e, methods, i);
        jstring method_name = (jstring)(*e)->CallObjectMethod(e, method, get_name);
        const char* chars = method_name ? (*e)->GetStringUTFChars(e, method_name, NULL) : NULL;
        if (chars && strcmp(chars, name) == 0) {
            const uintptr_t art = (uintptr_t)(*e)->GetLongField(e, method, art_method);
            // ArtMethod: 16 bytes of class, flags and indices, then data_ (the JNI function).
            for (size_t offset = 16; offset <= 24 && !result; offset += 8) {
                void* candidate = *(void**)(art + offset);
                Dl_info info;
                if (candidate && dladdr(candidate, &info) && info.dli_fname && strstr(info.dli_fname, "libandroid_runtime.so"))
                    result = candidate;
            }
        }
        if (chars) (*e)->ReleaseStringUTFChars(e, method_name, chars);
        if (method_name) (*e)->DeleteLocalRef(e, method_name);
        (*e)->DeleteLocalRef(e, method);
    }
    (*e)->DeleteLocalRef(e, methods);
    return result;
}

// For ndk_host.cpp's ANativeWindow_fromSurface: the media handle of a Surface
// made from a SurfaceTexture (0 otherwise).
__attribute__((visibility("default"))) long axrb_media_handle_for_surface(JNIEnv* e, jobject surface) {
    if (!backend || !surface) return 0;
    const long handle = (long)(*e)->CallStaticLongMethod(e, backend, handle_for_surface, surface);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); return 0; }
    return handle;
}

int register_art_video(JNIEnv* e) {
    backend = (*e)->NewGlobalRef(e, (*e)->FindClass(e, "com/axrb/runtime/HostMedia"));
    if (!backend) return -1;
    handle_for_name = (*e)->GetStaticMethodID(e, backend, "handleForName", "(Ljava/lang/String;)J");
    handle_for_surface = (*e)->GetStaticMethodID(e, backend, "handleFor", "(Landroid/view/Surface;)J");
    jclass object = (*e)->FindClass(e, "java/lang/Object");
    to_string = object ? (*e)->GetMethodID(e, object, "toString", "()Ljava/lang/String;") : NULL;
    jclass texture = (*e)->FindClass(e, "android/graphics/SurfaceTexture");
    if (!handle_for_name || !handle_for_surface || !to_string || !texture) return -1;
    original_init = (InitFn)registered_native(e, texture, "nativeInit", "(ZIZLjava/lang/ref/WeakReference;)V");
    if (!original_init) {
        // Keep the platform's SurfaceTexture: video into it is not shown.
        LOG("SurfaceTexture.nativeInit not found; SurfaceTexture video is not shown");
        return 0;
    }
    const JNINativeMethod methods[] = {
        {"nativeInit", "(ZIZLjava/lang/ref/WeakReference;)V", (void*)st_init},
        {"nativeUpdateTexImage", "()V", (void*)st_update},
        {"nativeReleaseTexImage", "()V", (void*)st_release_image},
        {"nativeGetTransformMatrix", "([F)V", (void*)st_transform},
        {"nativeGetTimestamp", "()J", (void*)st_timestamp},
        {"nativeDetachFromGLContext", "()I", (void*)st_detach},
        {"nativeAttachToGLContext", "(I)I", (void*)st_attach},
    };
    return (*e)->RegisterNatives(e, texture, methods, sizeof methods / sizeof methods[0]);
}
