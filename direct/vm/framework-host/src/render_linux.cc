// Graphics on Linux: a small software renderer for tests on systems without a
// desktop. It needs nothing but zlib.
//
// As in render.cc: bitmaps, their pixels, Clear, filled rectangles, drawn and
// copied bitmaps, clip and alpha. Approximated:
//   - turned rectangles and bitmaps have no soft edges,
//   - rounded corners are square, lines have no round caps,
//   - a gradient is one colour, the mean of its own,
//   - text is a box per character, on fixed metrics; fonts do not differ.
// Left out: ovals, arcs and paths (they only count as a change), all image
// files but PNGs with 8 bits per channel that are not interlaced, and JPEG
// encoding.
#include "render.h"

#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace arun::fw {
namespace {

using Pixels = std::vector<std::uint32_t>;

constexpr int kMaxSize = 16384;

bool Finite(std::initializer_list<float> values) {
  return std::all_of(values.begin(), values.end(), [](float v) { return std::isfinite(v); });
}

// --- pixels --------------------------------------------------------------------

std::uint32_t Premultiply(std::uint32_t argb) {
  const std::uint32_t a = argb >> 24;
  auto ch = [&](int shift) { return ((((argb >> shift) & 0xff) * a + 127) / 255) << shift; };
  return (a << 24) | ch(16) | ch(8) | ch(0);
}

std::uint32_t Unpremultiply(std::uint32_t p) {
  const std::uint32_t a = p >> 24;
  if (a == 0) return 0;
  auto ch = [&](int shift) { return std::min<std::uint32_t>(255, (((p >> shift) & 0xff) * 255 + a / 2) / a) << shift; };
  return (a << 24) | ch(16) | ch(8) | ch(0);
}

// A sum of weighted pixels.
struct Sum {
  double channel[4] = {0, 0, 0, 0};

  void Add(std::uint32_t p, double weight) {
    for (int c = 0; c < 4; ++c) channel[c] += ((p >> (c * 8)) & 0xff) * weight;
  }
  std::uint32_t Pixel() const {
    std::uint32_t p = 0;
    for (int c = 0; c < 4; ++c) p |= static_cast<std::uint32_t>(std::clamp(channel[c] + 0.5, 0.0, 255.0)) << (c * 8);
    return p;
  }
};

// `share` (0..1) of premultiplied `source` over `target`.
std::uint32_t Over(std::uint32_t source, double share, std::uint32_t target) {
  if (share >= 1 && source >> 24 == 255) return source;
  Sum sum;
  sum.Add(source, share);
  sum.Add(target, 1 - (source >> 24) * share / 255);
  return sum.Pixel();
}

// `v` as an index below `n`; what lies outside becomes the nearest one.
std::size_t Index(double v, int n) { return static_cast<std::size_t>(std::clamp(v, 0.0, n - 1.0)); }

// The pixels, with their shares, that pixel `i` of `to` is made of when `from`
// are scaled: smaller, the mean of what it covers; larger, between two.
std::vector<std::pair<std::size_t, double>> Parts(int i, int from, int to) {
  const double step = static_cast<double>(from) / to, begin = i * step;
  const std::size_t first = Index(begin, from);
  if (from <= to) {
    const double f = begin - static_cast<double>(first);
    return {{first, 1 - f}, {Index(begin + 1, from), f}};
  }
  std::vector<std::pair<std::size_t, double>> parts;
  const double end = std::min(begin + step, static_cast<double>(from));
  for (std::size_t p = first; static_cast<double>(p) < end; ++p) {
    const auto left = static_cast<double>(p);
    parts.emplace_back(p, (std::min(end, left + 1) - std::max(begin, left)) / (end - begin));
  }
  return parts;
}

// Scales `w` x `h` pixels, `stride` apart, to `out_w` x `out_h`.
Pixels Scaled(const std::uint32_t* in, std::size_t stride, int w, int h, int out_w, int out_h, bool filter) {
  Pixels out;
  out.reserve(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h));
  if (!filter) {
    for (int y = 0; y < out_h; ++y) {
      const std::uint32_t* row = in + static_cast<std::size_t>(((y + 1LL) * h - 1) / out_h) * stride;
      for (int x = 0; x < out_w; ++x) out.push_back(row[((x + 1LL) * w - 1) / out_w]);
    }
    return out;
  }
  std::vector<std::vector<std::pair<std::size_t, double>>> columns;
  for (int x = 0; x < out_w; ++x) columns.push_back(Parts(x, w, out_w));
  for (int y = 0; y < out_h; ++y) {
    const auto rows = Parts(y, h, out_h);
    for (const auto& column : columns) {
      Sum sum;
      for (const auto& [row, height] : rows) {
        for (const auto& [x, width] : column) sum.Add(in[row * stride + x], width * height);
      }
      out.push_back(sum.Pixel());
    }
  }
  return out;
}

