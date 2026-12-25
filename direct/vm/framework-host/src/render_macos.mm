// Graphics on macOS. CoreGraphics draws shapes and CoreText draws text into
// the bitmaps' own memory; ImageIO reads and writes image files. Gradients,
// drawn bitmaps and scaled copies are computed here, pixel by pixel:
// CoreGraphics has neither repeated nor mirrored gradients and samples images
// in its own way, and the results are to be those of render.cc.
//
// Every context, colour and image has the same colour space, so that no pixel
// value is ever converted. Objects follow the Create/Copy rule and are held by
// Ref. Contexts start at the bottom left; TopDown() turns them round once,
// when they are made.
#include "render.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <ImageIO/ImageIO.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>
#include <numbers>
#include <optional>
#include <utility>

namespace arun::fw {
namespace {

// Owns one reference of a CoreFoundation or CoreGraphics object.
template <typename T>
class Ref {
 public:
  Ref() = default;
  explicit Ref(T owned) : p_(owned) {}
  Ref(Ref&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
  ~Ref() {
    if (p_ != nullptr) CFRelease(p_);
  }
  Ref& operator=(Ref&& o) noexcept {
    std::swap(p_, o.p_);
    return *this;
  }
  T get() const { return p_; }
  explicit operator bool() const { return p_ != nullptr; }

 private:
  T p_ = nullptr;
};

// 0xAARRGGBB in memory order B, G, R, A, premultiplied; and the same without
// premultiplication, and with an ignored alpha.
constexpr std::uint32_t kLittle = static_cast<std::uint32_t>(kCGBitmapByteOrder32Little);
constexpr std::uint32_t kPremultiplied = kLittle | static_cast<std::uint32_t>(kCGImageAlphaPremultipliedFirst);
constexpr std::uint32_t kStraight = kLittle | static_cast<std::uint32_t>(kCGImageAlphaFirst);
constexpr std::uint32_t kNoAlpha = kLittle | static_cast<std::uint32_t>(kCGImageAlphaNoneSkipFirst);

constexpr int kMaxSize = 16384;

bool Finite(std::initializer_list<float> values) {
  for (float v : values) {
    if (!std::isfinite(v)) return false;
  }
  return true;
}

std::uint32_t FloatBits(float f) {
  std::uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}

// --- pixels --------------------------------------------------------------------

std::uint32_t Premultiply(std::uint32_t argb) {
  const std::uint32_t a = argb >> 24;
  if (a == 255) return argb;
  if (a == 0) return 0;
  auto ch = [&](int shift) { return ((((argb >> shift) & 0xff) * a + 127) / 255) << shift; };
  return (a << 24) | ch(16) | ch(8) | ch(0);
}

std::uint32_t Unpremultiply(std::uint32_t p) {
  const std::uint32_t a = p >> 24;
  if (a == 255) return p;
  if (a == 0) return 0;
  auto ch = [&](int shift) { return std::min<std::uint32_t>(255, (((p >> shift) & 0xff) * 255 + a / 2) / a) << shift; };
  return (a << 24) | ch(16) | ch(8) | ch(0);
}

// A colour of channels 0..1, premultiplied.
std::uint32_t Pack(float a, float r, float g, float b) {
  auto channel = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
  return channel(a) << 24 | channel(r * a) << 16 | channel(g * a) << 8 | channel(b * a);
}

std::uint32_t PackColor(std::uint32_t argb, float alpha) {
  auto channel = [&](int shift) { return static_cast<float>((argb >> shift) & 0xff) / 255.0f; };
  return Pack(channel(24) * alpha, channel(16), channel(8), channel(0));
}

// Every channel times `f` / 255.
std::uint32_t Scale(std::uint32_t p, std::uint32_t f) {
  std::uint32_t even = (p & 0xff00ff) * f + 0x800080, odd = ((p >> 8) & 0xff00ff) * f + 0x800080;
  even = ((even + ((even >> 8) & 0xff00ff)) >> 8) & 0xff00ff;
  odd = (odd + ((odd >> 8) & 0xff00ff)) & 0xff00ff00;
  return even | odd;
}

// Premultiplied `source` over `target`.
std::uint32_t Over(std::uint32_t source, std::uint32_t target) {
  const std::uint32_t a = source >> 24;
  if (a == 255) return source;
  return source + Scale(target, 255 - a);
}

// `a` to `b`, `f` / 256 of the way.
std::uint32_t Mix(std::uint32_t a, std::uint32_t b, std::uint32_t f) {
  const std::uint32_t even = ((a & 0xff00ff) * (256 - f) + (b & 0xff00ff) * f + 0x800080) >> 8;
  const std::uint32_t odd = ((a >> 8) & 0xff00ff) * (256 - f) + ((b >> 8) & 0xff00ff) * f + 0x800080;
  return (even & 0xff00ff) | (odd & 0xff00ff00);
}

// `v` as an index below `n`; what lies outside becomes the nearest one.
int Index(double v, int n) { return v > 0 ? (v < n - 1 ? static_cast<int>(v) : n - 1) : 0; }

// The source pixels one pixel of a scaled image is made of.
struct Taps {
  int first = 0;
  std::vector<float> weights;
};

// As WIC's Fant scaler: smaller images average what a pixel covers, larger
// ones interpolate from the left edge of a pixel.
std::vector<Taps> ScaleTaps(int from, int to) {
  std::vector<Taps> taps(static_cast<std::size_t>(to));
  const double step = static_cast<double>(from) / to;
  for (int i = 0; i < to; ++i) {
    Taps& t = taps[static_cast<std::size_t>(i)];
    const double begin = i * step;
    t.first = Index(begin, from);
    if (from <= to) {
      const auto f = static_cast<float>(begin - t.first);
      t.weights.push_back(1 - f);
      if (t.first + 1 < from) {
        t.weights.push_back(f);
      } else {
        t.weights[0] = 1;
      }
      continue;
    }
    const double end = std::min(begin + step, static_cast<double>(from));
    for (int p = t.first; p < end; ++p) {
      const double covered = std::min(end, p + 1.0) - std::max(begin, static_cast<double>(p));
      if (covered > 1e-6 || t.weights.empty()) t.weights.push_back(static_cast<float>(covered / (end - begin)));
    }
  }
  return taps;
}

// Scales `w` x `h` pixels, `stride` apart, to `out_w` x `out_h`.
void ScalePixels(const std::uint32_t* in, std::size_t stride, int w, int h, std::uint32_t* out, int out_w, int out_h,
                 bool filter) {
  if (!filter) {
    for (int y = 0; y < out_h; ++y) {
      const std::uint32_t* row = in + static_cast<std::size_t>(((y + 1LL) * h - 1) / out_h) * stride;
      for (int x = 0; x < out_w; ++x) *out++ = row[((x + 1LL) * w - 1) / out_w];
    }
    return;
  }
  const std::vector<Taps> columns = ScaleTaps(w, out_w), rows = ScaleTaps(h, out_h);
  std::vector<float> sums(static_cast<std::size_t>(out_w) * 4);
  for (const Taps& row : rows) {
    std::fill(sums.begin(), sums.end(), 0.0f);
    for (std::size_t j = 0; j < row.weights.size(); ++j) {
      const std::uint32_t* line = in + (static_cast<std::size_t>(row.first) + j) * stride;
      float* sum = sums.data();
      for (const Taps& column : columns) {
        const std::uint32_t* pixel = line + column.first;
        for (float weight : column.weights) {
          const std::uint32_t p = *pixel++;
          const float f = weight * row.weights[j];
          for (int c = 0; c < 4; ++c) sum[c] += static_cast<float>((p >> (c * 8)) & 0xff) * f;
        }
        sum += 4;
      }
    }
    for (std::size_t x = 0; x < static_cast<std::size_t>(out_w); ++x) {
      std::uint32_t p = 0;
      for (std::size_t c = 0; c < 4; ++c) {
        p |= static_cast<std::uint32_t>(std::min(sums[x * 4 + c] + 0.5f, 255.0f)) << (c * 8);
      }
      *out++ = p;
    }
  }
}

// --- gradients and bitmaps as colours of a pixel ----------------------------------------

CGAffineTransform Matrix(const float m[6]) { return CGAffineTransformMake(m[0], m[1], m[2], m[3], m[4], m[5]); }

bool Invertible(const CGAffineTransform& m) {
  const double determinant = m.a * m.d - m.b * m.c;
  return std::isfinite(determinant) && determinant != 0;
}

// The shader of a paint, evaluated at device pixels.
class Gradient {
 public:
  // [kind, tile, n, m0..m5, geometry..., colors(n as int bits), positions(n)];
  // nothing if `shader` is not a gradient.
  static std::optional<Gradient> Make(std::span<const float> shader, const CGAffineTransform& to_device, float alpha) {
    if (shader.size() < 9) return std::nullopt;
    const int kind = static_cast<int>(shader[0]);
    const int n = static_cast<int>(shader[2]);
    const std::size_t geometry = kind == 1 ? 4 : 3;
    if ((kind != 1 && kind != 2) || n < 2 || n > 64 || shader.size() < 9 + geometry + 2ull * static_cast<unsigned>(n)) {
      return std::nullopt;
    }
    Gradient out;
    out.linear_ = kind == 1;
    out.tile_ = static_cast<int>(shader[1]);
    const float* g = shader.data() + 9;
    out.Fill(g + geometry, n, alpha);

    // Device pixels to the gradient's own coordinates, in which it runs from
    // x = 0 to x = 1, or from the origin to a radius of 1.
    CGAffineTransform own = CGAffineTransformConcat(Matrix(shader.data() + 3), to_device);
    if (kind == 1) {
      const double dx = g[2] - g[0], dy = g[3] - g[1];
      own = CGAffineTransformConcat(CGAffineTransformMake(dx, dy, -dy, dx, g[0], g[1]), own);
    } else {
      if (!(g[2] > 0)) {
        std::fill(out.table_.begin(), out.table_.end(), out.table_.back());
        return out;
      }
      own = CGAffineTransformConcat(CGAffineTransformMake(g[2], 0, 0, g[2], g[0], g[1]), own);
    }
    if (Invertible(own)) {
      out.inverse_ = CGAffineTransformInvert(own);
    } else {
      std::fill(out.table_.begin(), out.table_.end(), out.Mean());
    }
    return out;
  }

