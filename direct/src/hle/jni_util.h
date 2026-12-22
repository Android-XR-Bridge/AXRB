#pragma once
// Small helpers of the framework's natives.

#include "../platform/host_fs.h"
#include "../platform/text.h"

#include <jni.h>

#include <string>

namespace axrb::hle {

inline void throw_new(JNIEnv* env, const char* cls, const std::string& message) {
    if (jclass c = env->FindClass(cls)) env->ThrowNew(c, message.c_str());
}

inline std::string utf8(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* chars = env->GetStringUTFChars(s, nullptr);
    std::string out = chars ? chars : "";
    if (chars) env->ReleaseStringUTFChars(s, chars);
    return out;
}

inline jstring java_string(JNIEnv* env, const std::wstring& text) {
    const std::u16string units = to_utf16(text);
    return env->NewString(reinterpret_cast<const jchar*>(units.data()), static_cast<jsize>(units.size()));
}
// A path of the host as the JDK takes it.
inline jstring java_path(JNIEnv* env, const std::wstring& path) {
#ifdef _WIN32
    return java_string(env, path);
#else
    return java_string(env, widen(os::native_path(path)));
#endif
}

struct Native {
    const char* cls;
    const char* name;
    const char* signature;
    void* fn;
};
// Registers natives of framework classes; false (each logged) if any failed.
bool register_natives(JNIEnv* env, const Native* natives, size_t count);

// android.graphics.{Bitmap, BitmapFactory, Canvas, Paint} and libjnigraphics.so
// (graphics_natives.cpp).
bool register_graphics_natives(JNIEnv* env);
void register_libjnigraphics();
// android.view.{ViewRootImpl, Surface, SurfaceView, InputQueue} (view_natives.cpp).
bool register_view_natives(JNIEnv* env);
// com.axrb.runtime.GlHost: the Java API's OpenGL ES (libgles.cpp).
bool register_gles_natives(JNIEnv* env);
// com.axrb.runtime.SQLiteHost (sqlite_natives.cpp).
bool register_sqlite_natives(JNIEnv* env);
// com.axrb.runtime.OsHost (os_natives.cpp).
bool register_os_natives(JNIEnv* env);
// com.axrb.runtime.MediaHost (media/media_natives.cpp).
bool register_media_natives(JNIEnv* env);
// Hands the display's input to the framework (main thread, in its message
// loop). Stops at a Java exception, which is left pending.
void dispatch_input(JNIEnv* env);

}  // namespace axrb::hle