// --- geometry --------------------------------------------------------------------

// x' = a x + c y + dx, y' = b x + d y + dy.
struct Matrix {
  double a, b, c, d, dx, dy;

  explicit Matrix(const float m[6]) : Matrix(m[0], m[1], m[2], m[3], m[4], m[5]) {}
  Matrix(double a_, double b_, double c_, double d_, double dx_, double dy_) : a(a_), b(b_), c(c_), d(d_), dx(dx_), dy(dy_) {}

  double X(double x, double y) const { return a * x + c * y + dx; }
  double Y(double x, double y) const { return b * x + d * y + dy; }
  double Determinant() const { return a * d - b * c; }
  // Whether the axes stay axes.
  bool Straight() const { return (b == 0 && c == 0) || (a == 0 && d == 0); }
  Matrix Inverse() const {
    const double n = Determinant();
    return {d / n, -b / n, -c / n, a / n, (c * dy - d * dx) / n, (b * dx - a * dy) / n};
  }
};

struct Rect {
  double l, t, r, b;

  // With the edges in order.
  static Rect Of(double x0, double y0, double x1, double y1) {
    return {std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1)};
  }
  bool empty() const { return !(l < r) || !(t < b); }
  // What the turned rectangle lies in.
  Rect Bounds(const Matrix& m) const {
    const auto x = std::minmax({m.X(l, t), m.X(r, t), m.X(l, b), m.X(r, b)});
    const auto y = std::minmax({m.Y(l, t), m.Y(r, t), m.Y(l, b), m.Y(r, b)});
    return {x.first, y.first, x.second, y.second};
  }
};

bool Within(double low, double high, double v) { return low <= v && v < high; }

// The part of pixel `i` between two edges; without antialiasing all of it if
// its centre is.
double Part(double low, double high, int i, bool antialias) {
  if (antialias) return std::max(0.0, std::min(high, i + 1.0) - std::max<double>(low, i));
  return Within(low, high, i + 0.5) ? 1 : 0;
}

// --- text ------------------------------------------------------------------------

constexpr double kAscent = 0.93, kDescent = 0.24;  // in font sizes

struct Character {
  std::size_t units;  // of UTF-16
  double width;       // in font sizes
  bool blank;
};

// The character that starts at `i`.
Character CharacterAt(std::u16string_view text, std::size_t i) {
  const char16_t c = text[i];
  if (c >= 0xd800 && c < 0xdc00 && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] < 0xe000) return {2, 1, false};
  if (c >= 0x300 && c < 0x370) return {1, 0, true};  // accents
  return {1, c >= 0x2e80 && c < 0xd800 ? 1 : 0.5, c <= ' ' || c == 0xa0};
}

double TextWidth(std::u16string_view text, const FontSpec& f) {
  double width = 0;
  for (std::size_t i = 0; i < text.size();) {
    const Character c = CharacterAt(text, i);
    width += c.width * f.size;
    i += c.units;
  }
  return width;
}

// --- PNG ---------------------------------------------------------------------------

constexpr std::uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

std::uint32_t Number(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) << 24 | static_cast<std::uint32_t>(p[1]) << 16 | static_cast<std::uint32_t>(p[2]) << 8 | p[3];
}

void PutNumber(std::vector<std::uint8_t>* out, std::uint32_t v) {
  for (int shift = 24; shift >= 0; shift -= 8) out->push_back(static_cast<std::uint8_t>(v >> shift));
}

