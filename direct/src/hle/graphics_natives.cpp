// Natives of android.graphics.{Bitmap, BitmapFactory, Canvas, Paint} and
// libjnigraphics.so, over the canvas of the system (arun::fw::Graphics,
// direct/vm/framework-host/src/render.h). Every bitmap handle from Java is
// checked against the live bitmaps before use.

#include "jni_util.h"

#include "hle.h"
#include "jni_bridge.h"
#include "ui_frame.h"

#include "../log.h"

#include "render.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace axrb::hle {

namespace {

using namespace arun::fw;

Graphics* graphics() {
    static Graphics* instance = [] {
        std::string error;
        Graphics* g = Graphics::Get(&error);
        if (!g) LOGE("graphics", "no canvas: %s", error.c_str());
        return g;
    }();
    return instance;
}

NativeBitmap* bitmap(JNIEnv* env, jlong handle) {
    NativeBitmap* b = graphics() ? graphics()->Validate(handle) : nullptr;
    if (!b) throw_new(env, "java/lang/IllegalArgumentException", "not a live bitmap");
    return b;
}

std::u16string text16(JNIEnv* env, jstring s) {
    if (!s) return {};
    std::u16string out(static_cast<size_t>(env->GetStringLength(s)), u'\0');
    env->GetStringRegion(s, 0, static_cast<jsize>(out.size()), reinterpret_cast<jchar*>(out.data()));
    return out;
}

// The 11 floats of Canvas.state().
bool draw_state(JNIEnv* env, jfloatArray array, arun::fw::DrawState& s) {
    float f[11];
    if (!array || env->GetArrayLength(array) < 11) {
        throw_new(env, "java/lang/IllegalArgumentException", "canvas state");
        return false;
    }
    env->GetFloatArrayRegion(array, 0, 11, f);
    for (int i = 0; i < 6; ++i) s.m[i] = f[i];
    for (int i = 0; i < 4; ++i) s.clip[i] = std::isfinite(f[6 + i]) ? static_cast<int>(std::clamp(f[6 + i], -1e6f, 1e6f)) : 0;
    s.alpha = std::clamp(f[10], 0.0f, 1.0f);
    return true;
}

void paint(JNIEnv* env, DrawCall& c, jint color, jint flags, jfloat stroke, jfloat miter, jfloatArray shader) {
    c.paint.color = static_cast<uint32_t>(color);
    c.paint.flags = flags;
    c.paint.stroke_width = std::isfinite(stroke) && stroke > 0 ? stroke : 0;
    c.paint.miter = std::isfinite(miter) ? miter : 4;
    if (shader) {
        c.shader.resize(static_cast<size_t>(env->GetArrayLength(shader)));
        env->GetFloatArrayRegion(shader, 0, static_cast<jsize>(c.shader.size()), c.shader.data());
    }
}

FontSpec font(jfloat size, jint weight, jint family, jboolean italic) {
    FontSpec f;
    f.size = std::isfinite(size) && size > 0 ? std::min(size, 2048.0f) : 1;
    f.weight = weight;
    f.family = family;
    f.italic = italic;
    return f;
}

// The target and state every draw call starts with, and its end.
#define CANVAS(kind_, ...)                                    \
    NativeBitmap* t = bitmap(env, target);                    \
    DrawCall c{.kind = DrawCall::kind_, .numbers = {__VA_ARGS__}}; \
    if (!t || !draw_state(env, state, c.state)) return
#define DRAW() ui_frame().draw(*graphics(), t, std::move(c))

// --- Canvas ----------------------------------------------------------------------------

void JNICALL canvas_clear(JNIEnv* env, jclass, jlong target, jfloatArray state, jint color, jboolean src) {
    CANVAS(kClear);
    c.paint.color = static_cast<uint32_t>(color);
    c.flag = src != 0;
    DRAW();
}
void JNICALL canvas_rect(JNIEnv* env, jclass, jlong target, jfloatArray state, jfloat l, jfloat top, jfloat r, jfloat b, jfloat rx, jfloat ry,
                         jint color, jint flags, jfloat stroke, jfloat miter, jfloatArray shader) {
    CANVAS(kRect, l, top, r, b, rx, ry);
    paint(env, c, color, flags, stroke, miter, shader);
    DRAW();
}
void JNICALL canvas_oval(JNIEnv* env, jclass, jlong target, jfloatArray state, jfloat l, jfloat top, jfloat r, jfloat b, jint color,
                         jint flags, jfloat stroke, jfloat miter, jfloatArray shader) {
    CANVAS(kOval, l, top, r, b);
    paint(env, c, color, flags, stroke, miter, shader);
    DRAW();
}
void JNICALL canvas_arc(JNIEnv* env, jclass, jlong target, jfloatArray state, jfloat l, jfloat top, jfloat r, jfloat b, jfloat start,
                        jfloat sweep, jboolean center, jint color, jint flags, jfloat stroke, jfloat miter, jfloatArray shader) {
    CANVAS(kArc, l, top, r, b, start, sweep);
    c.flag = center != 0;
    paint(env, c, color, flags, stroke, miter, shader);
    DRAW();
}
void JNICALL canvas_line(JNIEnv* env, jclass, jlong target, jfloatArray state, jfloat x0, jfloat y0, jfloat x1, jfloat y1, jint color,
                         jint flags, jfloat stroke, jfloat miter, jfloatArray shader) {
    CANVAS(kLine, x0, y0, x1, y1);
    paint(env, c, color, flags, stroke, miter, shader);
    DRAW();
}
void JNICALL canvas_path(JNIEnv* env, jclass, jlong target, jfloatArray state, jfloatArray ops, jint count, jboolean even_odd, jint color,
                         jint flags, jfloat stroke, jfloat miter, jfloatArray shader) {
    CANVAS(kPath);
    if (!ops || count < 0 || env->GetArrayLength(ops) < count) return throw_new(env, "java/lang/IllegalArgumentException", "path");
    c.path.resize(static_cast<size_t>(count));
    env->GetFloatArrayRegion(ops, 0, count, c.path.data());
    c.flag = even_odd != 0;
    paint(env, c, color, flags, stroke, miter, shader);
    DRAW();
}
void JNICALL canvas_bitmap(JNIEnv* env, jclass, jlong target, jfloatArray state, jlong source, jfloat sl, jfloat st, jfloat sr, jfloat sb,
                           jfloat dl, jfloat dt, jfloat dr, jfloat db, jint alpha, jboolean filter) {
    CANVAS(kBitmap, sl, st, sr, sb, dl, dt, dr, db);
    c.source = bitmap(env, source);
    if (!c.source) return;
    c.generation = graphics()->Generation(c.source);
    c.source_alpha = graphics()->HasAlpha(c.source);
    c.alpha = alpha;
    c.flag = filter != 0;
    DRAW();
}
void JNICALL canvas_text(JNIEnv* env, jclass, jlong target, jfloatArray state, jstring text, jfloat x, jfloat y, jfloat size, jint weight,
                         jint family, jboolean italic, jint color, jint flags, jfloatArray shader) {
    CANVAS(kText, x, y);
    c.text = text16(env, text);
    c.font = font(size, weight, family, italic);
    paint(env, c, color, flags, 0, 4, shader);
    DRAW();
}
#undef CANVAS
#undef DRAW

// --- Paint -----------------------------------------------------------------------------

jfloat JNICALL paint_measure(JNIEnv* env, jclass, jstring text, jfloat size, jint weight, jint family, jboolean italic) {
    return graphics() ? graphics()->MeasureText(text16(env, text), font(size, weight, family, italic)) : 0;
}
void JNICALL paint_widths(JNIEnv* env, jclass, jstring text, jfloat size, jint weight, jint family, jboolean italic, jfloatArray out) {
    const std::u16string t = text16(env, text);
    if (!out || env->GetArrayLength(out) < static_cast<jsize>(t.size()))
        return throw_new(env, "java/lang/ArrayIndexOutOfBoundsException", "widths");
    std::vector<float> widths(t.size());
    if (graphics()) graphics()->TextWidths(t, font(size, weight, family, italic), widths.data());
    env->SetFloatArrayRegion(out, 0, static_cast<jsize>(widths.size()), widths.data());
}
void JNICALL paint_metrics(JNIEnv* env, jclass, jfloat size, jint weight, jint family, jboolean italic, jfloatArray out) {
    if (!out || env->GetArrayLength(out) < 5) return throw_new(env, "java/lang/IllegalArgumentException", "font metrics");
    if (!graphics()) return;
    const FontMetrics m = graphics()->Metrics(font(size, weight, family, italic));
    const float values[5] = {m.top, m.ascent, m.descent, m.bottom, m.leading};
    env->SetFloatArrayRegion(out, 0, 5, values);
}

// --- Bitmap ----------------------------------------------------------------------------

jlong created(JNIEnv* env, NativeBitmap* b, const std::string& error) {
    if (b) return Graphics::Handle(b);
    throw_new(env, "java/lang/IllegalArgumentException", error);
    return 0;
}
jlong JNICALL bitmap_create(JNIEnv* env, jclass, jint width, jint height, jboolean alpha) {
    std::string error = "no graphics";
    return created(env, graphics() ? graphics()->CreateBitmap(width, height, alpha != 0, &error) : nullptr, error);
}
jlong JNICALL bitmap_copy(JNIEnv* env, jclass, jlong handle, jint x, jint y, jint w, jint h, jint dw, jint dh, jboolean filter) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return 0;
    std::string error;
    return created(env, graphics()->Copy(b, x, y, w, h, dw, dh, filter != 0, &error), error);
}
// Bitmap.nativeFree: the owner is unreachable (com.axrb.runtime.NativeCleaner).
void JNICALL bitmap_free(JNIEnv*, jclass, jlong handle) {
    if (NativeBitmap* b = graphics() ? graphics()->Validate(handle) : nullptr; b && !graphics()->Pinned(b)) {
        ui_frame().before_change(b, true);
        graphics()->Free(b);
    }
}