  std::uint32_t At(int x, int y) const {
    const double px = x + 0.5, py = y + 0.5;
    double t = inverse_.a * px + inverse_.c * py + inverse_.tx;
    if (!linear_) t = std::hypot(t, inverse_.b * px + inverse_.d * py + inverse_.ty);
    if (tile_ == 1) {
      t -= std::floor(t);
    } else if (tile_ == 2) {
      t = std::fabs(t - 2 * std::floor(t / 2 + 0.5));
    }
    return table_[static_cast<std::size_t>(Index(t * (kSteps - 1) + 0.5, kSteps))];
  }

 private:
  static constexpr int kSteps = 2048;

  // The colours along the gradient, premultiplied after mixing.
  void Fill(const float* colors, int n, float alpha) {
    struct Stop {
      float position, channel[4];
    };
    std::vector<Stop> stops(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
      Stop& s = stops[static_cast<std::size_t>(i)];
      float position = colors[n + i];
      if (!std::isfinite(position) || position < 0) position = static_cast<float>(i) / static_cast<float>(n - 1);
      s.position = std::clamp(position, 0.0f, 1.0f);
      for (int c = 0; c < 4; ++c) s.channel[c] = static_cast<float>((FloatBits(colors[i]) >> (24 - c * 8)) & 0xff) / 255.0f;
    }
    std::stable_sort(stops.begin(), stops.end(), [](const Stop& a, const Stop& b) { return a.position < b.position; });
    table_.resize(kSteps);
    std::size_t next = 0;  // the first stop past the step
    for (int i = 0; i < kSteps; ++i) {
      const float t = static_cast<float>(i) / (kSteps - 1);
      while (next < stops.size() && stops[next].position <= t) ++next;
      const Stop& a = stops[next > 0 ? next - 1 : 0];
      const Stop& b = stops[next < stops.size() ? next : stops.size() - 1];
      const float f = b.position > a.position ? (t - a.position) / (b.position - a.position) : 0;
      float mixed[4];
      for (int c = 0; c < 4; ++c) mixed[c] = a.channel[c] + (b.channel[c] - a.channel[c]) * f;
      table_[static_cast<std::size_t>(i)] = Pack(mixed[0] * alpha, mixed[1], mixed[2], mixed[3]);
    }
  }

  std::uint32_t Mean() const {
    std::uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
      std::uint64_t sum = 0;
      for (std::uint32_t p : table_) sum += (p >> shift) & 0xff;
      out |= static_cast<std::uint32_t>((sum + kSteps / 2) / kSteps) << shift;
    }
    return out;
  }

  bool linear_ = true;
  int tile_ = 0;  // 0 clamp, 1 repeat, 2 mirror
  CGAffineTransform inverse_ = {0, 0, 0, 0, 0, 0};
  std::vector<std::uint32_t> table_;
};

// The pixels of a bitmap, mapped to device pixels. Beyond its edges, the edge.
struct Texture {
  const std::uint32_t* pixels;
  int width, height;
  CGAffineTransform inverse;  // device to bitmap
  bool filter;
  std::uint32_t alpha;  // 0..255

  std::uint32_t Pixel(double x, double y) const {
    return pixels[static_cast<std::size_t>(Index(y, height)) * static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(Index(x, width))];
  }
  std::uint32_t At(int x, int y) const {
    const double px = x + 0.5, py = y + 0.5;
    double u = inverse.a * px + inverse.c * py + inverse.tx, v = inverse.b * px + inverse.d * py + inverse.ty;
    std::uint32_t p;
    if (!filter) {
      p = Pixel(u, v);
    } else {
      u -= 0.5;
      v -= 0.5;
      const double left = std::floor(u), top = std::floor(v);
      // Rounded, so that a pixel that lies on one of the bitmap's is that one.
      const auto fx = static_cast<std::uint32_t>(Index((u - left) * 256 + 0.5, 257));
      const auto fy = static_cast<std::uint32_t>(Index((v - top) * 256 + 0.5, 257));
      p = Mix(Mix(Pixel(left, top), Pixel(left + 1, top), fx), Mix(Pixel(left, top + 1), Pixel(left + 1, top + 1), fx), fy);
    }
    return alpha == 255 ? p : Scale(p, alpha);
  }
};

struct DeviceRect {
  int l = 0, t = 0, r = 0, b = 0;
  bool empty() const { return l >= r || t >= b; }
};

}  // namespace

struct NativeBitmap {
  int width = 0;
  int height = 0;
  bool has_alpha = true;
  bool pinned = false;
  std::uint64_t generation = 1;
  // Premultiplied, rows top-down without gaps. Copy and Encode hold them while
  // they read them without the lock.
  std::shared_ptr<std::uint32_t[]> pixels;
  Ref<CGContextRef> context;                // draws into `pixels`; made by the first draw