void PutChunk(std::vector<std::uint8_t>* out, const char* type, const std::vector<std::uint8_t>& data) {
  PutNumber(out, static_cast<std::uint32_t>(data.size()));
  const std::size_t start = out->size();
  out->insert(out->end(), type, type + 4);
  out->insert(out->end(), data.begin(), data.end());
  PutNumber(out, static_cast<std::uint32_t>(crc32(0, out->data() + start, static_cast<uInt>(out->size() - start))));
}

struct Png {
  int width = 0, height = 0;
  int depth = 0, color = 0, interlace = 0;
  std::span<const std::uint8_t> palette, transparency;
  std::vector<std::uint8_t> data;  // compressed

  // Reads the chunks; false if the file is not a PNG. Checksums are not looked at.
  bool Read(std::span<const std::uint8_t> file) {
    if (file.size() < 33 || std::memcmp(file.data(), kSignature, 8) != 0 || std::memcmp(file.data() + 12, "IHDR", 4) != 0) return false;
    const std::uint32_t w = Number(file.data() + 16), h = Number(file.data() + 20);
    if (w == 0 || h == 0 || w > 0x7fffffff || h > 0x7fffffff) return false;
    width = static_cast<int>(w);
    height = static_cast<int>(h);
    depth = file[24];
    color = file[25];
    interlace = file[28];
    std::size_t at = 33;
    while (file.size() - at >= 12) {
      const std::uint32_t size = Number(file.data() + at);
      if (size > file.size() - at - 12) break;
      const std::uint8_t* type = file.data() + at + 4;
      const std::span<const std::uint8_t> content = file.subspan(at + 8, size);
      if (std::memcmp(type, "PLTE", 4) == 0) palette = content;
      if (std::memcmp(type, "tRNS", 4) == 0) transparency = content;
      if (std::memcmp(type, "IDAT", 4) == 0) data.insert(data.end(), content.begin(), content.end());
      at += 12 + size;
    }
    return true;
  }

  bool HasAlpha() const { return color == 4 || color == 6 || (color == 3 && !transparency.empty()); }

  // The premultiplied pixels; empty (with `error`) if they cannot be read.
  Pixels Decode(std::string* error) const {
    static constexpr std::size_t kChannels[7] = {1, 0, 3, 1, 2, 0, 4};
    const std::size_t channels = color <= 6 ? kChannels[color] : 0;
    if (depth != 8 || interlace != 0 || channels == 0) {
      *error = "this kind of PNG is not supported";
      return {};
    }
    const std::size_t row = static_cast<std::size_t>(width) * channels;
    // Every row begins with its filter.
    std::vector<std::uint8_t> raw((row + 1) * static_cast<std::size_t>(height));
    uLongf size = static_cast<uLongf>(raw.size());
    if (uncompress(raw.data(), &size, data.data(), static_cast<uLong>(data.size())) != Z_OK || size != raw.size()) {
      *error = "image decoding failed";
      return {};
    }
    Pixels out;
    out.reserve(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    std::vector<std::uint8_t> above(row + channels), line(row + channels);  // after one empty pixel
    for (std::size_t y = 0; y < static_cast<std::size_t>(height); ++y) {
      const std::uint8_t* in = raw.data() + y * (row + 1);
      const int filter = *in++;
      for (std::size_t x = channels; x < row + channels; ++x) {
        const int left = line[x - channels], up = above[x], corner = above[x - channels];
        int guess = 0;
        if (filter == 1) guess = left;
        if (filter == 2) guess = up;
        if (filter == 3) guess = (left + up) / 2;
        if (filter == 4) {
          const int a = std::abs(up - corner), b = std::abs(left - corner), c = std::abs(left + up - 2 * corner);
          guess = a <= b && a <= c ? left : b <= c ? up : corner;
        }
        line[x] = static_cast<std::uint8_t>(*in++ + guess);
      }
      for (std::size_t x = channels; x < row + channels; x += channels) out.push_back(Premultiply(Color(&line[x])));
      std::swap(above, line);
    }
    return out;
  }

 private:
  std::uint32_t Color(const std::uint8_t* p) const {
    auto argb = [](std::uint32_t a, std::uint32_t r, std::uint32_t g, std::uint32_t b) { return a << 24 | r << 16 | g << 8 | b; };
    if (color == 3) {
      const std::size_t i = *p;
      if (i * 3 + 3 > palette.size()) return 0xff000000u;
      return argb(i < transparency.size() ? transparency[i] : 255, palette[i * 3], palette[i * 3 + 1], palette[i * 3 + 2]);
    }
    if (color < 2 || color == 4) return argb(color == 4 ? p[1] : 255, p[0], p[0], p[0]);
    return argb(color == 6 ? p[3] : 255, p[0], p[1], p[2]);
  }
};

}  // namespace

