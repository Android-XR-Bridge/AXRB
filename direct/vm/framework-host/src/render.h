// Rendering for the framework host. Windows: Direct2D over WIC bitmaps, text
// through DirectWrite, image decoding and encoding through WIC (render.cc).
// macOS: CoreGraphics, CoreText and ImageIO (render_macos.mm). Linux: a small
// software renderer for tests (render_linux.cc). Internal to
// arun_framework_host.
//
// Every pixel buffer -- the window's surface and every android.graphics.Bitmap
// -- is a NativeBitmap (32bpp premultiplied BGRA). Java holds them as opaque
// handles; every handle crossing from Java is validated against the live set
// before use, so a forged handle is an exception, never a wild pointer.
//
// Ownership: Graphics owns every NativeBitmap until Free. Bitmaps owned by a
//   Java object are freed by the collector (Heap::RegisterNativeAllocation).
// Thread affinity: thread-safe; one lock serialises all drawing, and with
//   Graphics::parallel_images off all work on images too.
// Error propagation: false/nullptr plus an error string.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

// Macros of <windows.h>, which would rename Graphics::DrawText and DrawState in
// the files that include it before this header.
#undef DrawState
#undef DrawText

namespace arun::fw {

struct NativeBitmap;

// The canvas state a draw call runs under: an affine matrix in D2D order
// (m11 m12 m21 m22 dx dy), a device-space clip rectangle, a global alpha and
// the antialiasing flag.
struct DrawState {
  float m[6] = {1, 0, 0, 1, 0, 0};
  int clip[4] = {0, 0, 0, 0};
  float alpha = 1;
  // Paths that clip as well, one after the other: [flags, left, top, right,
  // bottom, n, n numbers as for DrawPath]..., in pixels and moved by
  // `paths_at`. The rectangle is the clip from before the path, and what is
  // drawn lies in it. Only on Windows; elsewhere they are left out.
  // With kClipGroup the two numbers are no path but how opaque all that is
  // drawn in there is as one, and any number that the group next to it has not.
  std::span<const float> paths;
  float paths_at[2] = {0, 0};
};
constexpr int kClipEvenOdd = 0x1;
constexpr int kClipOut = 0x2;   // to all but the path
constexpr int kClipHard = 0x4;  // without antialiasing
constexpr int kClipGroup = 0x8;

// A paint as the Java side packs it.
struct PaintSpec {
  std::uint32_t color = 0xff000000;
  int flags = 0;  // kPaint* below
  float stroke_width = 0;
  float miter = 4;
  std::span<const float> shader;  // empty: solid color
  // With the shader [3, tile x, tile y, m0..m5, filter]: the colours are those
  // of this bitmap. Only on Windows; elsewhere, and if the bitmap is gone or
  // the one that is drawn into, it is `color`.
  NativeBitmap* bitmap = nullptr;
};
constexpr int kPaintAntiAlias = 0x1;
constexpr int kPaintStyleShift = 8;   // 0 fill, 1 stroke, 2 fill and stroke
constexpr int kPaintCapShift = 10;    // 0 butt, 1 round, 2 square
constexpr int kPaintJoinShift = 12;   // 0 miter, 1 round, 2 bevel
constexpr int kPaintUnderline = 0x10000;
constexpr int kPaintStrikeThru = 0x20000;

struct FontSpec {
  float size = 14;
  int weight = 400;
  int family = 0;  // 0 sans-serif, 1 serif, 2 monospace
  bool italic = false;
};

struct FontMetrics {
  float top, ascent, descent, bottom, leading;
};

class Graphics {
 public:
  // Windows (render.cc) only: images are decoded, encoded and copied without
  // the lock, so that a thread that loads or saves pictures does not stop the
  // user interface. A picture that is drawn into while it is encoded or copied
  // may show a mix, as on Android; one that is freed meanwhile stays readable.
  // Set before the first use. The HLE runtime does.
  static inline std::atomic<bool> parallel_images{false};
  // Told once why an image failed that was made without the lock. It is made
  // again under it, after all others.
  static inline void (*on_retry)(const char* why) = nullptr;
  // For tests: so many images fail without the lock as if memory were short.
  static inline std::atomic<int> failures_to_test{0};

  // The process's graphics; nullptr (with `error`) if the system's are unavailable.
  static Graphics* Get(std::string* error);

  // --- bitmaps -------------------------------------------------------------
  NativeBitmap* CreateBitmap(int width, int height, bool has_alpha, std::string* error);
  // Decodes any image the system can read. `scale_w`/`scale_h` > 0 scale the result to
  // exactly that size (density scaling, inSampleSize).
  NativeBitmap* Decode(std::span<const std::uint8_t> bytes, int scale_w, int scale_h, std::string* error);
  // Image size without decoding pixels; false if not an image.
  bool DecodeBounds(std::span<const std::uint8_t> bytes, int* width, int* height);
  NativeBitmap* Copy(NativeBitmap* src, int x, int y, int w, int h, int dst_w, int dst_h, bool filter,
                     std::string* error);
  void Free(NativeBitmap* b);
  // `handle` as a live bitmap, or nullptr.
  NativeBitmap* Validate(std::int64_t handle);
  static std::int64_t Handle(NativeBitmap* b) { return reinterpret_cast<std::intptr_t>(b); }