  std::uint32_t* Row(int y) const { return pixels.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width); }
  std::size_t Count() const { return static_cast<std::size_t>(width) * static_cast<std::size_t>(height); }
};

struct Graphics::Impl {
  std::mutex lock;
  DecodeTurn::Slots decoders{DecodeTurn::Count()};
  Ref<CGColorSpaceRef> space;
  std::unordered_set<NativeBitmap*> live;
  std::map<std::tuple<int, int, int, int>, Ref<CTFontRef>> fonts;

  // A bitmap of transparent black, not yet live; null if there is no memory.
  static std::unique_ptr<NativeBitmap> New(int width, int height) {
    auto b = std::make_unique<NativeBitmap>();
    b->width = width;
    b->height = height;
    b->pixels.reset(new (std::nothrow) std::uint32_t[b->Count()]());
    if (!b->pixels) b.reset();
    return b;
  }

  NativeBitmap* Keep(std::unique_ptr<NativeBitmap> b) {
    std::lock_guard<std::mutex> hold(lock);
    live.insert(b.get());
    return b.release();
  }

  // --- contexts ----------------------------------------------------------------

  Ref<CGContextRef> Context(std::uint32_t* pixels, int width, int height) const {
    return Ref<CGContextRef>(CGBitmapContextCreate(pixels, static_cast<std::size_t>(width),
                                                   static_cast<std::size_t>(height), 8, static_cast<std::size_t>(width) * 4,
                                                   space.get(), kPremultiplied));
  }

  // A context to draw with: y runs down, colours are of `space`, text is grey
  // and may start between two pixels.
  Ref<CGContextRef> TopDown(std::uint32_t* pixels, int width, int height) const {
    Ref<CGContextRef> context = Context(pixels, width, height);
    if (CGContextRef c = context.get()) {
      CGContextTranslateCTM(c, 0, height);
      CGContextScaleCTM(c, 1, -1);
      CGContextSetFillColorSpace(c, space.get());
      CGContextSetStrokeColorSpace(c, space.get());
      CGContextSetAllowsFontSmoothing(c, false);
      CGContextSetShouldSmoothFonts(c, false);
      CGContextSetAllowsFontSubpixelPositioning(c, true);
      CGContextSetShouldSubpixelPositionFonts(c, true);
    }
    return context;
  }

  static void SetColor(CGContextRef c, std::uint32_t argb, float alpha) {
    auto channel = [&](int shift) { return static_cast<CGFloat>((argb >> shift) & 0xff) / 255.0; };
    const CGFloat components[4] = {channel(16), channel(8), channel(0), 1};
    CGContextSetFillColor(c, components);
    CGContextSetStrokeColor(c, components);
    CGContextSetAlpha(c, channel(24) * alpha);  // unlike the colour's, it also applies to emoji
  }

  // --- drawing -------------------------------------------------------------------

  // Starts a draw into `t`; false if nothing can be drawn.
  static bool Begin(NativeBitmap* t, const DrawState& s) {
    ++t->generation;
    return s.clip[0] < s.clip[2] && s.clip[1] < s.clip[3] && s.alpha > 0 &&
           Finite({s.m[0], s.m[1], s.m[2], s.m[3], s.m[4], s.m[5]}) && Invertible(Matrix(s.m));
  }

  static DeviceRect Clip(const NativeBitmap* t, const DrawState& s) {
    return {std::max(s.clip[0], 0), std::max(s.clip[1], 0), std::min(s.clip[2], t->width), std::min(s.clip[3], t->height)};
  }

  // The pixels inside the clip that `box`, in the canvas' coordinates, touches.
  static DeviceRect Touched(const NativeBitmap* t, const DrawState& s, CGRect box) {
    DeviceRect d = Clip(t, s);
    box = CGRectApplyAffineTransform(box, Matrix(s.m));
    d.l = static_cast<int>(std::clamp<double>(std::floor(CGRectGetMinX(box)), d.l, std::max(d.l, d.r)));
    d.t = static_cast<int>(std::clamp<double>(std::floor(CGRectGetMinY(box)), d.t, std::max(d.t, d.b)));
    d.r = static_cast<int>(std::clamp<double>(std::ceil(CGRectGetMaxX(box)), d.l, std::max(d.l, d.r)));
    d.b = static_cast<int>(std::clamp<double>(std::ceil(CGRectGetMaxY(box)), d.t, std::max(d.t, d.b)));
    return d;
  }

  // Fills `d` with `color`, premultiplied: over what is there, or instead of it.
  static void FillPixels(NativeBitmap* t, const DeviceRect& d, std::uint32_t color, bool replace) {
    if (d.empty()) return;
    for (int y = d.t; y < d.b; ++y) {
      std::uint32_t* row = t->Row(y);
      if (replace || color >> 24 == 255) {
        std::fill(row + d.l, row + d.r, color);
      } else {
        for (int x = d.l; x < d.r; ++x) row[x] = Over(color, row[x]);
      }
    }
  }

  // If the canvas' axes are those of the bitmap: whether the edges of `rect`
  // are edges of pixels, and which they are. Without antialiasing, the pixels
  // with their centre inside.
  static bool OnPixels(const NativeBitmap* t, const DrawState& s, CGRect rect, bool antialias, DeviceRect* out) {
    if (!((s.m[1] == 0 && s.m[2] == 0) || (s.m[0] == 0 && s.m[3] == 0))) return false;
    rect = CGRectApplyAffineTransform(rect, Matrix(s.m));
    double edges[4] = {CGRectGetMinX(rect), CGRectGetMinY(rect), CGRectGetMaxX(rect), CGRectGetMaxY(rect)};
    for (double& e : edges) {
      const double nearest = std::ceil(e - 0.5);
      if (antialias && std::fabs(e - nearest) > 1e-3) return false;
      e = nearest;
    }
    const DeviceRect clip = Clip(t, s);
    auto within = [](double v, int low, int high) { return static_cast<int>(std::clamp<double>(v, low, std::max(low, high))); };
    out->l = within(edges[0], clip.l, clip.r);
    out->t = within(edges[1], clip.t, clip.b);
    out->r = within(edges[2], clip.l, clip.r);
    out->b = within(edges[3], clip.t, clip.b);
    return true;
  }

  // Runs `draw(context)` with the clip, the matrix and antialiasing set, on
  // the bitmap itself in one colour.
  template <typename Draw>
  void DrawSolid(NativeBitmap* t, const DrawState& s, std::uint32_t color, bool antialias, Draw&& draw) {
    if (!t->context) t->context = TopDown(t->pixels.get(), t->width, t->height);
    CGContextRef c = t->context.get();
    if (c == nullptr) return;
    CGContextSaveGState(c);
    CGContextClipToRect(c, CGRectMake(s.clip[0], s.clip[1], static_cast<double>(s.clip[2]) - s.clip[0],
                                      static_cast<double>(s.clip[3]) - s.clip[1]));
    CGContextConcatCTM(c, Matrix(s.m));
    CGContextSetShouldAntialias(c, antialias);
    SetColor(c, color, s.alpha);
    draw(c);
    CGContextRestoreGState(c);
  }