struct NativeBitmap {
  int width = 0;
  int height = 0;
  bool has_alpha = true;
  bool pinned = false;
  std::uint64_t generation = 1;
  Pixels pixels;  // premultiplied, rows top-down without gaps

  std::uint32_t* Row(int y) { return pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width); }
  // What the bitmap adds to the alpha of its pixels.
  std::uint32_t Opaque() const { return has_alpha ? 0 : 0xff000000u; }
};

struct Graphics::Impl {
  std::mutex lock;
  std::unordered_set<NativeBitmap*> live;

  NativeBitmap* Keep(int width, int height, bool has_alpha, Pixels pixels) {
    auto* b = new NativeBitmap;
    b->width = width;
    b->height = height;
    b->has_alpha = has_alpha;
    b->pixels = std::move(pixels);
    live.insert(b);
    return b;
  }

  // Starts a draw into `t`; false if nothing can be drawn.
  static bool Begin(NativeBitmap* t, const DrawState& s) {
    ++t->generation;
    if (!Finite({s.m[0], s.m[1], s.m[2], s.m[3], s.m[4], s.m[5]})) return false;
    return s.alpha > 0 && Matrix(s.m).Determinant() != 0;
  }

  // Draws `color(x, y)`, premultiplied, where `rect` covers the pixels.
  template <typename Color>
  static void Fill(NativeBitmap* t, const DrawState& s, const Matrix& m, const Rect& rect, bool antialias, Color&& color) {
    if (rect.empty()) return;
    const Rect box = rect.Bounds(m);
    const Matrix back = m.Inverse();
    const bool straight = m.Straight();
    const int l = std::max(s.clip[0], 0), r = std::max(std::min(s.clip[2], t->width), l);
    const int top = std::max(s.clip[1], 0), bottom = std::max(std::min(s.clip[3], t->height), top);
    // The first pixel the box touches, and the one after the last.
    auto first = [](double edge, int low, int high) { return static_cast<int>(std::clamp<double>(std::floor(edge), low, high)); };
    auto last = [](double edge, int low, int high) { return static_cast<int>(std::clamp<double>(std::ceil(edge), low, high)); };
    for (int y = first(box.t, top, bottom); y < last(box.b, top, bottom); ++y) {
      std::uint32_t* row = t->Row(y);
      const double height = Part(box.t, box.b, y, antialias);
      for (int x = first(box.l, l, r); x < last(box.r, l, r); ++x) {
        double share;
        if (straight) {
          share = height * Part(box.l, box.r, x, antialias);
        } else {
          share = Within(rect.l, rect.r, back.X(x + 0.5, y + 0.5)) && Within(rect.t, rect.b, back.Y(x + 0.5, y + 0.5)) ? 1 : 0;
        }
        if (share > 0) row[x] = Over(color(x, y), share, row[x]);
      }
    }
  }

  // The colour of a paint, premultiplied: its own, or the mean of its gradient's.
  static std::uint32_t Color(const PaintSpec& p, float alpha) {
    // [kind, tile, n, m0..m5, geometry (4 or 3), colors(n as int bits), positions(n)]
    const std::size_t begin = p.shader.empty() || p.shader[0] != 1 ? 12 : 13;
    const int n = p.shader.size() > begin && (p.shader[0] == 1 || p.shader[0] == 2) ? static_cast<int>(p.shader[2]) : 0;
    Sum sum;
    if (n < 2 || n > 64 || p.shader.size() < begin + 2 * static_cast<std::size_t>(n)) {
      sum.Add(Premultiply(p.color | 0xff000000u), 1);
    } else {
      for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
        std::uint32_t argb;
        std::memcpy(&argb, &p.shader[begin + i], 4);
        sum.Add(Premultiply(argb), 1.0 / n);
      }
    }
    for (double& c : sum.channel) c *= (p.color >> 24) / 255.0 * alpha;
    return sum.Pixel();
  }

  // Draws a rectangle in the paint's colour, filled.
  static void FillPaint(NativeBitmap* t, const DrawState& s, const Matrix& m, const Rect& rect, const PaintSpec& p) {
    Fill(t, s, m, rect, (p.flags & kPaintAntiAlias) != 0, [color = Color(p, s.alpha)](int, int) { return color; });
  }

  static double StrokeWidth(const PaintSpec& p) { return p.stroke_width > 0 ? p.stroke_width : 1.0; }
};