bool pixel_range(JNIEnv* env, jintArray pixels, jint offset, jint stride, jint w, jint h) {
    if (!pixels || w < 0 || h < 0 || offset < 0 || stride < w) {
        throw_new(env, "java/lang/IllegalArgumentException", "pixel arguments");
        return false;
    }
    if (!w || !h) return false;
    if (static_cast<int64_t>(offset) + static_cast<int64_t>(h - 1) * stride + w > env->GetArrayLength(pixels)) {
        throw_new(env, "java/lang/ArrayIndexOutOfBoundsException", "pixels");
        return false;
    }
    return true;
}
void JNICALL bitmap_get_pixels(JNIEnv* env, jclass, jlong handle, jintArray pixels, jint offset, jint stride, jint x, jint y, jint w, jint h) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b || !pixel_range(env, pixels, offset, stride, w, h)) return;
    std::vector<uint32_t> copy(static_cast<size_t>(w) * h);
    if (!graphics()->GetPixels(b, x, y, w, h, copy.data(), w)) return throw_new(env, "java/lang/IllegalArgumentException", "pixel region");
    for (jint row = 0; row < h; ++row)
        env->SetIntArrayRegion(pixels, offset + row * stride, w, reinterpret_cast<const jint*>(copy.data() + static_cast<size_t>(row) * w));
}
void JNICALL bitmap_set_pixels(JNIEnv* env, jclass, jlong handle, jintArray pixels, jint offset, jint stride, jint x, jint y, jint w, jint h) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b || !pixel_range(env, pixels, offset, stride, w, h)) return;
    std::vector<uint32_t> copy(static_cast<size_t>(w) * h);
    for (jint row = 0; row < h; ++row)
        env->GetIntArrayRegion(pixels, offset + row * stride, w, reinterpret_cast<jint*>(copy.data() + static_cast<size_t>(row) * w));
    ui_frame().before_change(b);
    if (!graphics()->SetPixels(b, x, y, w, h, copy.data(), w)) throw_new(env, "java/lang/IllegalArgumentException", "pixel region");
}
// Bitmap.copyPixelsTo/FromBuffer: premultiplied R, G, B, A bytes, as ARGB_8888 is in memory.
uint32_t swap_red_blue(uint32_t p) { return (p & 0xff00ff00) | (p & 0xff) << 16 | (p >> 16 & 0xff); }
void read_rgba(NativeBitmap* b, uint32_t* out) {
    std::vector<uint32_t> argb;
    graphics()->CopyPixels(b, &argb);
    for (size_t i = 0; i < argb.size(); ++i) out[i] = swap_red_blue(argb[i]);
}
void write_rgba(NativeBitmap* b, const uint32_t* in) {
    const int width = graphics()->Width(b), height = graphics()->Height(b);
    std::vector<uint32_t> argb(static_cast<size_t>(width) * height);
    for (size_t i = 0; i < argb.size(); ++i) argb[i] = swap_red_blue(in[i]);
    ui_frame().before_change(b);
    graphics()->StorePixels(b, argb.data(), width);
}
void JNICALL bitmap_read_rgba(JNIEnv* env, jclass, jlong handle, jbyteArray out) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return;
    std::vector<uint32_t> rgba(static_cast<size_t>(graphics()->Width(b)) * graphics()->Height(b));
    const jsize bytes = static_cast<jsize>(rgba.size() * 4);
    if (!out || env->GetArrayLength(out) < bytes) return throw_new(env, "java/lang/ArrayIndexOutOfBoundsException", "pixels");
    read_rgba(b, rgba.data());
    env->SetByteArrayRegion(out, 0, bytes, reinterpret_cast<const jbyte*>(rgba.data()));
}
void JNICALL bitmap_write_rgba(JNIEnv* env, jclass, jlong handle, jbyteArray in) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return;
    std::vector<uint32_t> rgba(static_cast<size_t>(graphics()->Width(b)) * graphics()->Height(b));
    const jsize bytes = static_cast<jsize>(rgba.size() * 4);
    if (!in || env->GetArrayLength(in) < bytes) return throw_new(env, "java/lang/ArrayIndexOutOfBoundsException", "pixels");
    env->GetByteArrayRegion(in, 0, bytes, reinterpret_cast<jbyte*>(rgba.data()));
    write_rgba(b, rgba.data());
}
void JNICALL bitmap_erase(JNIEnv* env, jclass, jlong handle, jint color) {
    if (NativeBitmap* b = bitmap(env, handle)) {
        ui_frame().before_change(b);
        graphics()->EraseColor(b, static_cast<uint32_t>(color));
    }
}
jboolean JNICALL bitmap_has_alpha(JNIEnv* env, jclass, jlong handle) {
    NativeBitmap* b = bitmap(env, handle);
    return b && graphics()->HasAlpha(b) ? JNI_TRUE : JNI_FALSE;
}
void JNICALL bitmap_set_has_alpha(JNIEnv* env, jclass, jlong handle, jboolean alpha) {
    if (NativeBitmap* b = bitmap(env, handle)) {
        ui_frame().before_change(b);
        graphics()->SetHasAlpha(b, alpha != 0);
    }
}
jlong JNICALL bitmap_generation(JNIEnv* env, jclass, jlong handle) {
    NativeBitmap* b = bitmap(env, handle);
    return b ? static_cast<jlong>(graphics()->Generation(b)) : 0;
}
jbyteArray JNICALL bitmap_compress(JNIEnv* env, jclass, jlong handle, jint format, jint quality) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return nullptr;
    std::string error;
    const std::vector<uint8_t> data = graphics()->Encode(b, format, quality, &error);
    if (data.empty()) return nullptr;
    jbyteArray out = env->NewByteArray(static_cast<jsize>(data.size()));
    if (out) env->SetByteArrayRegion(out, 0, static_cast<jsize>(data.size()), reinterpret_cast<const jbyte*>(data.data()));
    return out;
}