  // The same with the colours of `source`: what `draw` covers of `area` is
  // drawn aside in black, and its alpha is the share of the colour.
  template <typename Source, typename Draw>
  void DrawFrom(NativeBitmap* t, const DrawState& s, const Source& source, const DeviceRect& area, bool antialias,
                Draw&& draw) {
    if (area.empty()) return;
    const int width = area.r - area.l, height = area.b - area.t;
    std::vector<std::uint32_t> mask(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    {
      const Ref<CGContextRef> context = TopDown(mask.data(), width, height);
      CGContextRef c = context.get();
      if (c == nullptr) return;
      CGContextTranslateCTM(c, -area.l, -area.t);
      CGContextConcatCTM(c, Matrix(s.m));
      CGContextSetShouldAntialias(c, antialias);
      SetColor(c, 0xff000000, 1);
      draw(c);
    }
    const std::uint32_t* covered = mask.data();
    for (int y = area.t; y < area.b; ++y) {
      std::uint32_t* row = t->Row(y);
      for (int x = area.l; x < area.r; ++x) {
        const std::uint32_t share = *covered++ >> 24;
        if (share == 255) {
          row[x] = Over(source.At(x, y), row[x]);
        } else if (share != 0) {
          row[x] = Over(Scale(source.At(x, y), share), row[x]);
        }
      }
    }
  }

  // `draw` with the paint's gradient or colour. `box`: the canvas area it may touch.
  template <typename Draw>
  void DrawPainted(NativeBitmap* t, const DrawState& s, const PaintSpec& p, CGRect box, bool antialias, Draw&& draw) {
    const float alpha = static_cast<float>(p.color >> 24) / 255.0f * s.alpha;
    if (const std::optional<Gradient> gradient = Gradient::Make(p.shader, Matrix(s.m), alpha)) {
      DrawFrom(t, s, *gradient, Touched(t, s, box), antialias, draw);
    } else {
      DrawSolid(t, s, p.color, antialias, draw);
    }
  }

  static double StrokeWidth(const PaintSpec& p) { return p.stroke_width > 0 ? p.stroke_width : 1.0; }

  // CoreGraphics still covers every touched pixel when antialiasing is off.
  // Android and the Windows renderer keep a pixel only when its centre is in
  // the fill or the stroke.
  void RasterNoAA(NativeBitmap* t, const DrawState& s, CGPathRef path, bool even_odd, const PaintSpec& p) {
    const int style = (p.flags >> kPaintStyleShift) & 3;
    const int cap = (p.flags >> kPaintCapShift) & 3, join = (p.flags >> kPaintJoinShift) & 3;
    const double width = StrokeWidth(p), miter = std::clamp(p.miter, 1.0f, 100.0f);
    Ref<CGPathRef> stroked;
    if (style == 1 || style == 2) {
      stroked = Ref<CGPathRef>(CGPathCreateCopyByStrokingPath(
          path, nullptr, width, cap == 1 ? kCGLineCapRound : cap == 2 ? kCGLineCapSquare : kCGLineCapButt,
          join == 1 ? kCGLineJoinRound : join == 2 ? kCGLineJoinBevel : kCGLineJoinMiter, miter));
    }
    const CGAffineTransform inverse = CGAffineTransformInvert(Matrix(s.m));
    CGRect box = CGPathGetBoundingBox(path);
    if (stroked) box = CGRectUnion(box, CGPathGetBoundingBox(stroked.get()));
    const DeviceRect area = Touched(t, s, box);
    const std::uint32_t color = PackColor(p.color, s.alpha);
    for (int y = area.t; y < area.b; ++y) {
      std::uint32_t* row = t->Row(y);
      for (int x = area.l; x < area.r; ++x) {
        const CGPoint user = CGPointApplyAffineTransform(CGPointMake(x + 0.5, y + 0.5), inverse);
        const bool filled = (style == 0 || style == 2) && CGPathContainsPoint(path, nullptr, user, even_odd);
        const bool outlined = stroked && CGPathContainsPoint(stroked.get(), nullptr, user, false);
        if (filled || outlined) row[x] = Over(color, row[x]);
      }
    }
  }

  // Fills and/or strokes `path` per the paint style.
  void Paint(NativeBitmap* t, const DrawState& s, CGPathRef path, bool even_odd, const PaintSpec& p) {
    const CGRect box = CGPathGetBoundingBox(path);
    if (CGRectIsNull(box)) return;  // no point in it
    const int style = (p.flags >> kPaintStyleShift) & 3;
    const bool antialias = (p.flags & kPaintAntiAlias) != 0;
    if (!antialias && p.shader.empty()) {
      RasterNoAA(t, s, path, even_odd, p);
      return;
    }
    if (style == 0 || style == 2) {
      DrawPainted(t, s, p, box, antialias, [&](CGContextRef c) {
        CGContextAddPath(c, path);
        if (even_odd) {
          CGContextEOFillPath(c);
        } else {
          CGContextFillPath(c);
        }
      });
    }
    if (style == 1 || style == 2) {
      const int cap = (p.flags >> kPaintCapShift) & 3, join = (p.flags >> kPaintJoinShift) & 3;
      const double width = StrokeWidth(p), miter = std::clamp(p.miter, 1.0f, 100.0f);
      const double reach = width * (join == 0 ? std::max(miter, 1.0) : 1.0);
      DrawPainted(t, s, p, CGRectInset(box, -reach, -reach), antialias, [&](CGContextRef c) {
        CGContextSetLineWidth(c, width);
        CGContextSetLineCap(c, cap == 1 ? kCGLineCapRound : cap == 2 ? kCGLineCapSquare : kCGLineCapButt);
        CGContextSetLineJoin(c, join == 1 ? kCGLineJoinRound : join == 2 ? kCGLineJoinBevel : kCGLineJoinMiter);
        CGContextSetMiterLimit(c, miter);
        CGContextAddPath(c, path);
        CGContextStrokePath(c);
      });
    }
  }

  // --- text ------------------------------------------------------------------------

  static double FontSize(const FontSpec& f) {
    return std::clamp(static_cast<int>(std::lround(f.size * 64)), 64, 2048 * 64) / 64.0;
  }

  // The families are always installed; CoreText takes characters they lack
  // (emoji, Chinese, ...) from others by itself.
  static CFStringRef FontName(const FontSpec& f) {
    const bool italic = f.italic;
    if (f.family == 1) {
      if (f.weight >= 600) return italic ? CFSTR("Times-BoldItalic") : CFSTR("Times-Bold");
      return italic ? CFSTR("Times-Italic") : CFSTR("Times-Roman");
    }
    if (f.family == 2) {
      if (f.weight >= 600) return italic ? CFSTR("Menlo-BoldItalic") : CFSTR("Menlo-Bold");
      return italic ? CFSTR("Menlo-Italic") : CFSTR("Menlo-Regular");
    }
    if (f.weight >= 600) return italic ? CFSTR("HelveticaNeue-BoldItalic") : CFSTR("HelveticaNeue-Bold");
    if (f.weight >= 450) return italic ? CFSTR("HelveticaNeue-MediumItalic") : CFSTR("HelveticaNeue-Medium");
    if (f.weight >= 350) return italic ? CFSTR("HelveticaNeue-Italic") : CFSTR("HelveticaNeue");
    if (f.weight >= 250) return italic ? CFSTR("HelveticaNeue-LightItalic") : CFSTR("HelveticaNeue-Light");
    if (f.weight >= 150) return italic ? CFSTR("HelveticaNeue-ThinItalic") : CFSTR("HelveticaNeue-Thin");
    return italic ? CFSTR("HelveticaNeue-UltraLightItalic") : CFSTR("HelveticaNeue-UltraLight");
  }

  CTFontRef Font(const FontSpec& f) {
    const double size = FontSize(f);
    const auto key = std::make_tuple(f.family, std::clamp(f.weight, 100, 900), f.italic ? 1 : 0, static_cast<int>(size * 64));
    const auto it = fonts.find(key);
    if (it != fonts.end()) return it->second.get();
    Ref<CTFontRef> font(CTFontCreateWithName(FontName(f), size, nullptr));
    if (!font) return nullptr;
    if (fonts.size() > 512) fonts.clear();
    return fonts.emplace(key, std::move(font)).first->second.get();
  }

  // One line of text in the context's fill colour. Without ligatures, so that
  // every letter has a width of its own.
  Ref<CTLineRef> Line(std::u16string_view text, const FontSpec& f) {
    CTFontRef font = Font(f);
    if (font == nullptr || text.empty() || text.size() > (1u << 20)) return {};
    const int none = 0;
    const Ref<CFNumberRef> ligatures(CFNumberCreate(nullptr, kCFNumberIntType, &none));
    const Ref<CFStringRef> string(CFStringCreateWithCharacters(nullptr, reinterpret_cast<const UniChar*>(text.data()),
                                                               static_cast<CFIndex>(text.size())));
    if (!ligatures || !string) return {};
    const void* keys[] = {kCTFontAttributeName, kCTForegroundColorFromContextAttributeName, kCTLigatureAttributeName};
    const void* values[] = {font, kCFBooleanTrue, ligatures.get()};
    const Ref<CFDictionaryRef> attributes(
        CFDictionaryCreate(nullptr, keys, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    if (!attributes) return {};
    const Ref<CFAttributedStringRef> attributed(CFAttributedStringCreate(nullptr, string.get(), attributes.get()));
    if (!attributed) return {};
    return Ref<CTLineRef>(CTLineCreateWithAttributedString(attributed.get()));
  }

  // --- images ------------------------------------------------------------------------

  static Ref<CGImageSourceRef> Open(std::span<const std::uint8_t> bytes) {
    const Ref<CFDataRef> data(CFDataCreate(nullptr, bytes.data(), static_cast<CFIndex>(bytes.size())));
    if (!data) return {};
    return Ref<CGImageSourceRef>(CGImageSourceCreateWithData(data.get(), nullptr));
  }

  static bool HasAlpha(CGImageRef image) {
    const CGImageAlphaInfo info = CGImageGetAlphaInfo(image);
    return info != kCGImageAlphaNone && info != kCGImageAlphaNoneSkipFirst && info != kCGImageAlphaNoneSkipLast;
  }

  // Draws `image` over all of a context as wide and high as it is.
  static bool Unpack(CGContextRef c, CGImageRef image) {
    if (c == nullptr) return false;
    CGContextSetInterpolationQuality(c, kCGInterpolationNone);
    CGContextDrawImage(c, CGRectMake(0, 0, static_cast<double>(CGImageGetWidth(image)), static_cast<double>(CGImageGetHeight(image))),
                       image);
    return true;
  }

  // The values of the image as they are in the file: whatever colour space it
  // is in, it is taken to be the bitmaps'.
  bool Unpack(CGImageRef image, NativeBitmap* b) const {
    CGColorSpaceRef from = CGImageGetColorSpace(image);
    const CGColorSpaceModel model = from != nullptr ? CGColorSpaceGetModel(from) : kCGColorSpaceModelUnknown;
    if (model == kCGColorSpaceModelMonochrome) return UnpackGray(image, b);
    Ref<CGImageRef> plain;
    if (model == kCGColorSpaceModelRGB) {
      plain = Ref<CGImageRef>(CGImageCreateCopyWithColorSpace(image, space.get()));
    } else if (model == kCGColorSpaceModelIndexed) {
      CGColorSpaceRef base = CGColorSpaceGetBaseColorSpace(from);
      const std::size_t colors = CGColorSpaceGetColorTableCount(from);
      if (base != nullptr && CGColorSpaceGetModel(base) == kCGColorSpaceModelRGB && colors > 0) {
        std::vector<unsigned char> table(colors * 3);
        CGColorSpaceGetColorTable(from, table.data());
        const Ref<CGColorSpaceRef> indexed(CGColorSpaceCreateIndexed(space.get(), colors - 1, table.data()));
        if (indexed) plain = Ref<CGImageRef>(CGImageCreateCopyWithColorSpace(image, indexed.get()));
      }
    }
    const Ref<CGContextRef> context = Context(b->pixels.get(), b->width, b->height);
    return Unpack(context.get(), plain ? plain.get() : image);
  }

  // Grey has no exact way into an RGB context: its values and its alpha are
  // drawn apart.
  bool UnpackGray(CGImageRef image, NativeBitmap* b) const {
    const auto width = static_cast<std::size_t>(b->width), height = static_cast<std::size_t>(b->height);
    const Ref<CGColorSpaceRef> gray(CGColorSpaceCreateDeviceGray());
    const Ref<CGImageRef> plain(CGImageCreateCopyWithColorSpace(image, gray.get()));
    std::vector<std::uint8_t> values(b->Count()), alphas;
    {
      const Ref<CGContextRef> context(
          CGBitmapContextCreate(values.data(), width, height, 8, width, gray.get(), static_cast<std::uint32_t>(kCGImageAlphaNone)));
      if (!Unpack(context.get(), plain ? plain.get() : image)) return false;
    }
    if (HasAlpha(image)) {
      alphas.resize(b->Count());
      const Ref<CGContextRef> context(
          CGBitmapContextCreate(alphas.data(), width, height, 8, width, nullptr, static_cast<std::uint32_t>(kCGImageAlphaOnly)));
      if (!Unpack(context.get(), image)) return false;
    }
    for (std::size_t i = 0; i < b->Count(); ++i) {
      const std::uint32_t a = alphas.empty() ? 255 : alphas[i];
      b->pixels[i] = a << 24 | std::min<std::uint32_t>(values[i], a) * 0x010101;  // drawn over black: premultiplied
    }
    return true;
  }
};

// --- Graphics ------------------------------------------------------------------------

Graphics* Graphics::Get(std::string* error) {
  static std::mutex init_lock;
  static Graphics* instance = nullptr;
  std::lock_guard<std::mutex> hold(init_lock);
  if (instance != nullptr) return instance;
  auto impl = std::make_unique<Impl>();
  impl->space = Ref<CGColorSpaceRef>(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
  if (!impl->space) {
    *error = "no sRGB colour space";
    return nullptr;
  }
  // Deliberately leaked: bitmaps may be freed by the collector at any point
  // until the process exits.
  instance = new Graphics();
  instance->impl_ = std::move(impl);
  return instance;
}

NativeBitmap* Graphics::CreateBitmap(int width, int height, bool has_alpha, std::string* error) {
  if (width <= 0 || height <= 0 || width > kMaxSize || height > kMaxSize) {
    *error = "bitmap size " + std::to_string(width) + "x" + std::to_string(height) + " out of range";
    return nullptr;
  }
  std::unique_ptr<NativeBitmap> b = Impl::New(width, height);
  if (!b) {
    *error = "no memory for the bitmap";
    return nullptr;
  }
  b->has_alpha = has_alpha;
  return impl_->Keep(std::move(b));
}

NativeBitmap* Graphics::Decode(std::span<const std::uint8_t> bytes, int scale_w, int scale_h, std::string* error) {
  if (bytes.empty() || bytes.size() > (1u << 30)) {
    *error = "no image data";
    return nullptr;
  }
  @autoreleasepool {
    const Ref<CGImageSourceRef> source = Impl::Open(bytes);
    const Ref<CGImageRef> image(source ? CGImageSourceCreateImageAtIndex(source.get(), 0, nullptr) : nullptr);
    if (!image) {
      *error = "image decoding failed";
      return nullptr;
    }
    const std::size_t w = CGImageGetWidth(image.get()), h = CGImageGetHeight(image.get());
    if (w == 0 || h == 0 || w > kMaxSize || h > kMaxSize) {
      *error = "image size " + std::to_string(w) + "x" + std::to_string(h) + " out of range";
      return nullptr;
    }
    if (scale_w > 0 && scale_h > 0 && (scale_w > kMaxSize || scale_h > kMaxSize)) {
      *error = "scaled image too large";
      return nullptr;
    }
    const DecodeTurn turn(&impl_->decoders, w * h);
    std::unique_ptr<NativeBitmap> b = Impl::New(static_cast<int>(w), static_cast<int>(h));
    if (!b || !impl_->Unpack(image.get(), b.get())) {
      *error = "image conversion failed";
      return nullptr;
    }
    if (scale_w > 0 && scale_h > 0 && (scale_w != b->width || scale_h != b->height)) {
      std::unique_ptr<NativeBitmap> scaled = Impl::New(scale_w, scale_h);
      if (!scaled) {
        *error = "no memory for the bitmap";
        return nullptr;
      }
      ScalePixels(b->pixels.get(), w, b->width, b->height, scaled->pixels.get(), scale_w, scale_h, true);
      b = std::move(scaled);
    }
    b->has_alpha = Impl::HasAlpha(image.get());
    return impl_->Keep(std::move(b));
  }
}

bool Graphics::DecodeBounds(std::span<const std::uint8_t> bytes, int* width, int* height) {
  if (bytes.empty()) return false;
  @autoreleasepool {
    const Ref<CGImageSourceRef> source = Impl::Open(bytes);
    if (!source) return false;
    const Ref<CFDictionaryRef> properties(CGImageSourceCopyPropertiesAtIndex(source.get(), 0, nullptr));
    if (!properties) return false;
    int size[2] = {0, 0};
    const CFStringRef keys[2] = {kCGImagePropertyPixelWidth, kCGImagePropertyPixelHeight};
    for (int i = 0; i < 2; ++i) {
      const void* number = CFDictionaryGetValue(properties.get(), keys[i]);
      if (number == nullptr || !CFNumberGetValue(static_cast<CFNumberRef>(number), kCFNumberIntType, &size[i]) || size[i] <= 0) {
        return false;
      }
    }
    *width = size[0];
    *height = size[1];
    return true;
  }
}

NativeBitmap* Graphics::Copy(NativeBitmap* src, int x, int y, int w, int h, int dst_w, int dst_h, bool filter,
                             std::string* error) {
  std::shared_ptr<std::uint32_t[]> pixels;
  std::size_t stride;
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
    pixels = src->pixels;
    stride = static_cast<std::size_t>(src->width);
    has_alpha = src->has_alpha;
  }
  const std::uint32_t* first = pixels.get() + static_cast<std::size_t>(y) * stride + x;
  std::unique_ptr<NativeBitmap> b = Impl::New(dst_w, dst_h);
  if (!b) {
    *error = "no memory for the bitmap";
    return nullptr;
  }
  if (dst_w == w && dst_h == h) {
    for (int row = 0; row < h; ++row) std::copy_n(first + static_cast<std::size_t>(row) * stride, w, b->Row(row));
  } else {
    ScalePixels(first, stride, w, h, b->pixels.get(), dst_w, dst_h, filter);
  }
  b->has_alpha = has_alpha;
  return impl_->Keep(std::move(b));
}

void Graphics::Free(NativeBitmap* b) {
  {
    std::lock_guard<std::mutex> hold(impl_->lock);
    if (impl_->live.erase(b) == 0) return;
  }
  delete b;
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
    std::unique_ptr<NativeBitmap> fresh = Impl::New(width, height);
    if (!fresh) {
      *error = "no memory for the bitmap";
      return false;
    }
    b->context = {};  // before the memory it draws into
    b->pixels = std::move(fresh->pixels);
    b->width = width;
    b->height = height;
    ++b->generation;
  }
  return EraseColor(b, argb);
}

bool Graphics::GetPixels(NativeBitmap* b, int x, int y, int w, int h, std::uint32_t* out, int stride) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (x < 0 || y < 0 || w < 0 || h < 0 || x > b->width - w || y > b->height - h) return false;
  const std::uint32_t opaque = b->has_alpha ? 0 : 0xff000000u;
  for (int row = 0; row < h; ++row) {
    const std::uint32_t* src = b->Row(y + row) + x;
    std::uint32_t* dst = out + static_cast<std::ptrdiff_t>(row) * stride;
    for (int col = 0; col < w; ++col) dst[col] = Unpremultiply(src[col]) | opaque;
  }
  return true;
}

bool Graphics::SetPixels(NativeBitmap* b, int x, int y, int w, int h, const std::uint32_t* in, int stride) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (x < 0 || y < 0 || w < 0 || h < 0 || x > b->width - w || y > b->height - h) return false;
  ++b->generation;
  const std::uint32_t opaque = b->has_alpha ? 0 : 0xff000000u;
  for (int row = 0; row < h; ++row) {
    const std::uint32_t* src = in + static_cast<std::ptrdiff_t>(row) * stride;
    std::uint32_t* dst = b->Row(y + row) + x;
    for (int col = 0; col < w; ++col) dst[col] = Premultiply(src[col] | opaque);
  }
  return true;
}