// --- Graphics ------------------------------------------------------------------------

Graphics* Graphics::Get(std::string*) {
  static Graphics* const instance = [] {
    auto* g = new Graphics();  // never deleted: bitmaps may be freed until the process exits
    g->impl_ = std::make_unique<Impl>();
    return g;
  }();
  return instance;
}

NativeBitmap* Graphics::CreateBitmap(int width, int height, bool has_alpha, std::string* error) {
  if (width <= 0 || height <= 0 || width > kMaxSize || height > kMaxSize) {
    *error = "bitmap size " + std::to_string(width) + "x" + std::to_string(height) + " out of range";
    return nullptr;
  }
  std::lock_guard<std::mutex> hold(impl_->lock);
  return impl_->Keep(width, height, has_alpha, Pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height)));
}

NativeBitmap* Graphics::Decode(std::span<const std::uint8_t> bytes, int scale_w, int scale_h, std::string* error) {
  Png png;
  if (!png.Read(bytes)) {
    *error = "not a PNG";
    return nullptr;
  }
  if (png.width > kMaxSize || png.height > kMaxSize) {
    *error = "image size " + std::to_string(png.width) + "x" + std::to_string(png.height) + " out of range";
    return nullptr;
  }
  const bool scale = scale_w > 0 && scale_h > 0;
  if (scale && (scale_w > kMaxSize || scale_h > kMaxSize)) {
    *error = "scaled image too large";
    return nullptr;
  }
  Pixels pixels = png.Decode(error);
  if (pixels.empty()) return nullptr;
  if (scale) {
    pixels = Scaled(pixels.data(), static_cast<std::size_t>(png.width), png.width, png.height, scale_w, scale_h, true);
  } else {
    scale_w = png.width;
    scale_h = png.height;
  }
  std::lock_guard<std::mutex> hold(impl_->lock);
  return impl_->Keep(scale_w, scale_h, png.HasAlpha(), std::move(pixels));
}

bool Graphics::DecodeBounds(std::span<const std::uint8_t> bytes, int* width, int* height) {
  Png png;
  if (!png.Read(bytes)) return false;
  *width = png.width;
  *height = png.height;
  return true;
}

NativeBitmap* Graphics::Copy(NativeBitmap* src, int x, int y, int w, int h, int dst_w, int dst_h, bool filter,
                             std::string* error) {
  Pixels pixels;
  bool has_alpha;
  {
    std::lock_guard<std::mutex> hold(impl_->lock);
    if (impl_->live.count(src) == 0) {
      *error = "not a live bitmap";
      return nullptr;
    }
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x > src->width - w || y > src->height - h || dst_w <= 0 || dst_h <= 0 ||
        dst_w > kMaxSize || dst_h > kMaxSize) {
      *error = "bitmap region out of range";
      return nullptr;
    }
    for (int row = 0; row < h; ++row) pixels.insert(pixels.end(), src->Row(y + row) + x, src->Row(y + row) + x + w);
    has_alpha = src->has_alpha;
  }
  pixels = Scaled(pixels.data(), static_cast<std::size_t>(w), w, h, dst_w, dst_h, filter);
  std::lock_guard<std::mutex> hold(impl_->lock);
  return impl_->Keep(dst_w, dst_h, has_alpha, std::move(pixels));
}

void Graphics::Free(NativeBitmap* b) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (impl_->live.erase(b) != 0) delete b;
}

NativeBitmap* Graphics::Validate(std::int64_t handle) {
  auto* b = reinterpret_cast<NativeBitmap*>(static_cast<std::intptr_t>(handle));
  std::lock_guard<std::mutex> hold(impl_->lock);
  return impl_->live.count(b) != 0 ? b : nullptr;
}

