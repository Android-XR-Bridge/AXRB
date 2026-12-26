// Natives of android.graphics.{Bitmap, BitmapFactory, Canvas, Paint} and
// libjnigraphics.so, over the canvas of the system (arun::fw::Graphics,
// direct/vm/framework-host/src/render.h). Every bitmap handle from Java is
// checked against the live bitmaps before use.

#include "jni_util.h"

#include "bitmap_pixels.h"
#include "color_filter.h"
#include "hle.h"
#include "jni_bridge.h"
#include "sweep_gradient.h"
#include "ui_frame.h"

#include "../log.h"

#include "render.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <utility>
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

// The floats of Canvas.state(): 14, and the clip paths.
bool draw_state(JNIEnv* env, jfloatArray array, State& s) {
    float f[14];
    const jsize count = array ? env->GetArrayLength(array) : 0;
    if (count < 14) {
        throw_new(env, "java/lang/IllegalArgumentException", "canvas state");
        return false;
    }
    env->GetFloatArrayRegion(array, 0, 14, f);
    if (count > 14) {
        s.clip_paths.resize(static_cast<size_t>(count) - 14);
        env->GetFloatArrayRegion(array, 14, count - 14, s.clip_paths.data());
        s.paths_at[0] = f[12], s.paths_at[1] = f[13];
    }
    for (int i = 0; i < 6; ++i) s.m[i] = f[i];
    for (int i = 0; i < 4; ++i) s.clip[i] = std::isfinite(f[6 + i]) ? static_cast<int>(std::clamp(f[6 + i], -1e6f, 1e6f)) : 0;
    s.alpha = std::clamp(f[10], 0.0f, 1.0f);
    s.mode = static_cast<int>(f[11]);
    return true;
}