bool Graphics::EraseColor(NativeBitmap* b, std::uint32_t argb) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++b->generation;
  std::fill_n(b->pixels.get(), b->Count(), Premultiply(b->has_alpha ? argb : (argb | 0xff000000u)));
  return true;
}

bool Graphics::CopyOpaque(NativeBitmap* b, std::vector<std::uint32_t>* out) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  out->resize(b->Count());
  std::transform(b->pixels.get(), b->pixels.get() + b->Count(), out->begin(), [](std::uint32_t p) { return p | 0xff000000u; });
  return true;
}

bool Graphics::CopyPixels(NativeBitmap* b, std::vector<std::uint32_t>* out) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  out->resize(b->Count());
  const std::uint32_t opaque = b->has_alpha ? 0 : 0xff000000u;
  std::transform(b->pixels.get(), b->pixels.get() + b->Count(), out->begin(), [&](std::uint32_t p) { return p | opaque; });
  return true;
}

bool Graphics::StorePixels(NativeBitmap* b, const std::uint32_t* in, int stride) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  ++b->generation;
  const std::uint32_t opaque = b->has_alpha ? 0 : 0xff000000u;
  for (int row = 0; row < b->height; ++row) {
    const std::uint32_t* src = in + static_cast<std::ptrdiff_t>(row) * stride;
    std::transform(src, src + b->width, b->Row(row), [&](std::uint32_t p) { return p | opaque; });
  }
  return true;
}

