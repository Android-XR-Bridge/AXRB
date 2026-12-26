// Natives of the framework's windows, surfaces and input
// (android.view.{ViewRootImpl, Surface, InputQueue}) on the display (display.h).

#include "jni_util.h"

#include "display.h"
#include "question.h"
#include "libandroid.h"
#include "libandroid_input.h"

#include "../log.h"

#include "render.h"

#include <mutex>
#include <vector>

namespace axrb::hle {

namespace {

// --- ViewRootImpl: the host window --------------------------------------------------

jlong JNICALL open_window(JNIEnv* env, jclass, jstring title, jintArray out) {
    int size[2] = {};
    std::string error;
    const int64_t handle = display_open(utf8(env, title), size, error);
    if (!error.empty()) {
        throw_new(env, "java/lang/RuntimeException", "cannot open the display: " + error);
        return 0;
    }
    if (out && env->GetArrayLength(out) >= 2) env->SetIntArrayRegion(out, 0, 2, reinterpret_cast<const jint*>(size));
    return handle;
}
void JNICALL set_title(JNIEnv* env, jclass, jlong, jstring title) { display_set_title(utf8(env, title)); }
void JNICALL set_icon(JNIEnv* env, jclass, jintArray pixels, jint width, jint height) {
    if (!pixels || width <= 0 || height <= 0 || width > 1024 || height > 1024 || env->GetArrayLength(pixels) < width * height) return;
    std::vector<uint32_t> argb(static_cast<size_t>(width) * height);
    env->GetIntArrayRegion(pixels, 0, width * height, reinterpret_cast<jint*>(argb.data()));
    display_set_icon(argb, width, height);
}
void JNICALL present(JNIEnv*, jclass, jlong) { display_present(); }
void JNICALL close_window(JNIEnv*, jclass, jlong) { display_close(); }
jboolean JNICALL draws_slowly(JNIEnv*, jclass) { return display_draws_slowly(); }

// --- Surface --------------------------------------------------------------------------

void JNICALL surface_geometry(JNIEnv*, jclass, jlong handle, jint x, jint y, jint width, jint height, jboolean visible, jboolean on_top) {
    surface_set_geometry(static_cast<uint64_t>(handle), x, y, width, height, visible != 0, on_top != 0);
}
void JNICALL surface_free(JNIEnv*, jclass, jlong handle) { surface_release(static_cast<uint64_t>(handle)); }
// Surface.unlockCanvasAndPost: the canvas' bitmap becomes the surface's content.
void JNICALL surface_resized(JNIEnv*, jclass, jlong handle, jint width, jint height) {
    native_window_resized(static_cast<uint64_t>(handle), width, height);
}
void JNICALL surface_post_bitmap(JNIEnv*, jclass, jlong handle, jlong bitmap) {
    display_prepare_canvas(bitmap);  // for the next frame
    std::string error;
    display_minimized_turn(static_cast<uint64_t>(handle));
    arun::fw::Graphics* g = arun::fw::Graphics::Get(&error);
    arun::fw::NativeBitmap* b = g ? g->Validate(bitmap) : nullptr;
    if (!b) return;
    surface_post(static_cast<uint64_t>(handle), g->Width(b), g->Height(b), [&](std::vector<uint32_t>& pixels) { g->CopyPixels(b, &pixels); });
}
// Frames of video surfaces: nothing produces any here yet.
jlong JNICALL surface_read_frame(JNIEnv*, jclass, jlong, jlong, jint, jint, jlong serial) { return serial; }

// --- InputQueue -------------------------------------------------------------------------

jlong JNICALL queue_init(JNIEnv*, jclass) { return reinterpret_cast<jlong>(input_queue_new()); }
void JNICALL queue_dispose(JNIEnv*, jclass, jlong queue) { input_queue_delete(reinterpret_cast<InputQueueHle*>(queue)); }
void JNICALL queue_send_motion(JNIEnv*, jclass, jlong queue, jint source, jint action, jfloat x, jfloat y, jfloat raw_x, jfloat raw_y,
                               jfloat vscroll, jlong down_time, jlong event_time) {
    NativeInputEvent e;
    e.type = 2;
    e.source = source;
    e.action = action;
    e.x = x;
    e.y = y;
    e.raw_x = raw_x;
    e.raw_y = raw_y;
    e.vscroll = vscroll;
    e.down_time = down_time * 1000000;
    e.event_time = event_time * 1000000;
    input_queue_send(reinterpret_cast<InputQueueHle*>(queue), e);
}
void JNICALL queue_send_key(JNIEnv*, jclass, jlong queue, jint source, jint action, jint key_code, jint unicode, jint meta, jint repeat,
                            jlong down_time, jlong event_time) {
    NativeInputEvent e;
    e.type = 1;
    e.device = -1;
    e.source = source;
    e.action = action;
    e.key_code = key_code;
    e.unicode = unicode;
    e.meta = meta;
    e.repeat = repeat;
    e.down_time = down_time * 1000000;
    e.event_time = event_time * 1000000;
    input_queue_send(reinterpret_cast<InputQueueHle*>(queue), e);
}

}  // namespace

void dispatch_input(JNIEnv* env) {
    static jclass cls = nullptr;
    static jmethodID pointer, key, scroll, resize, back, unhandled_key, answered;
    static jclass question = nullptr;
    if (!cls) {
        jclass c = env->FindClass("android/view/ViewRootImpl");
        if (!c) return;
        pointer = env->GetStaticMethodID(c, "dispatchPointer", "(IFFJ[F[J)V");
        key = env->GetStaticMethodID(c, "dispatchKey", "(IIIIIJ)V");
        scroll = env->GetStaticMethodID(c, "dispatchScroll", "(FFFJ)V");
        resize = env->GetStaticMethodID(c, "dispatchResize", "(II)V");
        back = env->GetStaticMethodID(c, "dispatchBack", "()V");
        unhandled_key = env->GetStaticMethodID(c, "dispatchUnhandledKey", "(IIIIIJ)V");
        jclass q = env->FindClass("com/axrb/runtime/DesktopQuestion");
        if (!q) return;
        answered = env->GetStaticMethodID(q, "answered", "(JI)V");
        if (env->ExceptionCheck()) return;
        question = static_cast<jclass>(env->NewGlobalRef(q));
        cls = static_cast<jclass>(env->NewGlobalRef(c));
    }
    DisplayEvent e;
    while (!env->ExceptionCheck() && display_next_event(e)) {
        switch (e.kind) {
            case DisplayEvent::kPointer: {
                jfloatArray moves = nullptr;
                jlongArray times = nullptr;
                if (const jsize n = static_cast<jsize>(e.history.size())) {
                    moves = env->NewFloatArray(n * 2);
                    times = env->NewLongArray(n);
                    if (!moves || !times) break;
                    for (jsize i = 0; i < n; ++i) {
                        const jfloat xy[] = {e.history[i].x, e.history[i].y};
                        const jlong time = e.history[i].time;
                        env->SetFloatArrayRegion(moves, i * 2, 2, xy);
                        env->SetLongArrayRegion(times, i, 1, &time);
                    }
                }
                env->CallStaticVoidMethod(cls, pointer, e.action, static_cast<jdouble>(e.x), static_cast<jdouble>(e.y), static_cast<jlong>(e.time), moves, times);
                env->DeleteLocalRef(moves);
                env->DeleteLocalRef(times);
                break;
            }
            case DisplayEvent::kKey:
                env->CallStaticVoidMethod(cls, key, e.action, e.key_code, e.unicode, e.meta, e.repeat, static_cast<jlong>(e.time));
                break;
            case DisplayEvent::kUnhandledKey:
                env->CallStaticVoidMethod(cls, unhandled_key, e.action, e.key_code, e.unicode, e.meta, e.repeat, static_cast<jlong>(e.time));
                break;
            case DisplayEvent::kScroll:
                env->CallStaticVoidMethod(cls, scroll, static_cast<jdouble>(e.x), static_cast<jdouble>(e.y), static_cast<jdouble>(e.scroll),
                                          static_cast<jlong>(e.time));
                break;
            case DisplayEvent::kResize: env->CallStaticVoidMethod(cls, resize, e.width, e.height); break;
            case DisplayEvent::kAnswer: env->CallStaticVoidMethod(question, answered, static_cast<jlong>(e.question), e.action); break;
            case DisplayEvent::kBack: env->CallStaticVoidMethod(cls, back); break;
        }
    }
}

namespace {
jboolean JNICALL keyboard_show(JNIEnv* env, jclass, jstring text, jstring hint, jboolean secret) {
    return display_show_keyboard({utf8(env, text), utf8(env, hint), secret != JNI_FALSE});
}
jboolean JNICALL keyboard_hide(JNIEnv*, jclass) { return display_hide_keyboard(); }
void JNICALL ask(JNIEnv* env, jclass, jlong id, jstring caption, jstring title, jstring text, jobjectArray answers, jboolean cancelable) {
    Question q{utf8(env, caption), utf8(env, title), utf8(env, text), {}, cancelable != JNI_FALSE};
    for (jsize i = 0, n = env->GetArrayLength(answers); i < n; ++i) {
        jstring answer = static_cast<jstring>(env->GetObjectArrayElement(answers, i));
        q.answers.push_back(utf8(env, answer));
        env->DeleteLocalRef(answer);
    }
    display_ask(id, q);
}
void JNICALL ask_no_more(JNIEnv*, jclass, jlong id) { display_ask_no_more(id); }
jboolean JNICALL keyboard_shown(JNIEnv*, jclass) { return display_keyboard_shown(); }
}  // namespace

bool register_view_natives(JNIEnv* env) {
    // Keys native code left unhandled go to the views, as on Android: BACK
    // then leaves the activity.
    set_unhandled_key_handler([](const NativeInputEvent& e) {
        DisplayEvent key;
        key.kind = DisplayEvent::kUnhandledKey;
        key.action = e.action;
        key.key_code = e.key_code;
        key.unicode = e.unicode;
        key.meta = e.meta;
        key.repeat = e.repeat;
        key.time = e.event_time / 1000000;
        display_push_event(key);
    });
    static const char kRoot[] = "android/view/ViewRootImpl", kSurface[] = "android/view/Surface", kQueue[] = "android/view/InputQueue",
                      kInput[] = "android/view/inputmethod/InputMethodManager", kQuestion[] = "com/axrb/runtime/DesktopQuestion";
    const Native natives[] = {
        {kInput, "nativeShow", "(Ljava/lang/String;Ljava/lang/String;Z)Z", (void*)&keyboard_show},
        {kQuestion, "nativeAsk", "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Z)V", (void*)&ask},
        {kQuestion, "nativeClose", "(J)V", (void*)&ask_no_more},
        {kInput, "nativeHide", "()Z", (void*)&keyboard_hide},
        {kInput, "nativeIsShown", "()Z", (void*)&keyboard_shown},
        {kRoot, "nativeOpenWindow", "(Ljava/lang/String;[I)J", (void*)&open_window},
        {kRoot, "nativeSetTitle", "(JLjava/lang/String;)V", (void*)&set_title},
        {kRoot, "nativeSetIcon", "([III)V", (void*)&set_icon},
        {kRoot, "nativePresent", "(J)V", (void*)&present},
        {kRoot, "nativeDrawsSlowly", "()Z", (void*)&draws_slowly},
        {kRoot, "nativeCloseWindow", "(J)V", (void*)&close_window},
        {kSurface, "nativeSetGeometry", "(JIIIIZZ)V", (void*)&surface_geometry},
        {kSurface, "nativeSetSize", "(JII)V", (void*)&surface_resized},
        {kSurface, "nativeRelease", "(J)V", (void*)&surface_free},
        {kSurface, "nativePostBitmap", "(JJ)V", (void*)&surface_post_bitmap},
        {kSurface, "nativeReadFrame", "(JJIIJ)J", (void*)&surface_read_frame},
        {kQueue, "nativeInit", "()J", (void*)&queue_init},
        {kQueue, "nativeDispose", "(J)V", (void*)&queue_dispose},
        {kQueue, "nativeSendMotion", "(JIIFFFFFJJ)V", (void*)&queue_send_motion},
        {kQueue, "nativeSendKey", "(JIIIIIIJJ)V", (void*)&queue_send_key},
    };
    return register_natives(env, natives, std::size(natives));
}

}  // namespace axrb::hle