void take_source(DrawCall& c, NativeBitmap* b) {
    c.source = b;
    c.has_source = true;
    c.generation = graphics()->Generation(b);
    c.source_alpha = graphics()->HasAlpha(b);
}
void paint(JNIEnv* env, DrawCall& c, jint color, jint flags, jfloat stroke, jfloat miter, jfloatArray shader) {
    c.paint.color = static_cast<uint32_t>(color);
    c.paint.flags = flags;
    c.paint.stroke_width = std::isfinite(stroke) && stroke > 0 ? stroke : 0;
    c.paint.miter = std::isfinite(miter) ? miter : 4;
    if (shader) {
        c.shader.resize(static_cast<size_t>(env->GetArrayLength(shader)));
        env->GetFloatArrayRegion(shader, 0, static_cast<jsize>(c.shader.size()), c.shader.data());
        if (c.shader.size() == 14 && c.shader[0] == 3) {  // BitmapShader.spec()
            uint64_t handle = 0;
            for (size_t i = 10; i < 14; ++i) handle = handle << 16 | static_cast<uint16_t>(c.shader[i]);
            if (NativeBitmap* b = graphics()->Validate(static_cast<int64_t>(handle))) take_source(c, b);
        }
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

// AXRB_DIRECT_BLEND=0 draws as before there were modes and layers: Canvas.java then asks for neither.
// 2: a shader can also be a bitmap, which only the renderer of Windows paints.
jint JNICALL canvas_blends(JNIEnv*, jclass) {
    const char* setting = std::getenv("AXRB_DIRECT_BLEND");
    if (setting && setting[0] == '0') return 0;
#if defined(_WIN32)
    return 2;
#else
    return 1;
#endif
}
jint JNICALL canvas_clips_paths(JNIEnv*, jclass) { return static_cast<jint>(clip_paths()); }
void JNICALL canvas_clear(JNIEnv* env, jclass, jlong target, jfloatArray state, jint color) {
    CANVAS(kClear);
    c.paint.color = static_cast<uint32_t>(color);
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
    NativeBitmap* b = bitmap(env, source);
    if (!b) return;
    take_source(c, b);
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

// Whole bitmaps are copied in one pass (bitmap_pixels.h). AXRB_DIRECT_QUICK_PIXELS=0, or a
// pass that fails, leaves it to the functions below and to the loop of GLUtils.
bool quick_pixels() {
    static const bool on = [] {
        const char* setting = std::getenv("AXRB_DIRECT_QUICK_PIXELS");
        return !(setting && setting[0] == '0');
    }();
    return on;
}

// Memory for such copies. What was given back serves the next copy, as fresh memory costs more
// than the copy itself: at most four pieces and 32 MB, two bitmaps of 2048x2048, wait for that.
class PixelMemory {
public:
    // Of any content; null if there is no memory.
    static uint8_t* take(size_t size) {
        std::lock_guard<std::mutex> held(lock_);
        Piece* best = nullptr;
        for (Piece& p : pieces_)
            if (!p.used && p.size >= size && (!best || p.size < best->size)) best = &p;
        if (best) {
            best->used = true;
            return best->memory.get();
        }
        std::unique_ptr<uint8_t[]> memory(new (std::nothrow) uint8_t[size]);
        if (!memory) return nullptr;
        pieces_.push_back({std::move(memory), size, true});
        return pieces_.back().memory.get();
    }
    // Nothing happens for memory of others.
    static void give(const void* memory) {
        std::lock_guard<std::mutex> held(lock_);
        const auto it = std::find_if(pieces_.begin(), pieces_.end(), [&](const Piece& p) { return p.memory.get() == memory; });
        if (it == pieces_.end()) return;
        it->used = false;
        std::rotate(it, it + 1, pieces_.end());  // the last one is given up last
        size_t count = 0, bytes = 0;
        for (size_t i = pieces_.size(); i-- > 0;) {
            if (pieces_[i].used) continue;
            if (quick_pixels() && count < 4 && bytes + pieces_[i].size <= size_t{32} << 20) ++count, bytes += pieces_[i].size;
            else pieces_.erase(pieces_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

private:
    struct Piece {
        std::unique_ptr<uint8_t[]> memory;
        size_t size;
        bool used;
    };
    static inline std::mutex lock_;
    static inline std::vector<Piece>& pieces_ = *new std::vector<Piece>;  // threads may copy until the process has ended
};
struct GiveBack {
    void operator()(uint8_t* memory) const { PixelMemory::give(memory); }
};
using PixelCopy = std::unique_ptr<uint8_t[], GiveBack>;

bool done_in_one_pass(NativeBitmap* b, int width, int height, bool write, const Graphics::RowUse& use) {
    if (!quick_pixels()) return false;
    if (write) ui_frame().before_change(b);
    if (graphics()->ForEachRow(b, width, height, write, use)) return true;
    static std::atomic<bool> told{false};
    if (!told.exchange(true)) LOGW("graphics", "a %dx%d bitmap could not be copied in one pass", width, height);
    return false;
}
bool quick_read(NativeBitmap* b, int width, int height, uint8_t* to, int size = 4, Colours colours = Colours::kStored) {
    return done_in_one_pass(b, width, height, false, [&](int y, uint32_t* row, bool has_alpha) {
        read_row(row, width, has_alpha, colours, to + static_cast<size_t>(y) * width * bytes_of(size), size);
    });
}
bool quick_write(NativeBitmap* b, int width, int height, const uint8_t* from, int size = 4) {
    return done_in_one_pass(b, width, height, true, [&](int y, uint32_t* row, bool has_alpha) {
        write_row(from + static_cast<size_t>(y) * width * bytes_of(size), width, has_alpha, row, size);
    });
}

// `memory` is a direct buffer or an array of numbers, `pixel` the layout there as in bitmap_pixels.h.
jboolean JNICALL bitmap_copy_pixels(JNIEnv* env, jclass, jlong handle, jint width, jint height, jint pixel, jobject memory, jboolean array,
                                    jlong start, jboolean to_bitmap) {
    NativeBitmap* b = graphics() ? graphics()->Validate(handle) : nullptr;
    if (!b || !quick_pixels()) return JNI_FALSE;
    if (!array) {
        auto* at = static_cast<uint8_t*>(env->GetDirectBufferAddress(memory));
        return at && (to_bitmap ? quick_write(b, width, height, at + start, pixel) : quick_read(b, width, height, at + start, pixel));
    }
    // The collector may have to wait while the array is held, so nothing here waits for the canvas then.
    const size_t size = static_cast<size_t>(width) * height * bytes_of(pixel);
    const PixelCopy copy(PixelMemory::take(size));
    if (!copy || (!to_bitmap && !quick_read(b, width, height, copy.get(), pixel))) return JNI_FALSE;
    auto* at = static_cast<uint8_t*>(env->GetPrimitiveArrayCritical(static_cast<jarray>(memory), nullptr));
    if (!at) return JNI_FALSE;
    if (to_bitmap) std::memcpy(copy.get(), at + start, size);
    else std::memcpy(at + start, copy.get(), size);
    env->ReleasePrimitiveArrayCritical(static_cast<jarray>(memory), at, to_bitmap ? JNI_ABORT : 0);
    return !to_bitmap || quick_write(b, width, height, copy.get(), pixel);
}

jobject JNICALL glutils_pixels(JNIEnv* env, jclass, jlong handle, jint width, jint height, jint size, jboolean premultiplied) {
    NativeBitmap* b = graphics() ? graphics()->Validate(handle) : nullptr;
    if (!b || !quick_pixels()) return nullptr;
    const size_t bytes = static_cast<size_t>(width) * height * size;
    // 5-6-5 words are of the colours without alpha, whatever the bitmap.
    const Colours colours = size == 1 ? Colours::kStored : size > 2 && premultiplied ? Colours::kPremultiplied : Colours::kStraight;
    PixelCopy copy(PixelMemory::take(bytes));
    if (!copy || !quick_read(b, width, height, copy.get(), size, colours)) return nullptr;
    jobject buffer = env->NewDirectByteBuffer(copy.get(), static_cast<jlong>(bytes));
    if (buffer) copy.release();
    return buffer;
}
void JNICALL glutils_done(JNIEnv* env, jclass, jobject buffer) { PixelMemory::give(env->GetDirectBufferAddress(buffer)); }

// Bitmap.copyPixelsTo/FromBuffer: the bytes that Android has in memory, for ARGB_8888 (`size` 4)
// premultiplied R, G, B, A.
void read_pixels(NativeBitmap* b, uint8_t* out, int size) {
    std::vector<uint32_t> argb;
    graphics()->CopyPixels(b, &argb);
    if (size != 4) return read_row(argb.data(), static_cast<int>(argb.size()), true, Colours::kStored, out, size);
    for (size_t i = 0; i < argb.size(); ++i) argb[i] = swap_red_blue(argb[i]);
    std::memcpy(out, argb.data(), argb.size() * 4);
}
void write_pixels(NativeBitmap* b, const uint8_t* in, int size) {
    std::vector<uint32_t> argb;
    graphics()->CopyPixels(b, &argb);
    write_row(in, static_cast<int>(argb.size()), true, argb.data(), size);
    ui_frame().before_change(b);
    graphics()->StorePixels(b, argb.data(), graphics()->Width(b));
}
void JNICALL bitmap_read_pixels(JNIEnv* env, jclass, jlong handle, jbyteArray out, jint size) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return;
    std::vector<uint8_t> pixels(static_cast<size_t>(graphics()->Width(b)) * graphics()->Height(b) * bytes_of(size));
    const jsize bytes = static_cast<jsize>(pixels.size());
    if (!out || env->GetArrayLength(out) < bytes) return throw_new(env, "java/lang/ArrayIndexOutOfBoundsException", "pixels");
    read_pixels(b, pixels.data(), size);
    env->SetByteArrayRegion(out, 0, bytes, reinterpret_cast<const jbyte*>(pixels.data()));
}
void JNICALL bitmap_write_pixels(JNIEnv* env, jclass, jlong handle, jbyteArray in, jint size) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return;
    std::vector<uint8_t> pixels(static_cast<size_t>(graphics()->Width(b)) * graphics()->Height(b) * bytes_of(size));
    const jsize bytes = static_cast<jsize>(pixels.size());
    if (!in || env->GetArrayLength(in) < bytes) return throw_new(env, "java/lang/ArrayIndexOutOfBoundsException", "pixels");
    env->GetByteArrayRegion(in, 0, bytes, reinterpret_cast<jbyte*>(pixels.data()));
    write_pixels(b, pixels.data(), size);
}
std::vector<int32_t> filter_spec(JNIEnv* env, jintArray filter) {
    std::vector<int32_t> spec(filter ? static_cast<size_t>(env->GetArrayLength(filter)) : 0);
    if (filter) env->GetIntArrayRegion(filter, 0, static_cast<jsize>(spec.size()), reinterpret_cast<jint*>(spec.data()));
    return spec;
}
jint JNICALL color_filter(JNIEnv* env, jclass, jint color, jintArray filter) {
    return static_cast<jint>(ColorFilter(filter_spec(env, filter)).color(static_cast<uint32_t>(color)));
}
// An ARGB_8888 bitmap of a part of this one: for a mask its alpha, all in `color`, otherwise its
// pixels with the alpha of `color`; then through the filter, if there is one.
jlong JNICALL bitmap_filtered(JNIEnv* env, jclass, jlong handle, jint x, jint y, jint w, jint h, jboolean mask, jint color, jintArray filter) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return 0;
    const int width = graphics()->Width(b), height = graphics()->Height(b);
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x > width - w || y > height - h) return created(env, nullptr, "bitmap region out of range");
    const auto c = static_cast<uint32_t>(color);
    uint32_t of_alpha[256];
    for (uint32_t a = 0; a < 256; ++a) of_alpha[a] = modes::scaled(c | 0xff000000u, (a * (c >> 24) + 127) / 255);
    const ColorFilter colors(filter_spec(env, filter));
    std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
    graphics()->ForEachRow(b, width, height, false, [&](int row, uint32_t* p, bool has_alpha) {
        if (row < y || row >= y + h) return;
        const int count = w;
        const uint32_t *from = p + x, opaque = has_alpha ? 0 : 0xff000000u;
        uint32_t* to = pixels.data() + static_cast<size_t>(row - y) * count;
        if (mask) {
            for (int i = 0; i < count; ++i) to[i] = of_alpha[(from[i] | opaque) >> 24];
        } else {
            modes::copy_words(from, count, has_alpha, c >> 24, to);
        }
        if (filter) colors.words(to, count);
    });
    std::string error;
    NativeBitmap* filtered = graphics()->CreateBitmap(w, h, true, &error);
    if (filtered) graphics()->StorePixels(filtered, pixels.data(), w);
    return created(env, filtered, error);
}
void JNICALL bitmap_sweep(JNIEnv* env, jclass, jlong handle, jfloatArray matrix, jintArray colours, jfloatArray positions) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return;
    float m[6];
    env->GetFloatArrayRegion(matrix, 0, 6, m);
    const std::vector<int32_t> words = filter_spec(env, colours);
    std::vector<float> at(positions ? words.size() : 0);
    if (positions) env->GetFloatArrayRegion(positions, 0, static_cast<jsize>(at.size()), at.data());
    const SweepGradient sweep(words.data(), positions ? at.data() : nullptr, static_cast<int>(words.size()), m);
    const int width = graphics()->Width(b), height = graphics()->Height(b);
    ui_frame().before_change(b);
    graphics()->ForEachRow(b, width, height, true, [&](int y, uint32_t* p, bool) { sweep.row(y, width, p); });
}
// Bitmap.reconfigure. The canvas has no bitmaps with room to spare, so another size means new pixels: Android
// promises nothing about them. Whoever has the handle still has the bitmap.
void JNICALL bitmap_reconfigure(JNIEnv* env, jclass, jlong handle, jint width, jint height, jboolean alpha) {
    NativeBitmap* b = bitmap(env, handle);
    if (!b) return;
    std::string error;
    ui_frame().before_change(b);
    if (graphics()->Width(b) == width && graphics()->Height(b) == height)
        graphics()->ForEachRow(b, width, height, true, [](int, uint32_t*, bool) {});  // a new generation
    else if (!graphics()->Resize(b, width, height, alpha ? 0 : 0xff000000u, &error))
        return throw_new(env, "java/lang/IllegalArgumentException", error);
    graphics()->SetHasAlpha(b, alpha != 0);
}
// BitmapFactory.Options.inBitmap: this bitmap becomes the other one, which is freed.
void JNICALL bitmap_take(JNIEnv* env, jclass, jlong handle, jlong decoded) {
    NativeBitmap* from = bitmap(env, decoded);
    if (!from) return;
    NativeBitmap* b = graphics()->Validate(handle);
    const int width = graphics()->Width(from), height = graphics()->Height(from);
    std::string error = "the bitmap is gone";
    if (b) ui_frame().before_change(b);
    if (b && ((graphics()->Width(b) == width && graphics()->Height(b) == height) || graphics()->Resize(b, width, height, 0, &error))) {
        const size_t row = static_cast<size_t>(width) * 4;
        const PixelCopy copy(PixelMemory::take(row * height));
        const auto read = [&](int y, uint32_t* p, bool) { std::memcpy(copy.get() + y * row, p, row); };
        const auto write = [&](int y, uint32_t* p, bool) { std::memcpy(p, copy.get() + y * row, row); };
        if (copy && graphics()->ForEachRow(from, width, height, false, read) && graphics()->ForEachRow(b, width, height, true, write)) {
            graphics()->SetHasAlpha(b, graphics()->HasAlpha(from));
            error.clear();
        } else {
            error = "the pixels cannot be reached";
        }
    }
    graphics()->Free(from);
    if (!error.empty()) throw_new(env, "java/lang/IllegalArgumentException", error);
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
// Bitmaps are kept as BGRA and handed to native code in a copy, with the bytes
// that Android has for their Config, written back when it unlocks them.

struct BitmapInfo {
    uint32_t width, height, stride;
    int32_t format;  // ANDROID_BITMAP_FORMAT_...
    uint32_t flags;  // alpha: 0 premultiplied, 1 opaque
};
constexpr int kBitmapBadParameter = -1, kBitmapFailed = -3;

std::mutex g_locked_lock;
struct Locked {
    PixelCopy pixels;
    int count = 0;
    int width = 0, height = 0, pixel = 0;  // a bitmap may be reconfigured meanwhile, though Android forbids it
    bool fits(NativeBitmap* b, int size) const { return width == graphics()->Width(b) && height == graphics()->Height(b) && pixel == size; }
};
std::map<NativeBitmap*, Locked> g_locked;

// `pixel` gets the layout of a pixel.
NativeBitmap* bitmap_of(uint64_t object, int* pixel = nullptr) {
    if (!object || !graphics()) return nullptr;
    JNIEnv* env = jni::host_env();
    auto o = reinterpret_cast<jobject>(object);
    jclass cls = env->GetObjectClass(o);
    jfieldID field = env->GetFieldID(cls, "mNativePtr", "J");
    jfieldID bytes = field ? env->GetFieldID(cls, "mPixelFormat", "I") : nullptr;
    env->DeleteLocalRef(cls);
    if (!bytes) {
        env->ExceptionClear();
        return nullptr;
    }
    if (pixel) *pixel = env->GetIntField(o, bytes);
    return graphics()->Validate(env->GetLongField(o, field));
}
int AndroidBitmap_getInfo_(uint64_t, uint64_t object, BitmapInfo* info) {
    int pixel = 4;
    NativeBitmap* b = bitmap_of(object, &pixel);
    if (!b || !info) return kBitmapBadParameter;
    info->width = static_cast<uint32_t>(graphics()->Width(b));
    info->height = static_cast<uint32_t>(graphics()->Height(b));
    info->stride = info->width * static_cast<uint32_t>(bytes_of(pixel));
    info->format = pixel == 1 ? 8 : pixel == 2 ? 4 : pixel == 8 ? 9 : pixel == 10 ? 10 : 1;  // A_8, RGB_565, RGBA_F16, RGBA_1010102, RGBA_8888
    info->flags = graphics()->HasAlpha(b) ? 0 : 1;
    return 0;
}
int AndroidBitmap_lockPixels_(uint64_t, uint64_t object, uint64_t* pixels) {
    int pixel = 4;
    NativeBitmap* b = bitmap_of(object, &pixel);
    if (!b) return kBitmapBadParameter;
    std::lock_guard<std::mutex> held(g_locked_lock);
    Locked& l = g_locked[b];
    if (l.count && !l.fits(b, pixel)) return kBitmapFailed;
    if (l.count++ == 0) {
        const int width = graphics()->Width(b), height = graphics()->Height(b);
        l.width = width, l.height = height, l.pixel = pixel;
        l.pixels.reset(PixelMemory::take(static_cast<size_t>(width) * height * bytes_of(pixel)));
        if (!l.pixels) {
            g_locked.erase(b);
            return kBitmapFailed;
        }
        if (!quick_read(b, width, height, l.pixels.get(), pixel)) read_pixels(b, l.pixels.get(), pixel);
    }
    if (pixels) *pixels = reinterpret_cast<uint64_t>(l.pixels.get());
    return 0;
}
int AndroidBitmap_getDataSpace_(uint64_t, uint64_t object) {
    return bitmap_of(object) ? 142671872 : -1;  // ADATASPACE_SRGB
}
int AndroidBitmap_unlockPixels_(uint64_t, uint64_t object) {
    int pixel = 4;
    NativeBitmap* b = bitmap_of(object, &pixel);
    if (!b) return kBitmapBadParameter;
    std::lock_guard<std::mutex> held(g_locked_lock);
    auto it = g_locked.find(b);
    if (it == g_locked.end()) return kBitmapFailed;
    if (--it->second.count == 0) {
        const uint8_t* pixels = it->second.pixels.get();
        if (it->second.fits(b, pixel) && !quick_write(b, graphics()->Width(b), graphics()->Height(b), pixels, pixel)) write_pixels(b, pixels, pixel);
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
                      kFactory[] = "android/graphics/BitmapFactory", kGlUtils[] = "android/opengl/GLUtils",
                      kColorFilter[] = "android/graphics/ColorFilter";
    const Native natives[] = {
        {kCanvas, "nativeBlends", "()I", (void*)&canvas_blends},
        {kCanvas, "nativeClipsPaths", "()I", (void*)&canvas_clips_paths},
        {kCanvas, "nativeClear", "(J[FI)V", (void*)&canvas_clear},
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
        {kBitmap, "nativeReconfigure", "(JIIZ)V", (void*)&bitmap_reconfigure},
        {kBitmap, "nativeTake", "(JJ)V", (void*)&bitmap_take},
        {kBitmap, "nativeGetPixels", "(J[IIIIIII)V", (void*)&bitmap_get_pixels},
        {kBitmap, "nativeSetPixels", "(J[IIIIIII)V", (void*)&bitmap_set_pixels},
        {kBitmap, "nativeReadPixels", "(J[BI)V", (void*)&bitmap_read_pixels},
        {kBitmap, "nativeWritePixels", "(J[BI)V", (void*)&bitmap_write_pixels},
        {kBitmap, "nativeCopyPixels", "(JIIILjava/lang/Object;ZJZ)Z", (void*)&bitmap_copy_pixels},
        {kBitmap, "nativeFiltered", "(JIIIIZI[I)J", (void*)&bitmap_filtered},
        {kColorFilter, "nativeFilter", "(I[I)I", (void*)&color_filter},
        {kGlUtils, "nativePixels", "(JIIIZ)Ljava/nio/ByteBuffer;", (void*)&glutils_pixels},
        {kGlUtils, "nativeDone", "(Ljava/nio/ByteBuffer;)V", (void*)&glutils_done},
        {kBitmap, "nativeErase", "(JI)V", (void*)&bitmap_erase},
        {kBitmap, "nativeSweep", "(J[F[I[F)V", (void*)&bitmap_sweep},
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