std::vector<std::uint8_t> Graphics::Encode(NativeBitmap* b, int format, int quality, std::string* error) {
  std::shared_ptr<std::uint32_t[]> stored;
  std::size_t width, height;
  {
    std::lock_guard<std::mutex> hold(impl_->lock);
    if (impl_->live.count(b) == 0) {
      *error = "not a live bitmap";
      return {};
    }
    stored = b->pixels;
    width = static_cast<std::size_t>(b->width);
    height = static_cast<std::size_t>(b->height);
  }
  const bool jpeg = format == 0;
  // Not premultiplied: a JPEG keeps the colours and loses the alpha.
  std::vector<std::uint32_t> pixels(width * height);
  std::transform(stored.get(), stored.get() + pixels.size(), pixels.begin(), Unpremultiply);
  @autoreleasepool {
    const Ref<CGDataProviderRef> provider(CGDataProviderCreateWithData(nullptr, pixels.data(), pixels.size() * 4, nullptr));
    const Ref<CGImageRef> image(CGImageCreate(width, height, 8, 32, width * 4, impl_->space.get(),
                                              jpeg ? kNoAlpha : kStraight, provider.get(), nullptr, false,
                                              kCGRenderingIntentDefault));
    const double share = std::clamp(quality, 0, 100) / 100.0;
    const Ref<CFNumberRef> number(CFNumberCreate(nullptr, kCFNumberDoubleType, &share));
    const void* keys[] = {kCGImageDestinationLossyCompressionQuality};
    const void* values[] = {number.get()};
    const Ref<CFDictionaryRef> options(
        CFDictionaryCreate(nullptr, keys, values, jpeg ? 1 : 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    const Ref<CFMutableDataRef> data(CFDataCreateMutable(nullptr, 0));
    const Ref<CGImageDestinationRef> destination(
        CGImageDestinationCreateWithData(data.get(), jpeg ? CFSTR("public.jpeg") : CFSTR("public.png"), 1, nullptr));
    if (image && destination) {
      CGImageDestinationAddImage(destination.get(), image.get(), options.get());
      if (CGImageDestinationFinalize(destination.get())) {
        const UInt8* first = CFDataGetBytePtr(data.get());
        return std::vector<std::uint8_t>(first, first + CFDataGetLength(data.get()));
      }
    }
  }
  *error = "image encoding failed";
  return {};
}

std::string Graphics::WritePng(NativeBitmap* b, const std::filesystem::path& path) {
  std::string error;
  const std::vector<std::uint8_t> png = Encode(b, 1, 100, &error);
  if (png.empty()) return error.empty() ? "PNG encoding failed" : error;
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
  Impl::FillPixels(t, Impl::Clip(t, s), PackColor(argb, s.alpha), src_mode);
}

void Graphics::DrawRect(NativeBitmap* t, const DrawState& s, float l, float top, float r, float b, float rx, float ry,
                        const PaintSpec& p) {
  if (!Finite({l, top, r, b, rx, ry})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const CGRect rect = CGRectMake(std::min(l, r), std::min(top, b), std::fabs(static_cast<double>(r) - l),
                                 std::fabs(static_cast<double>(b) - top));
  const bool round = rx > 0 && ry > 0;
  // Most rectangles of a user interface: one colour, from pixel to pixel.
  DeviceRect d;
  if (!round && ((p.flags >> kPaintStyleShift) & 3) == 0 && !Gradient::Make(p.shader, Matrix(s.m), 1) &&
      Impl::OnPixels(t, s, rect, (p.flags & kPaintAntiAlias) != 0, &d)) {
    Impl::FillPixels(t, d, PackColor(p.color, s.alpha), false);
    return;
  }
  const Ref<CGMutablePathRef> path(CGPathCreateMutable());
  if (round) {
    CGPathAddRoundedRect(path.get(), nullptr, rect, std::min<double>(rx, rect.size.width / 2),
                         std::min<double>(ry, rect.size.height / 2));
  } else {
    CGPathAddRect(path.get(), nullptr, rect);
  }
  impl_->Paint(t, s, path.get(), false, p);
}

void Graphics::DrawOval(NativeBitmap* t, const DrawState& s, float l, float top, float r, float b, const PaintSpec& p) {
  if (!Finite({l, top, r, b})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const Ref<CGMutablePathRef> path(CGPathCreateMutable());
  CGPathAddEllipseInRect(path.get(), nullptr,
                         CGRectMake(std::min(l, r), std::min(top, b), std::fabs(static_cast<double>(r) - l),
                                    std::fabs(static_cast<double>(b) - top)));
  impl_->Paint(t, s, path.get(), false, p);
}

void Graphics::DrawArc(NativeBitmap* t, const DrawState& s, float l, float top, float r, float b, float start,
                       float sweep, bool use_center, const PaintSpec& p) {
  if (!Finite({l, top, r, b, start, sweep}) || sweep == 0) return;
  if (sweep >= 360 || sweep <= -360) {
    if (!use_center) {
      DrawOval(t, s, l, top, r, b, p);
      return;
    }
    sweep = sweep > 0 ? 359.99f : -359.99f;
  }
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  // An arc of the unit circle, stretched. Angles grow from x to y, which is
  // clockwise here.
  const CGAffineTransform stretch = CGAffineTransformMake((r - l) / 2, 0, 0, (b - top) / 2, (l + r) / 2, (top + b) / 2);
  const double radians = std::numbers::pi / 180;
  const Ref<CGMutablePathRef> path(CGPathCreateMutable());
  if (use_center) CGPathMoveToPoint(path.get(), &stretch, 0, 0);
  CGPathAddRelativeArc(path.get(), &stretch, 0, 0, 1, start * radians, sweep * radians);
  if (use_center) CGPathCloseSubpath(path.get());
  impl_->Paint(t, s, path.get(), false, p);
}

void Graphics::DrawLine(NativeBitmap* t, const DrawState& s, float x0, float y0, float x1, float y1,
                        const PaintSpec& p) {
  if (!Finite({x0, y0, x1, y1})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const Ref<CGMutablePathRef> path(CGPathCreateMutable());
  PaintSpec stroke = p;
  stroke.flags &= ~(3 << kPaintStyleShift);
  if (x0 == x1 && y0 == y1) {
    // No line, but its caps: a dot or a square.
    const int cap = (p.flags >> kPaintCapShift) & 3;
    const double width = Impl::StrokeWidth(p);
    const CGRect rect = CGRectMake(x0 - width / 2, y0 - width / 2, width, width);
    if (cap == 1) CGPathAddEllipseInRect(path.get(), nullptr, rect);
    if (cap == 2) CGPathAddRect(path.get(), nullptr, rect);
  } else {
    CGPathMoveToPoint(path.get(), nullptr, x0, y0);
    CGPathAddLineToPoint(path.get(), nullptr, x1, y1);
    stroke.flags |= 1 << kPaintStyleShift;
  }
  impl_->Paint(t, s, path.get(), false, stroke);
}

void Graphics::DrawPath(NativeBitmap* t, const DrawState& s, std::span<const float> ops, bool even_odd,
                        const PaintSpec& p) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const Ref<CGMutablePathRef> path(CGPathCreateMutable());
  bool open = false;
  float last[2] = {0, 0};
  std::size_t i = 0;
  while (i < ops.size()) {
    const int verb = std::isfinite(ops[i]) ? static_cast<int>(ops[i]) : -1;
    ++i;
    if (verb == 4) {
      if (open) CGPathCloseSubpath(path.get());
      open = false;
      continue;
    }
    // A path with an unknown verb, too few or infinite coordinates is not drawn.
    if (verb < 0 || verb > 4) return;
    const std::size_t n = verb == 3 ? 6 : verb == 2 ? 4 : 2;
    if (i + n > ops.size()) return;
    const float* v = ops.data() + i;
    for (std::size_t k = 0; k < n; ++k) {
      if (!std::isfinite(v[k])) return;
    }
    if (verb == 0) {
      open = false;  // the figure starts with its first line
    } else if (!open) {
      CGPathMoveToPoint(path.get(), nullptr, last[0], last[1]);
      open = true;
    }
    if (verb == 1) CGPathAddLineToPoint(path.get(), nullptr, v[0], v[1]);
    if (verb == 2) CGPathAddQuadCurveToPoint(path.get(), nullptr, v[0], v[1], v[2], v[3]);
    if (verb == 3) CGPathAddCurveToPoint(path.get(), nullptr, v[0], v[1], v[2], v[3], v[4], v[5]);
    last[0] = v[n - 2];
    last[1] = v[n - 1];
    i += n;
  }
  impl_->Paint(t, s, path.get(), even_odd, p);
}

void Graphics::DrawBitmap(NativeBitmap* t, const DrawState& s, NativeBitmap* src, const float srcr[4],
                          const float dst[4], int alpha, bool filter) {
  if (src == t || !Finite({srcr[0], srcr[1], srcr[2], srcr[3], dst[0], dst[1], dst[2], dst[3]})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  const double from_w = std::fabs(static_cast<double>(srcr[2]) - srcr[0]), from_h = std::fabs(static_cast<double>(srcr[3]) - srcr[1]);
  const CGRect to = CGRectMake(std::min(dst[0], dst[2]), std::min(dst[1], dst[3]), std::fabs(static_cast<double>(dst[2]) - dst[0]),
                               std::fabs(static_cast<double>(dst[3]) - dst[1]));
  if (!(from_w > 0) || !(from_h > 0) || !(to.size.width > 0) || !(to.size.height > 0)) return;
  // Canvas to bitmap, then device to bitmap.
  const double sx = from_w / to.size.width, sy = from_h / to.size.height;
  const CGAffineTransform to_bitmap = CGAffineTransformMake(sx, 0, 0, sy, std::min(srcr[0], srcr[2]) - to.origin.x * sx,
                                                            std::min(srcr[1], srcr[3]) - to.origin.y * sy);
  const float share = static_cast<float>(std::clamp(alpha, 0, 255)) * s.alpha;
  const Texture texture{src->pixels.get(), src->width, src->height,
                        CGAffineTransformConcat(CGAffineTransformInvert(Matrix(s.m)), to_bitmap), filter,
                        static_cast<std::uint32_t>(std::lround(std::clamp(share, 0.0f, 255.0f)))};
  DeviceRect d;
  if (!Impl::OnPixels(t, s, to, true, &d)) {
    impl_->DrawFrom(t, s, texture, Impl::Touched(t, s, to), true, [&](CGContextRef c) { CGContextFillRect(c, to); });
    return;
  }
  // Most bitmaps are drawn pixel for pixel.
  const CGAffineTransform& m = texture.inverse;
  const double dx = std::round(m.tx), dy = std::round(m.ty);
  const bool moved = m.a == 1 && m.b == 0 && m.c == 0 && m.d == 1 && std::fabs(m.tx - dx) < 1e-3 && std::fabs(m.ty - dy) < 1e-3 &&
                     texture.alpha == 255 && d.l + dx >= 0 && d.t + dy >= 0 && d.r + dx <= src->width && d.b + dy <= src->height;
  for (int y = d.t; y < d.b; ++y) {
    std::uint32_t* row = t->Row(y);
    if (moved) {
      const std::uint32_t* from = src->Row(y + static_cast<int>(dy)) + static_cast<int>(dx);
      for (int x = d.l; x < d.r; ++x) row[x] = Over(from[x], row[x]);
    } else {
      for (int x = d.l; x < d.r; ++x) row[x] = Over(texture.At(x, y), row[x]);
    }
  }
}

void Graphics::DrawText(NativeBitmap* t, const DrawState& s, std::u16string_view text, float x, float y,
                        const FontSpec& f, const PaintSpec& p) {
  if (text.empty() || !Finite({x, y, f.size})) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  if (!Impl::Begin(t, s)) return;
  @autoreleasepool {
    const Ref<CTLineRef> line = impl_->Line(text, f);
    if (!line) return;
    CGFloat ascent = 0, descent = 0;
    const double width = CTLineGetTypographicBounds(line.get(), &ascent, &descent, nullptr);
    CTFontRef font = impl_->Font(f);
    const double size = Impl::FontSize(f);
    const double inked = width - CTLineGetTrailingWhitespaceWidth(line.get());
    const CGRect box = CGRectMake(x - size, y - ascent - size, width + 2 * size, ascent + descent + 2 * size);
    impl_->DrawPainted(t, s, p, box, true, [&](CGContextRef c) {
      // Glyphs stand upright where y runs up: from the start of the baseline.
      CGContextTranslateCTM(c, x, y);
      CGContextScaleCTM(c, 1, -1);
      const double thickness = std::max<double>(CTFontGetUnderlineThickness(font), size / 32);
      auto bar = [&](double middle) { CGContextFillRect(c, CGRectMake(0, middle - thickness / 2, inked, thickness)); };
      if (p.flags & kPaintUnderline) bar(CTFontGetUnderlinePosition(font));
      if (p.flags & kPaintStrikeThru) bar(CTFontGetXHeight(font) / 2);
      CGContextSetTextMatrix(c, CGAffineTransformIdentity);
      CGContextSetTextPosition(c, 0, 0);
      CTLineDraw(line.get(), c);  // last: it may leave the context in any state
    });
  }
}

// --- text -----------------------------------------------------------------------------------

float Graphics::MeasureText(std::u16string_view text, const FontSpec& f) {
  if (text.empty()) return 0;
  std::lock_guard<std::mutex> hold(impl_->lock);
  @autoreleasepool {
    const Ref<CTLineRef> line = impl_->Line(text, f);
    return line ? static_cast<float>(CTLineGetTypographicBounds(line.get(), nullptr, nullptr, nullptr)) : 0;
  }
}

void Graphics::TextWidths(std::u16string_view text, const FontSpec& f, float* out) {
  std::fill(out, out + text.size(), 0.0f);
  if (text.empty()) return;
  std::lock_guard<std::mutex> hold(impl_->lock);
  @autoreleasepool {
    const Ref<CTLineRef> line = impl_->Line(text, f);
    if (!line) return;
    const Ref<CFStringRef> string(CFStringCreateWithCharacters(nullptr, reinterpret_cast<const UniChar*>(text.data()),
                                                               static_cast<CFIndex>(text.size())));
    CFArrayRef runs = CTLineGetGlyphRuns(line.get());
    std::vector<CGSize> advances;
    std::vector<CFIndex> indices;
    for (CFIndex r = 0; r < CFArrayGetCount(runs); ++r) {
      const auto run = static_cast<CTRunRef>(CFArrayGetValueAtIndex(runs, r));
      const CFIndex glyphs = CTRunGetGlyphCount(run);
      if (glyphs <= 0) continue;
      advances.resize(static_cast<std::size_t>(glyphs));
      indices.resize(static_cast<std::size_t>(glyphs));
      CTRunGetAdvances(run, CFRangeMake(0, 0), advances.data());  // 0, 0: the whole run
      CTRunGetStringIndices(run, CFRangeMake(0, 0), indices.data());
      for (std::size_t i = 0; i < advances.size(); ++i) {
        CFIndex at = indices[i];
        if (at < 0 || at >= static_cast<CFIndex>(text.size())) continue;
        // A glyph's advance belongs to the first unit of the character it is part of.
        if (string) at = CFStringGetRangeOfComposedCharactersAtIndex(string.get(), at).location;
        out[at] += static_cast<float>(advances[i].width);
      }
    }
  }
}

FontMetrics Graphics::Metrics(const FontSpec& f) {
  std::lock_guard<std::mutex> hold(impl_->lock);
  @autoreleasepool {
    FontMetrics out{};
    CTFontRef font = impl_->Font(f);
    if (font == nullptr) return out;
    const double scale = f.size / Impl::FontSize(f);
    out.ascent = static_cast<float>(-CTFontGetAscent(font) * scale);
    out.descent = static_cast<float>(CTFontGetDescent(font) * scale);
    out.top = out.ascent;
    out.bottom = out.descent;
    out.leading = static_cast<float>(CTFontGetLeading(font) * scale);
    return out;
  }
}

}  // namespace arun::fw