// --- BitmapFactory -----------------------------------------------------------------------

std::vector<uint8_t> byte_range(JNIEnv* env, jbyteArray data, jint offset, jint length) {
    if (!data || offset < 0 || length < 0 || static_cast<int64_t>(offset) + length > env->GetArrayLength(data)) {
        throw_new(env, "java/lang/ArrayIndexOutOfBoundsException", "image data");
        return {};
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    env->GetByteArrayRegion(data, offset, length, reinterpret_cast<jbyte*>(bytes.data()));
    return bytes;
}
jboolean JNICALL factory_bounds(JNIEnv* env, jclass, jbyteArray data, jint offset, jint length, jintArray out) {
    const std::vector<uint8_t> bytes = byte_range(env, data, offset, length);
    int size[2] = {};
    if (bytes.empty() || !graphics() || !out || env->GetArrayLength(out) < 2 || !graphics()->DecodeBounds(bytes, &size[0], &size[1])) return JNI_FALSE;
    env->SetIntArrayRegion(out, 0, 2, reinterpret_cast<const jint*>(size));
    return JNI_TRUE;
}
jlong JNICALL factory_decode(JNIEnv* env, jclass, jbyteArray data, jint offset, jint length, jint width, jint height) {
    const std::vector<uint8_t> bytes = byte_range(env, data, offset, length);
    if (bytes.empty() || !graphics()) return 0;
    std::string error;
    NativeBitmap* b = graphics()->Decode(bytes, width, height, &error);
    return b ? Graphics::Handle(b) : 0;
}

// --- libjnigraphics.so ----------------------------------------------------------------------
// Bitmaps are kept as BGRA and handed to native code as RGBA in a copy,
// written back when it unlocks them.

struct BitmapInfo {
    uint32_t width, height, stride;
    int32_t format;  // ANDROID_BITMAP_FORMAT_RGBA_8888
    uint32_t flags;  // alpha: 0 premultiplied, 1 opaque
};
constexpr int kBitmapBadParameter = -1, kBitmapFailed = -3;

std::mutex g_locked_lock;
struct Locked {
    std::unique_ptr<uint32_t[]> pixels;
    int count = 0;
};
std::map<NativeBitmap*, Locked> g_locked;

NativeBitmap* bitmap_of(uint64_t object) {
    if (!object || !graphics()) return nullptr;
    JNIEnv* env = jni::host_env();
    auto o = reinterpret_cast<jobject>(object);
    jclass cls = env->GetObjectClass(o);
    jfieldID field = env->GetFieldID(cls, "mNativePtr", "J");
    env->DeleteLocalRef(cls);
    if (!field) {
        env->ExceptionClear();
        return nullptr;
    }
    return graphics()->Validate(env->GetLongField(o, field));
}
int AndroidBitmap_getInfo_(uint64_t, uint64_t object, BitmapInfo* info) {
    NativeBitmap* b = bitmap_of(object);
    if (!b || !info) return kBitmapBadParameter;
    info->width = static_cast<uint32_t>(graphics()->Width(b));
    info->height = static_cast<uint32_t>(graphics()->Height(b));
    info->stride = info->width * 4;
    info->format = 1;
    info->flags = graphics()->HasAlpha(b) ? 0 : 1;
    return 0;
}
int AndroidBitmap_lockPixels_(uint64_t, uint64_t object, uint64_t* pixels) {
    NativeBitmap* b = bitmap_of(object);
    if (!b) return kBitmapBadParameter;
    std::lock_guard<std::mutex> held(g_locked_lock);
    Locked& l = g_locked[b];
    if (l.count++ == 0) {
        l.pixels = std::make_unique<uint32_t[]>(static_cast<size_t>(graphics()->Width(b)) * graphics()->Height(b));
        read_rgba(b, l.pixels.get());
    }
    if (pixels) *pixels = reinterpret_cast<uint64_t>(l.pixels.get());
    return 0;
}
int AndroidBitmap_getDataSpace_(uint64_t, uint64_t object) {
    return bitmap_of(object) ? 142671872 : -1;  // ADATASPACE_SRGB
}
int AndroidBitmap_unlockPixels_(uint64_t, uint64_t object) {
    NativeBitmap* b = bitmap_of(object);
    if (!b) return kBitmapBadParameter;
    std::lock_guard<std::mutex> held(g_locked_lock);
    auto it = g_locked.find(b);
    if (it == g_locked.end()) return kBitmapFailed;
    if (--it->second.count == 0) {
        write_rgba(b, it->second.pixels.get());
        g_locked.erase(it);
    }
    return 0;
}

}  // namespace