int Graphics::Width(NativeBitmap* b) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  return b->width;
}

int Graphics::Height(NativeBitmap* b) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  return b->height;
}

bool Graphics::HasAlpha(NativeBitmap* b) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  return b->has_alpha;
}

void Graphics::SetHasAlpha(NativeBitmap* b, bool has_alpha) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  b->has_alpha = has_alpha;
}

std::uint64_t Graphics::Generation(NativeBitmap* b) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  return b->generation;
}

void Graphics::Pin(NativeBitmap* b) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  b->pinned = true;
}

bool Graphics::Pinned(NativeBitmap* b) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  return b->pinned;
}

bool Graphics::Resize(NativeBitmap* b, int width, int height, std::uint32_t argb, std::string* error) {
  if (width <= 0 || height <= 0 || width > kMaxSize || height > kMaxSize) {
    *error = "size out of range";
    return false;
  }
  {
    std::lock_guard<std::mutex> hold(impl_->lock);
    b->pixels.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    b->width = width;
    b->height = height;
  }
  return EraseColor(b, argb);
}

bool Graphics::GetPixels(NativeBitmap* b, int x, int y, int w, int h, std::uint32_t* out, int stride) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (x < 0 || y < 0 || w < 0 || h < 0 || x > b->width - w || y > b->height - h) return false;
  for (int row = 0; row < h; ++row) {
    const std::uint32_t* src = b->Row(y + row) + x;
    std::uint32_t* dst = out + static_cast<std::ptrdiff_t>(row) * stride;
    for (int col = 0; col < w; ++col) dst[col] = Unpremultiply(src[col]) | b->Opaque();
  }
  return true;
}

bool Graphics::SetPixels(NativeBitmap* b, int x, int y, int w, int h, const std::uint32_t* in, int stride) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (x < 0 || y < 0 || w < 0 || h < 0 || x > b->width - w || y > b->height - h) return false;
  ++b->generation;
  for (int row = 0; row < h; ++row) {
    const std::uint32_t* src = in + static_cast<std::ptrdiff_t>(row) * stride;
    std::uint32_t* dst = b->Row(y + row) + x;
    for (int col = 0; col < w; ++col) dst[col] = Premultiply(src[col] | b->Opaque());
  }
  return true;
}

bool Graphics::EraseColor(NativeBitmap* b, std::uint32_t argb) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++b->generation;
  std::fill(b->pixels.begin(), b->pixels.end(), Premultiply(argb | b->Opaque()));
  return true;
}

bool Graphics::CopyOpaque(NativeBitmap* b, std::vector<std::uint32_t>* out) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  *out = b->pixels;
  for (std::uint32_t& p : *out) p |= 0xff000000u;
  return true;
}

bool Graphics::CopyPixels(NativeBitmap* b, std::vector<std::uint32_t>* out) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  *out = b->pixels;
  for (std::uint32_t& p : *out) p |= b->Opaque();
  return true;
}

bool Graphics::StorePixels(NativeBitmap* b, const std::uint32_t* in, int stride) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++b->generation;
  for (int row = 0; row < b->height; ++row) {
    const std::uint32_t* src = in + static_cast<std::ptrdiff_t>(row) * stride;
    std::transform(src, src + b->width, b->Row(row), [&](std::uint32_t p) { return p | b->Opaque(); });
  }
  return true;
}