  int Width(NativeBitmap* b);
  int Height(NativeBitmap* b);
  bool HasAlpha(NativeBitmap* b);
  void SetHasAlpha(NativeBitmap* b, bool has_alpha);
  std::uint64_t Generation(NativeBitmap* b);
  // A pinned bitmap belongs to the host (the window surface): Java may draw
  // into it but never takes ownership of it.
  void Pin(NativeBitmap* b);
  bool Pinned(NativeBitmap* b);
  // Resizes (contents are lost; filled with `argb`).
  bool Resize(NativeBitmap* b, int width, int height, std::uint32_t argb, std::string* error);
  // For a bitmap that is drawn into for every frame and into no other (render.cc only).
  // Direct2D draws into it in place if its width and height are even; of all others it
  // copies every pixel out and back for each batch. So an odd one gets an unused column
  // or row, now and when it is resized.
  void KeepEven(NativeBitmap* b);

  // Unpremultiplied ARGB access.
  bool GetPixels(NativeBitmap* b, int x, int y, int w, int h, std::uint32_t* out, int stride);
  bool SetPixels(NativeBitmap* b, int x, int y, int w, int h, const std::uint32_t* in, int stride);
  bool EraseColor(NativeBitmap* b, std::uint32_t argb);
  // Opaque top-down 0xAARRGGBB copy (window presentation).
  bool CopyOpaque(NativeBitmap* b, std::vector<std::uint32_t>* out);
  // Premultiplied top-down 0xAARRGGBB copies as stored: the whole bitmap out,
  // and pixels of the bitmap's size (`stride` in pixels) in.
  bool CopyPixels(NativeBitmap* b, std::vector<std::uint32_t>* out);
  // Such pixels of a part of the bitmap, without gaps between its rows (render.cc only).
  bool CopyPart(NativeBitmap* b, int x, int y, int w, int h, std::vector<std::uint32_t>* out);
  bool StorePixels(NativeBitmap* b, const std::uint32_t* in, int stride);
  // Hands `use` every row of premultiplied 0xAARRGGBB as stored, to read or, with `write`,
  // to replace. The lock is held, so it must not call Graphics. False, without a call, if
  // `b` is not (or no longer) a live bitmap of this size, or cannot be reached.
  using RowUse = std::function<void(int y, std::uint32_t* row, bool has_alpha)>;
  bool ForEachRow(NativeBitmap* b, int width, int height, bool write, const RowUse& use);
  // format: 0 JPEG, 1 PNG. Empty on failure.
  std::vector<std::uint8_t> Encode(NativeBitmap* b, int format, int quality, std::string* error);
  std::string WritePng(NativeBitmap* b, const std::filesystem::path& path);

  // --- drawing -------------------------------------------------------------
  void Clear(NativeBitmap* t, const DrawState& s, std::uint32_t argb, bool src_mode);
  void DrawRect(NativeBitmap* t, const DrawState& s, float l, float top, float r, float b, float rx, float ry,
                const PaintSpec& p);
  void DrawOval(NativeBitmap* t, const DrawState& s, float l, float top, float r, float b, const PaintSpec& p);
  void DrawArc(NativeBitmap* t, const DrawState& s, float l, float top, float r, float b, float start, float sweep,
               bool use_center, const PaintSpec& p);
  void DrawLine(NativeBitmap* t, const DrawState& s, float x0, float y0, float x1, float y1, const PaintSpec& p);
  // Path ops: 0 move(x,y) 1 line(x,y) 2 quad(x1,y1,x2,y2) 3 cubic(x1..y3) 4 close.
  void DrawPath(NativeBitmap* t, const DrawState& s, std::span<const float> ops, bool even_odd, const PaintSpec& p);
  void DrawBitmap(NativeBitmap* t, const DrawState& s, NativeBitmap* src, const float srcr[4], const float dst[4],
                  int alpha, bool filter);
  void DrawText(NativeBitmap* t, const DrawState& s, std::u16string_view text, float x, float y,
                const FontSpec& f, const PaintSpec& p);

  // --- text ----------------------------------------------------------------
  float MeasureText(std::u16string_view text, const FontSpec& f);
  // Advance of every UTF-16 unit (0 for the trailing units of a cluster).
  void TextWidths(std::u16string_view text, const FontSpec& f, float* out);
  FontMetrics Metrics(const FontSpec& f);

 private:
  Graphics() = default;
  struct Impl;
  struct Attempt;  // of render.cc: with or without the lock
  NativeBitmap* Decode(std::span<const std::uint8_t> bytes, int scale_w, int scale_h, Attempt* attempt,
                       std::string* error);
  NativeBitmap* Copy(NativeBitmap* src, int x, int y, int w, int h, int dst_w, int dst_h, bool filter,
                     Attempt* attempt, std::string* error);
  std::vector<std::uint8_t> Encode(NativeBitmap* b, int format, int quality, Attempt* attempt, std::string* error);
  std::unique_ptr<Impl> impl_;
};

}  // namespace arun::fw