void register_libjnigraphics() {
    HostLibrary& lib = host_library("libjnigraphics.so");
    lib.fn<&AndroidBitmap_getInfo_>("AndroidBitmap_getInfo");
    lib.fn<&AndroidBitmap_lockPixels_>("AndroidBitmap_lockPixels");
    lib.fn<&AndroidBitmap_getDataSpace_>("AndroidBitmap_getDataSpace");
    lib.fn<&AndroidBitmap_unlockPixels_>("AndroidBitmap_unlockPixels");
}

bool register_graphics_natives(JNIEnv* env) {
    static const char kCanvas[] = "android/graphics/Canvas", kPaint[] = "android/graphics/Paint", kBitmap[] = "android/graphics/Bitmap",
                      kFactory[] = "android/graphics/BitmapFactory";
    const Native natives[] = {
        {kCanvas, "nativeClear", "(J[FIZ)V", (void*)&canvas_clear},
        {kCanvas, "nativeDrawRect", "(J[FFFFFFFIIFF[F)V", (void*)&canvas_rect},
        {kCanvas, "nativeDrawOval", "(J[FFFFFIIFF[F)V", (void*)&canvas_oval},
        {kCanvas, "nativeDrawArc", "(J[FFFFFFFZIIFF[F)V", (void*)&canvas_arc},
        {kCanvas, "nativeDrawLine", "(J[FFFFFIIFF[F)V", (void*)&canvas_line},
        {kCanvas, "nativeDrawPath", "(J[F[FIZIIFF[F)V", (void*)&canvas_path},
        {kCanvas, "nativeDrawBitmap", "(J[FJFFFFFFFFIZ)V", (void*)&canvas_bitmap},
        {kCanvas, "nativeDrawText", "(J[FLjava/lang/String;FFFIIZII[F)V", (void*)&canvas_text},
        {kPaint, "nativeMeasureText", "(Ljava/lang/String;FIIZ)F", (void*)&paint_measure},
        {kPaint, "nativeGetTextWidths", "(Ljava/lang/String;FIIZ[F)V", (void*)&paint_widths},
        {kPaint, "nativeFontMetrics", "(FIIZ[F)V", (void*)&paint_metrics},
        {kBitmap, "nativeCreate", "(IIZ)J", (void*)&bitmap_create},
        {kBitmap, "nativeCopy", "(JIIIIIIZ)J", (void*)&bitmap_copy},
        {kBitmap, "nativeFree", "(J)V", (void*)&bitmap_free},
        {kBitmap, "nativeGetPixels", "(J[IIIIIII)V", (void*)&bitmap_get_pixels},
        {kBitmap, "nativeSetPixels", "(J[IIIIIII)V", (void*)&bitmap_set_pixels},
        {kBitmap, "nativeReadRgba", "(J[B)V", (void*)&bitmap_read_rgba},
        {kBitmap, "nativeWriteRgba", "(J[B)V", (void*)&bitmap_write_rgba},
        {kBitmap, "nativeErase", "(JI)V", (void*)&bitmap_erase},
        {kBitmap, "nativeHasAlpha", "(J)Z", (void*)&bitmap_has_alpha},
        {kBitmap, "nativeSetHasAlpha", "(JZ)V", (void*)&bitmap_set_has_alpha},
        {kBitmap, "nativeGeneration", "(J)J", (void*)&bitmap_generation},
        {kBitmap, "nativeCompress", "(JII)[B", (void*)&bitmap_compress},
        {kFactory, "nativeDecodeBounds", "([BII[I)Z", (void*)&factory_bounds},
        {kFactory, "nativeDecode", "([BIIII)J", (void*)&factory_decode},
    };
    return register_natives(env, natives, std::size(natives));
}

}  // namespace axrb::hle