std::vector<std::uint8_t> Graphics::Encode(NativeBitmap* b, int format, int, std::string* error) {
  if (format == 0) {
    *error = "JPEG encoding is not supported";
    return {};
  }
  Pixels pixels;
  int width, height;
  {
    std::lock_guard<std::mutex> hold(impl_->lock);
    if (impl_->live.count(b) == 0) {
      *error = "not a live bitmap";
      return {};
    }
    pixels = b->pixels;
    width = b->width;
    height = b->height;
  }
  std::vector<std::uint8_t> raw, header, data, out(kSignature, kSignature + 8);
  auto pixel = pixels.begin();
  for (int y = 0; y < height; ++y) {
    raw.push_back(0);  // no filter
    for (int x = 0; x < width; ++x) {
      const std::uint32_t p = Unpremultiply(*pixel++);
      for (int shift : {16, 8, 0, 24}) raw.push_back(static_cast<std::uint8_t>(p >> shift));
    }
  }
  uLongf size = compressBound(static_cast<uLong>(raw.size()));
  data.resize(size);
  if (compress(data.data(), &size, raw.data(), static_cast<uLong>(raw.size())) != Z_OK) {
    *error = "image encoding failed";
    return {};
  }
  data.resize(size);
  PutNumber(&header, static_cast<std::uint32_t>(width));
  PutNumber(&header, static_cast<std::uint32_t>(height));
  header.insert(header.end(), {8, 6, 0, 0, 0});  // 8 bits, RGBA
  PutChunk(&out, "IHDR", header);
  PutChunk(&out, "IDAT", data);
  PutChunk(&out, "IEND", {});
  return out;
}

std::string Graphics::WritePng(NativeBitmap* b, const std::filesystem::path& path) {
  std::string error;
  const std::vector<std::uint8_t> png = Encode(b, 1, 100, &error);
  if (png.empty()) return error;
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) return "cannot create the file (" + std::to_string(errno) + ")";
  const bool written = std::fwrite(png.data(), 1, png.size(), f) == png.size();
  if (std::fclose(f) != 0 || !written) return "cannot write the file";
  return {};
}

// --- drawing ------------------------------------------------------------------------------

void Graphics::Clear(NativeBitmap* t, const DrawState& s, std::uint32_t argb, bool src_mode) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++t->generation;
  PaintSpec p;
  p.color = argb;
  const std::uint32_t color = Impl::Color(p, s.alpha);
  for (int y = std::max(s.clip[1], 0); y < std::min(s.clip[3], t->height); ++y) {
    std::uint32_t* row = t->Row(y);
    for (int x = std::max(s.clip[0], 0); x < std::min(s.clip[2], t->width); ++x) row[x] = src_mode ? color : Over(color, 1, row[x]);
  }
}

void Graphics::DrawRect(NativeBitmap* t, const DrawState& s, float l, float top, float r, float b, float rx, float ry,
                        const PaintSpec& p) {
  if (!Finite({l, top, r, b, rx, ry})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const Matrix m(s.m);
  const Rect rect = Rect::Of(l, top, r, b);
  const int style = (p.flags >> kPaintStyleShift) & 3;
  if (style == 0 || style == 2) Impl::FillPaint(t, s, m, rect, p);
  if (style == 1 || style == 2) {
    const double half = Impl::StrokeWidth(p) / 2;
    const Rect outer = {rect.l - half, rect.t - half, rect.r + half, rect.b + half};
    const Rect inner = {rect.l + half, rect.t + half, rect.r - half, rect.b - half};
    if (inner.empty()) {
      Impl::FillPaint(t, s, m, outer, p);
      return;
    }
    Impl::FillPaint(t, s, m, {outer.l, outer.t, outer.r, inner.t}, p);
    Impl::FillPaint(t, s, m, {outer.l, inner.t, inner.l, inner.b}, p);
    Impl::FillPaint(t, s, m, {inner.r, inner.t, outer.r, inner.b}, p);
    Impl::FillPaint(t, s, m, {outer.l, inner.b, outer.r, outer.b}, p);
  }
}

void Graphics::DrawOval(NativeBitmap* t, const DrawState&, float, float, float, float, const PaintSpec&) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++t->generation;
}

void Graphics::DrawArc(NativeBitmap* t, const DrawState&, float, float, float, float, float, float, bool, const PaintSpec&) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++t->generation;
}

void Graphics::DrawPath(NativeBitmap* t, const DrawState&, std::span<const float>, bool, const PaintSpec&) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++t->generation;
}

void Graphics::DrawLine(NativeBitmap* t, const DrawState& s, float x0, float y0, float x1, float y1, const PaintSpec& p) {
  if (!Finite({x0, y0, x1, y1})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  // A rectangle along the x axis, turned to where the line runs.
  const double dx = static_cast<double>(x1) - x0, dy = static_cast<double>(y1) - y0, length = std::hypot(dx, dy);
  const double x = length > 0 ? dx / length : 1, y = length > 0 ? dy / length : 0;
  const double half = Impl::StrokeWidth(p) / 2, cap = ((p.flags >> kPaintCapShift) & 3) != 0 ? half : 0;
  const Matrix m(s.m);
  const Matrix along(m.a * x + m.c * y, m.b * x + m.d * y, m.c * x - m.a * y, m.d * x - m.b * y, m.X(x0, y0), m.Y(x0, y0));
  Impl::FillPaint(t, s, along, {-cap, -half, length + cap, half}, p);
}

void Graphics::DrawBitmap(NativeBitmap* t, const DrawState& s, NativeBitmap* src, const float srcr[4],
                          const float dst[4], int alpha, bool filter) {
  if (src == t || !Finite({srcr[0], srcr[1], srcr[2], srcr[3], dst[0], dst[1], dst[2], dst[3]})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const Rect from = Rect::Of(srcr[0], srcr[1], srcr[2], srcr[3]), to = Rect::Of(dst[0], dst[1], dst[2], dst[3]);
  if (from.empty() || to.empty()) return;
  const Matrix m(s.m), back = m.Inverse();
  const double sx = (from.r - from.l) / (to.r - to.l), sy = (from.b - from.t) / (to.b - to.t);
  const double share = std::clamp(alpha, 0, 255) / 255.0 * std::min(s.alpha, 1.0f);
  Impl::Fill(t, s, m, to, true, [&](int x, int y) {
    // Past the edges of the bitmap, its edge.
    auto pixel = [&](double u, double v) { return src->Row(static_cast<int>(Index(v, src->height)))[Index(u, src->width)]; };
    const double u = from.l + (back.X(x + 0.5, y + 0.5) - to.l) * sx, v = from.t + (back.Y(x + 0.5, y + 0.5) - to.t) * sy;
    Sum sum;
    if (!filter) {
      sum.Add(pixel(u, v), share);
    } else {
      const double left = std::floor(u - 0.5), top = std::floor(v - 0.5), fx = u - 0.5 - left, fy = v - 0.5 - top;
      sum.Add(pixel(left, top), (1 - fx) * (1 - fy) * share);
      sum.Add(pixel(left + 1, top), fx * (1 - fy) * share);
      sum.Add(pixel(left, top + 1), (1 - fx) * fy * share);
      sum.Add(pixel(left + 1, top + 1), fx * fy * share);
    }
    return sum.Pixel();
  });
}

void Graphics::DrawText(NativeBitmap* t, const DrawState& s, std::u16string_view text, float x, float y,
                        const FontSpec& f, const PaintSpec& p) {
  if (text.empty() || !Finite({x, y, f.size})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const Matrix m(s.m);
  PaintSpec paint = p;
  paint.flags |= kPaintAntiAlias;
  const double size = f.size;
  double at = x, end = x;  // `end`: of the last character that is not blank
  for (std::size_t i = 0; i < text.size();) {
    const Character c = CharacterAt(text, i);
    const double width = c.width * size;
    if (!c.blank) {
      Impl::FillPaint(t, s, m, {at + width * 0.1, y - size * 0.7, at + width * 0.9, y}, paint);
      end = at + width;
    }
    at += width;
    i += c.units;
  }
  auto bar = [&](double middle) { Impl::FillPaint(t, s, m, {x, middle - size / 32, end, middle + size / 32}, paint); };
  if (p.flags & kPaintUnderline) bar(y + size * 0.1);
  if (p.flags & kPaintStrikeThru) bar(y - size * 0.35);
}

// --- text -----------------------------------------------------------------------------------

float Graphics::MeasureText(std::u16string_view text, const FontSpec& f) { return static_cast<float>(TextWidth(text, f)); }

void Graphics::TextWidths(std::u16string_view text, const FontSpec& f, float* out) {
  std::fill(out, out + text.size(), 0.0f);
  for (std::size_t i = 0; i < text.size();) {
    const Character c = CharacterAt(text, i);
    out[i] = static_cast<float>(c.width * f.size);
    i += c.units;
  }
}

FontMetrics Graphics::Metrics(const FontSpec& f) {
  const float ascent = static_cast<float>(-kAscent * f.size), descent = static_cast<float>(kDescent * f.size);
  return {ascent, ascent, descent, descent, 0};
}

}  // namespace arun::fw
