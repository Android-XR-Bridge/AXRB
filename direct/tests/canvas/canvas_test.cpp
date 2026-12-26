// arun::fw::Graphics (vm/framework-host/src/render.h): what android.graphics
// draws, checked pixel by pixel. The expected values are those of the Windows
// implementation (render.cc); the tolerances leave room for the antialiasing
// and rounding of others.
//
//   canvas_test [--basic] [--one-lock] [--out <directory>] [--seeds <first> <count>] [test name...]
//   canvas_test [--one-lock] --late-free | --exit-busy
//
// --basic skips, and names, what the Linux renderer (render_linux.cc) leaves
// out. --one-lock leaves Graphics::parallel_images off (render.cc). --out
// writes a PNG of every canvas the tests drew into the directory. --seeds
// chooses the sequences of random-threads. --late-free and --exit-busy are
// tests of their own: a process without other users of the graphics, and one
// that ends while images are in work.

#include "image_turns.h"
#include "render.h"

#include "../../src/hle/bitmap_pixels.h"
#include "../../src/hle/color_filter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace arun::fw;

static Graphics* g;
static int failures = 0;
static std::string current;               // the running test
static std::filesystem::path out_folder;  // --out
static int pictures = 0;                  // written by the running test

#define CHECK(x) \
    do { \
        if (!(x)) ++failures, std::printf("FAILED %s, line %d: %s\n", current.c_str(), __LINE__, #x); \
    } while (0)
#define PIXEL(canvas, x, y, color, limit) check_pixel(__LINE__, canvas, x, y, color, limit)
#define NEAR(a, b, limit) check_near(__LINE__, #a, a, b, limit)

constexpr uint32_t kRed = 0xffff0000, kGreen = 0xff00ff00, kBlue = 0xff0000ff, kBlack = 0xff000000, kWhite = 0xffffffff;
constexpr int kFill = 1, kStroke = 1 | 1 << kPaintStyleShift, kFillAndStroke = 1 | 2 << kPaintStyleShift;
constexpr int kNoAntialias = 0;
constexpr int kRoundCap = 1 << kPaintCapShift, kSquareCap = 2 << kPaintCapShift;
constexpr int kRoundJoin = 1 << kPaintJoinShift, kBevelJoin = 2 << kPaintJoinShift;

static void check_near(int line, const char* what, double a, double b, double limit) {
    if (!(std::abs(a - b) <= limit)) ++failures, std::printf("FAILED %s, line %d: %s is %g, not %g\n", current.c_str(), line, what, a, b);
}

struct Canvas {
    NativeBitmap* b;
    DrawState s;
    int width, height;

    Canvas(int w, int h, uint32_t background = 0, bool alpha = true) : width(w), height(h) {
        std::string error;
        b = g->CreateBitmap(w, h, alpha, &error);
        if (background) g->EraseColor(b, background);
        s.clip[2] = w;
        s.clip[3] = h;
    }
    Canvas(const Canvas&) = delete;
    ~Canvas() {
        if (!out_folder.empty()) {
            const std::string error = g->WritePng(b, out_folder / (current + "-" + std::to_string(++pictures) + ".png"));
            if (!error.empty()) std::printf("%s: %s\n", current.c_str(), error.c_str());
        }
        g->Free(b);
    }
    uint32_t at(int x, int y) const {
        uint32_t pixel = 0;
        CHECK(g->GetPixels(b, x, y, 1, 1, &pixel, 1));
        return pixel;
    }
    void set(const std::vector<uint32_t>& pixels) { CHECK(g->SetPixels(b, 0, 0, width, height, pixels.data(), width)); }
    std::vector<uint32_t> stored() const {
        std::vector<uint32_t> pixels;
        CHECK(g->CopyPixels(b, &pixels));
        return pixels;
    }
    void clip(int l, int t, int r, int b_) {
        const int edges[4] = {l, t, r, b_};
        std::copy(edges, edges + 4, s.clip);
    }
    void matrix(float a, float b_, float c, float d, float dx, float dy) {
        const float m[6] = {a, b_, c, d, dx, dy};
        std::copy(m, m + 6, s.m);
    }
    void rect(float l, float t, float r, float b_, const PaintSpec& p, float rx = 0, float ry = 0) { g->DrawRect(b, s, l, t, r, b_, rx, ry, p); }
    void path(const std::vector<float>& ops, const PaintSpec& p, bool even_odd = false) { g->DrawPath(b, s, ops, even_odd, p); }
    void bitmap(const Canvas& from, std::vector<float> source, std::vector<float> target, int alpha = 255, bool filter = false) {
        g->DrawBitmap(b, s, from.b, source.data(), target.data(), alpha, filter);
    }
    void text(std::u16string_view t, float x, float y, const FontSpec& f, const PaintSpec& p) { g->DrawText(b, s, t, x, y, f, p); }
    // The summed coverage of a rectangle, in pixels.
    double ink(int l, int t, int r, int b_) const {
        const std::vector<uint32_t> pixels = stored();
        double sum = 0;
        for (int y = std::max(t, 0); y < std::min(b_, height); ++y)
            for (int x = std::max(l, 0); x < std::min(r, width); ++x) sum += pixels[static_cast<size_t>(y * width + x)] >> 24;
        return sum / 255;
    }
    double ink() const { return ink(0, 0, width, height); }
};

// Every channel within `limit`. A transparent pixel has no colour.
static void check_pixel(int line, const Canvas& c, int x, int y, uint32_t expected, int limit) {
    const uint32_t actual = c.at(x, y);
    int difference = std::abs(static_cast<int>(actual >> 24) - static_cast<int>(expected >> 24));
    if (expected >> 24 && actual >> 24)
        for (int shift = 0; shift < 24; shift += 8)
            difference = std::max(difference, std::abs(static_cast<int>(actual >> shift & 0xff) - static_cast<int>(expected >> shift & 0xff)));
    if (difference > limit)
        ++failures, std::printf("FAILED %s, line %d: pixel %d,%d is %08x, not %08x\n", current.c_str(), line, x, y, actual, expected);
}

static PaintSpec paint(uint32_t color, int flags = kFill, float stroke = 0, float miter = 4) {
    PaintSpec p;
    p.color = color;
    p.flags = flags;
    p.stroke_width = stroke;
    p.miter = miter;
    return p;
}

// A shader as android.graphics.Shader.gradientSpec packs it.
static std::vector<float> gradient(int tile, std::vector<float> geometry, std::vector<uint32_t> colors, std::vector<float> positions = {},
                                   std::vector<float> matrix = {1, 0, 0, 1, 0, 0}) {
    std::vector<float> spec = {geometry.size() == 4 ? 1.0f : 2.0f, static_cast<float>(tile), static_cast<float>(colors.size())};
    spec.insert(spec.end(), matrix.begin(), matrix.end());
    spec.insert(spec.end(), geometry.begin(), geometry.end());
    for (uint32_t c : colors) {
        float bits;
        std::memcpy(&bits, &c, 4);
        spec.push_back(bits);
    }
    positions.resize(colors.size(), positions.empty() ? -1.0f : 1.0f);
    spec.insert(spec.end(), positions.begin(), positions.end());
    return spec;
}
static PaintSpec shaded(const std::vector<float>& shader, uint32_t color = kBlack, int flags = kFill, float stroke = 0) {
    PaintSpec p = paint(color, flags, stroke);
    p.shader = shader;
    return p;
}

// --- bitmaps and pixels --------------------------------------------------------------

static void test_bitmaps() {
    std::string error;
    CHECK(!g->CreateBitmap(0, 4, true, &error) && !error.empty());
    CHECK(!g->CreateBitmap(4, 16385, true, &error));
    NativeBitmap* b = g->CreateBitmap(5, 3, true, &error);
    CHECK(b && g->Width(b) == 5 && g->Height(b) == 3 && g->HasAlpha(b));
    const int64_t handle = Graphics::Handle(b);
    CHECK(g->Validate(handle) == b && !g->Validate(handle + 8) && !g->Validate(0));
    CHECK(!g->Pinned(b));
    g->Pin(b);
    CHECK(g->Pinned(b));
    uint32_t pixel = 1;
    CHECK(g->GetPixels(b, 4, 2, 1, 1, &pixel, 1) && pixel == 0);

    // Every change makes a new generation, also a draw that the clip hides.
    uint64_t last = g->Generation(b);
    auto changed = [&] {
        const uint64_t now = g->Generation(b), before = last;
        last = now;
        return now > before;
    };
    DrawState s;
    CHECK(g->EraseColor(b, kRed) && changed());
    g->Clear(b, s, kBlue, true);
    CHECK(changed());
    g->DrawRect(b, s, 0, 0, 5, 3, 0, 0, paint(kBlue));
    CHECK(changed());
    CHECK(g->SetPixels(b, 0, 0, 1, 1, &pixel, 1) && changed());
    std::vector<uint32_t> pixels;
    CHECK(g->GetPixels(b, 1, 0, 1, 1, &pixel, 1) && pixel == kRed);
    CHECK(g->CopyPixels(b, &pixels) && g->CopyOpaque(b, &pixels) && !changed());
    CHECK(g->StorePixels(b, pixels.data(), 5) && changed());
    CHECK(g->Resize(b, 7, 9, 0x80ff0000, &error) && changed());
    CHECK(g->Width(b) == 7 && g->Height(b) == 9);
    CHECK(g->GetPixels(b, 6, 8, 1, 1, &pixel, 1) && pixel == 0x80ff0000);
    CHECK(!g->Resize(b, 0, 9, 0, &error) && !g->Resize(b, 16385, 9, 0, &error));
    s.clip[2] = s.clip[3] = 9;
    g->DrawRect(b, s, 6, 8, 7, 9, 0, 0, paint(kGreen, kNoAntialias));  // at the new size
    CHECK(g->GetPixels(b, 6, 8, 1, 1, &pixel, 1) && pixel == kGreen);
    g->Free(b);
    CHECK(!g->Validate(handle));
}

#ifdef _WIN32
// A bitmap with an unused column and row has the same pixels as others.
static void test_keep_even() {
    std::minstd_rand random(1);
    const auto up_to = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    std::string error;
    for (int round = 0; round < (out_folder.empty() ? 300 : 3); ++round) {
        int width = 1 + up_to(90), height = 1 + up_to(90);
        Canvas plain(width, height, 0, round % 2 != 0), even(width, height, 0, round % 2 != 0);
        const auto draw = [&](Canvas& c, unsigned seed) {
            random.seed(seed);
            for (int i = 0; i < 6; ++i) {
                PaintSpec p = paint(random() | (up_to(2) ? 0xff000000 : 0), up_to(2) ? kFill : kStroke);
                const auto x = [&] { return static_cast<float>(up_to(width * 12) - width) / 10; };
                const auto y = [&] { return static_cast<float>(up_to(height * 12) - height) / 10; };
                const float at[] = {x(), y(), x(), y()};
                c.s.m[1] = up_to(3) ? 0 : 0.2f;
                switch (up_to(5)) {
                    case 0: g->Clear(c.b, c.s, p.color, up_to(2) != 0); break;
                    case 1: g->DrawRect(c.b, c.s, at[0], at[1], at[2], at[3], 3, 3, p); break;
                    case 2: g->DrawOval(c.b, c.s, at[0], at[1], at[2], at[3], p); break;
                    case 3: g->DrawLine(c.b, c.s, at[0], at[1], at[2], at[3], p); break;
                    case 4: g->DrawText(c.b, c.s, u"Ag", at[0], at[1], {}, p); break;
                }
            }
        };
        const auto both = [&] {
            const unsigned seed = 1 + random();
            draw(plain, seed);
            draw(even, seed);
            CHECK(plain.stored() == even.stored());
        };
        if (up_to(4)) both();
        g->KeepEven(even.b);  // keeps what is drawn already
        both();
        width = 1 + up_to(90), height = 1 + up_to(90);
        for (Canvas* c : {&plain, &even}) {
            CHECK(g->Resize(c->b, width, height, 0x80402010, &error) && g->Width(c->b) == width && g->Height(c->b) == height);
            c->width = c->s.clip[2] = width, c->height = c->s.clip[3] = height;
        }
        both();
        both();
    }
}
#endif

static void test_pixels() {
    Canvas c(4, 2);
    // Premultiplied with rounding and back.
    c.set({0x80ff8040, 0x01ffffff, 0x00ffffff, 0xff123456, 0x40102030, 0x7f7f7f7f, 0xfe010203, 0x80808080});
    CHECK((c.stored() == std::vector<uint32_t>{0x80804020, 0x01010101, 0, 0xff123456, 0x4004080c, 0x7f3f3f3f, 0xfe010203, 0x80404040}));
    CHECK(c.at(0, 0) == 0x80ff8040 && c.at(1, 0) == 0x01ffffff && c.at(2, 0) == 0 && c.at(3, 0) == 0xff123456);
    CHECK(c.at(0, 1) == 0x40102030 && c.at(1, 1) == 0x7f7e7e7e && c.at(2, 1) == 0xfe010203 && c.at(3, 1) == 0x80808080);

    // Regions, strides, and what lies outside.
    uint32_t block[6] = {kRed, kGreen, 7, kBlue, kWhite, 7};
    CHECK(g->SetPixels(c.b, 1, 0, 2, 2, block, 3));
    CHECK(c.at(1, 0) == kRed && c.at(2, 0) == kGreen && c.at(1, 1) == kBlue && c.at(2, 1) == kWhite && c.at(3, 1) == 0x80808080);
    uint32_t read[6] = {9, 9, 9, 9, 9, 9};
    CHECK(g->GetPixels(c.b, 1, 0, 2, 2, read, 3));
    CHECK(read[0] == kRed && read[1] == kGreen && read[2] == 9 && read[3] == kBlue && read[4] == kWhite && read[5] == 9);
    CHECK(!g->GetPixels(c.b, 3, 0, 2, 1, read, 2) && !g->GetPixels(c.b, -1, 0, 1, 1, read, 1) && !g->SetPixels(c.b, 0, 2, 1, 1, read, 1));
    CHECK(g->GetPixels(c.b, 4, 2, 0, 0, read, 0));

    // StorePixels takes premultiplied pixels as they are.
    const uint32_t raw[8] = {0x80804020, 1, 2, 3, 0x11111111, 5, 6, 7};
    CHECK(g->StorePixels(c.b, raw, 4) && c.stored() == std::vector<uint32_t>(raw, raw + 8));
    std::vector<uint32_t> opaque;
    CHECK(g->CopyOpaque(c.b, &opaque) && opaque[0] == 0xff804020 && opaque[1] == 0xff000001);

    // A bitmap without alpha keeps its pixels opaque.
    Canvas o(2, 1, 0, false);
    CHECK(!g->HasAlpha(o.b) && o.at(0, 0) == kBlack);
    o.set({0x20ff0000, 0x00123456});
    CHECK(o.at(0, 0) == kRed && o.at(1, 0) == 0xff123456);
    CHECK(g->EraseColor(o.b, 0x00445566) && o.at(1, 0) == 0xff445566);
    CHECK(g->StorePixels(o.b, raw, 2) && o.stored()[0] == 0xff804020);
    g->SetHasAlpha(o.b, true);
    CHECK(g->HasAlpha(o.b) && g->EraseColor(o.b, 0x80ff0000) && o.at(0, 0) == 0x80ff0000);
    g->SetHasAlpha(o.b, false);
    CHECK(o.at(0, 0) == kRed);
}

// The bytes of a texture (GLUtils.pixels) by way of GetPixels, as android.opengl.GLUtils still makes
// them if it has to: what the pass over the rows of the canvas is compared with.
static std::vector<uint8_t> texture_by_pixels(const Canvas& c, int size, bool premultiplied) {
    std::vector<uint32_t> argb(static_cast<size_t>(c.width) * c.height);
    CHECK(g->GetPixels(c.b, 0, 0, c.width, c.height, argb.data(), c.width));
    const bool opaque = !g->HasAlpha(c.b) || !premultiplied;
    std::vector<uint8_t> out;
    for (const uint32_t p : argb) {
        const uint32_t a = p >> 24;
        uint32_t channels[3] = {p >> 16 & 255, p >> 8 & 255, p & 255};
        if (size == 1) {
            out.push_back(static_cast<uint8_t>(a));
            continue;
        }
        if (size == 2) {
            const auto word = static_cast<uint16_t>(channels[0] >> 3 << 11 | channels[1] >> 2 << 5 | channels[2] >> 3);
            const auto* bytes = reinterpret_cast<const uint8_t*>(&word);
            out.insert(out.end(), bytes, bytes + 2);
            continue;
        }
        for (uint32_t& v : channels) {
            if (!opaque && a != 255) v = (v * a + 127) / 255;
            out.push_back(static_cast<uint8_t>(v));
        }
        if (size == 4) out.push_back(static_cast<uint8_t>(a));
    }
    return out;
}
static std::vector<uint8_t> rgba_by_pixels(const Canvas& c) {
    std::vector<uint8_t> out;
    for (const uint32_t p : c.stored())
        for (const int shift : {16, 8, 0, 24}) out.push_back(static_cast<uint8_t>(p >> shift));
    return out;
}

// Reads the canvas in every format, and writes pixels to it, in one pass and
// the old way: the same bytes, and none beside them. `shift`: how far the memory
// is from an aligned address.
static void one_pass(const Canvas& c, const std::vector<uint32_t>& to_write, size_t shift) {
    using namespace axrb::hle;
    const size_t count = static_cast<size_t>(c.width) * c.height;
    const uint64_t generation = g->Generation(c.b);
    auto read = [&](int size, Colours colours) {
        std::vector<uint8_t> memory(shift + count * bytes_of(size) + 8, 0xa5);
        CHECK(g->ForEachRow(c.b, c.width, c.height, false, [&](int y, uint32_t* row, bool has_alpha) {
            read_row(row, c.width, has_alpha, colours, memory.data() + shift + static_cast<size_t>(y) * c.width * bytes_of(size), size);
        }));
        CHECK(std::all_of(memory.begin(), memory.begin() + shift, [](uint8_t v) { return v == 0xa5; }));
        CHECK(std::all_of(memory.end() - 8, memory.end(), [](uint8_t v) { return v == 0xa5; }));
        return std::vector<uint8_t>(memory.begin() + shift, memory.end() - 8);
    };
    for (const bool premultiplied : {true, false}) {
        const Colours colours = premultiplied ? Colours::kPremultiplied : Colours::kStraight;
        CHECK(read(4, colours) == texture_by_pixels(c, 4, premultiplied));
        CHECK(read(3, colours) == texture_by_pixels(c, 3, premultiplied));
    }
    CHECK(read(2, Colours::kStraight) == texture_by_pixels(c, 2, true));
    CHECK(read(1, Colours::kStored) == texture_by_pixels(c, 1, true));
    CHECK(read(4, Colours::kStored) == rgba_by_pixels(c));
    auto halves = [](const std::vector<uint8_t>& values, size_t from) {
        std::vector<uint8_t> out(from);
        for (size_t i = from; i < values.size(); ++i) {
            const uint16_t half = half_of(values[i]);
            out.push_back(static_cast<uint8_t>(half));
            out.push_back(static_cast<uint8_t>(half >> 8));
        }
        return out;
    };
    CHECK(read(8, Colours::kStored) == halves(rgba_by_pixels(c), 0));
    CHECK(g->Generation(c.b) == generation);

    // `to_write` once as R, G, B, A bytes in one pass, then as the words that StorePixels takes.
    std::vector<uint8_t> bytes(shift);
    std::vector<uint32_t> words;
    for (const uint32_t p : to_write) {
        for (const int s : {0, 8, 16, 24}) bytes.push_back(static_cast<uint8_t>(p >> s));
        words.push_back((p & 0xff00ff00) | (p & 0xff) << 16 | (p >> 16 & 0xff));
    }
    CHECK(g->ForEachRow(c.b, c.width, c.height, true, [&](int y, uint32_t* row, bool has_alpha) {
        write_row(bytes.data() + shift + static_cast<size_t>(y) * c.width * 4, c.width, has_alpha, row);
    }));
    CHECK(g->Generation(c.b) > generation);
    // The words of the canvas itself: CopyPixels would hide a wrong alpha in a bitmap without alpha,
    // which shows as soon as the bitmap gets one.
    auto words_of_canvas = [&] {
        std::vector<uint32_t> all;
        CHECK(g->ForEachRow(c.b, c.width, c.height, false, [&](int, uint32_t* row, bool) { all.insert(all.end(), row, row + c.width); }));
        return all;
    };
    const std::vector<uint32_t> written = words_of_canvas();
    CHECK(g->StorePixels(c.b, words.data(), c.width) && words_of_canvas() == written);
    std::vector<uint8_t> memory = halves(bytes, shift);
    // Reading and writing back changes nothing.
    bytes = read(4, Colours::kStored);
    CHECK(g->ForEachRow(c.b, c.width, c.height, true, [&](int y, uint32_t* row, bool has_alpha) {
        write_row(bytes.data() + static_cast<size_t>(y) * c.width * 4, c.width, has_alpha, row);
    }));
    CHECK(words_of_canvas() == written);

    // The bytes of the other configs: ALPHA_8, RGB_565, RGBA_F16 and RGBA_1010102.
    const bool alpha = g->HasAlpha(c.b);
    const uint32_t opaque = alpha ? 0 : 0xff000000u;
    auto write = [&](const std::vector<uint8_t>& from, int size) {
        CHECK(g->ForEachRow(c.b, c.width, c.height, true, [&](int y, uint32_t* row, bool has_alpha) {
            write_row(from.data() + shift + static_cast<size_t>(y) * c.width * bytes_of(size), c.width, has_alpha, row, size);
        }));
        return words_of_canvas();
    };
    CHECK(g->ForEachRow(c.b, c.width, c.height, true, [&](int, uint32_t* row, bool) { std::fill_n(row, c.width, 0x01020304u); }));
    CHECK(write(memory, 8) == written);
    auto words_1010102 = [&](const std::vector<uint8_t>& rgba, size_t from) {
        std::vector<uint8_t> out(from);
        for (size_t i = from; i < rgba.size(); i += 4) {
            const uint32_t word = static_cast<uint32_t>(std::lround(rgba[i] * 1023 / 255.0) | std::lround(rgba[i + 1] * 1023 / 255.0) << 10) |
                                  static_cast<uint32_t>(std::lround(rgba[i + 2] * 1023 / 255.0)) << 20 | static_cast<uint32_t>(std::lround(rgba[i + 3] / 85.0)) << 30;
            for (const int s : {0, 8, 16, 24}) out.push_back(static_cast<uint8_t>(word >> s));
        }
        return out;
    };
    CHECK(read(kFormat1010102, Colours::kStored) == words_1010102(rgba_by_pixels(c), 0));
    memory = words_1010102(bytes, 0);
    memory.insert(memory.begin(), shift, 0);
    const std::vector<uint32_t> tens = write(memory, kFormat1010102);
    for (size_t i = 0; i < count; ++i)
        CHECK((tens[i] & 0x00ffffff) == (written[i] & 0x00ffffff) && tens[i] >> 24 == ((std::lround((written[i] >> 24) / 85.0) * 85) | opaque >> 24));
    memory.assign(shift, 0);
    std::vector<uint32_t> colours;
    for (const uint32_t p : to_write) {
        const uint32_t r = p >> 11 & 31, green = p >> 5 & 63, b = p & 31;
        memory.push_back(static_cast<uint8_t>(p));
        memory.push_back(static_cast<uint8_t>(p >> 8));
        colours.push_back(0xff000000u | r * 255 / 31 << 16 | green * 255 / 63 << 8 | b * 255 / 31);
    }
    const std::vector<uint32_t> before = words_of_canvas(), after = write(memory, 2);
    const std::vector<uint8_t> packed = read(2, Colours::kStored);
    CHECK(std::equal(packed.begin(), packed.end(), memory.begin() + shift));
    for (size_t i = 0; i < count; ++i) {
        const bool kept = (after[i] & 0x00ffffff) == (before[i] & 0x00ffffff);
        bool close = after[i] >> 24 == 255;
        for (const int s : {0, 8, 16}) close &= std::abs(static_cast<int>(after[i] >> s & 255) - static_cast<int>(colours[i] >> s & 255)) <= (kept ? 8 : 1);
        CHECK(close);
    }
    memory.assign(shift, 0);
    for (const uint32_t p : to_write) memory.push_back(static_cast<uint8_t>(p >> 9));
    const std::vector<uint32_t> alphas = write(memory, 1);
    for (size_t i = 0; i < count; ++i) CHECK(alphas[i] == (static_cast<uint32_t>(memory[shift + i]) << 24 | opaque));
}

// 16-bit floats against a plain calculation.
static void test_half_floats() {
    using namespace axrb::hle;
    auto value = [](uint32_t half) {
        const int exponent = half >> 10 & 31;
        const double v = std::ldexp((half & 1023) + (exponent ? 1024 : 0), (exponent ? exponent : 1) - 25);
        return half & 0x8000 ? -v : v;
    };
    for (uint32_t v = 0; v < 256; ++v) {
        const uint32_t half = half_of(v);
        const double error = std::abs(value(half) - v / 255.0);
        CHECK(error <= std::abs(value(half + 1) - v / 255.0) && (!half || error <= std::abs(value(half - 1) - v / 255.0)));
        CHECK(byte_of(half) == v);
    }
    for (uint32_t half = 0; half < 0x10000; ++half) {
        const bool number = (half & 0x7fff) <= 0x7c00;
        CHECK(byte_of(half) == (number ? static_cast<int>(std::clamp(value(half), 0.0, 1.0) * 255 + 0.5) : 0));
    }
}

static void test_one_pass() {
    // Every colour with every alpha in each channel: as they come, also colours above their alpha,
    // which only native code can store, and only those that a premultiplied pixel may have.
    std::vector<uint32_t> all;
    for (uint32_t a = 0; a < 256; ++a)
        for (uint32_t v = 0; v < 256; ++v) all.push_back(a << 24 | v << 16 | ((v * 7 + 13) & 255) << 8 | (255 - v));
    for (const bool valid : {false, true}) {
        if (valid)
            for (uint32_t& p : all) p = axrb::hle::at_most_alpha(p);
        for (const bool alpha : {true, false}) {
            Canvas c(256, 256);
            CHECK(g->StorePixels(c.b, all.data(), 256));
            g->SetHasAlpha(c.b, alpha);
            one_pass(c, all, 0);
        }
    }

    uint32_t state = 1;
    auto random = [&](uint32_t below) {
        state = state * 1664525 + 1013904223;
        return static_cast<uint32_t>(static_cast<uint64_t>(state) * below >> 32);
    };
    const int edges[] = {1, 2, 3, 255, 256, 257, 511, 512, 513, 700};
    for (int i = 0; i < 400; ++i) {
        const int width = i % 2 ? edges[random(10)] : 1 + static_cast<int>(random(300));
        const int height = i % 5 ? 1 + static_cast<int>(random(12)) : edges[random(10)];
        Canvas c(width, height, 0, random(4) != 0);
        // Opaque, premultiplied, anything, and opaque but for a few.
        const uint32_t kind = random(4);
        std::vector<uint32_t> pixels(static_cast<size_t>(width) * height), others(pixels.size());
        for (uint32_t& p : pixels) {
            p = random(~0u);
            if (kind == 0 || (kind == 3 && random(200))) p |= 0xff000000u;
            if (kind != 2) p = axrb::hle::at_most_alpha(p);
        }
        for (uint32_t& p : others) p = random(~0u);
        CHECK(g->StorePixels(c.b, pixels.data(), width));
        // What drawing leaves, still in its batch when it is read.
        if (random(2)) c.rect(random(20) * 0.3f, 0.4f, width * 0.7f, height * 0.8f, paint(random(~0u)), 3, 3);
        if (random(8) == 0) g->SetHasAlpha(c.b, !g->HasAlpha(c.b));
        one_pass(c, others, random(16));
    }

    // Not a bitmap of that size, or none any more: `use` is not called.
    std::string error;
    NativeBitmap* b = g->CreateBitmap(4, 3, true, &error);
    int calls = 0;
    auto count = [&](int, uint32_t*, bool) { ++calls; };
    CHECK(!g->ForEachRow(b, 3, 3, false, count) && !g->ForEachRow(b, 4, 4, true, count) && !calls);
    CHECK(g->ForEachRow(b, 4, 3, false, count) && calls == 3);
    g->Free(b);
    CHECK(!g->ForEachRow(b, 4, 3, false, count) && !g->ForEachRow(nullptr, 4, 3, true, count) && calls == 3);

    // A pass sees a bitmap that another thread draws to as it is between two draws.
    Canvas c(300, 200, kRed);
    std::thread other([&] {
        for (int i = 0; i < 300; ++i) g->EraseColor(c.b, i % 2 ? kRed : 0x80004000);
    });
    int mixed = 0;
    for (int i = 0; i < 300; ++i) {
        uint32_t first = 0;
        CHECK(g->ForEachRow(c.b, 300, 200, false, [&](int y, uint32_t* row, bool) {
            if (y == 0) first = row[0];
            mixed += std::any_of(row, row + 300, [&](uint32_t p) { return p != first; });
        }));
    }
    other.join();
    CHECK(mixed == 0);
}

static void test_clear() {
    Canvas c(6, 4, kGreen);
    c.clip(1, 1, 5, 3);
    c.matrix(3, 0, 0, 3, 50, 50);  // does not matter
    g->Clear(c.b, c.s, 0x80ff0000, false);
    PIXEL(c, 1, 1, 0xff807f00, 2);
    PIXEL(c, 4, 2, 0xff807f00, 2);
    CHECK(c.at(0, 1) == kGreen && c.at(5, 2) == kGreen && c.at(1, 0) == kGreen && c.at(4, 3) == kGreen);
    g->Clear(c.b, c.s, 0x80ff0000, true);
    PIXEL(c, 1, 1, 0x80ff0000, 1);
    CHECK(c.at(0, 0) == kGreen);
    c.s.alpha = 0.5f;
    g->Clear(c.b, c.s, kBlue, true);
    PIXEL(c, 2, 2, 0x800000ff, 1);
    c.s.alpha = 0;
    g->Clear(c.b, c.s, kBlue, false);  // nothing
    PIXEL(c, 2, 2, 0x800000ff, 1);
    g->Clear(c.b, c.s, kBlue, true);
    CHECK(c.at(2, 2) == 0);
    c.s.alpha = 1;
    c.clip(-5, -5, 100, 100);  // larger than the bitmap
    g->Clear(c.b, c.s, kRed, false);
    CHECK(c.at(0, 0) == kRed && c.at(5, 3) == kRed);
}

// --- rectangles, matrices, clips ----------------------------------------------------------

static void test_rects() {
    Canvas c(20, 10);
    c.rect(2, 3, 8, 7, paint(kRed));
    CHECK(c.at(2, 3) == kRed && c.at(7, 6) == kRed);
    CHECK(c.at(1, 3) == 0 && c.at(8, 6) == 0 && c.at(2, 2) == 0 && c.at(7, 7) == 0);
    c.rect(16, 7, 12, 3, paint(kBlue));  // the edges may be swapped
    CHECK(c.at(12, 3) == kBlue && c.at(15, 6) == kBlue && c.at(16, 6) == 0);
    c.rect(2, 3, 8, 7, paint(0x800000ff));
    PIXEL(c, 4, 4, 0xff7f0080, 2);
    c.s.alpha = 0.5f;
    c.rect(0, 0, 2, 2, paint(0x80ff0000));
    PIXEL(c, 0, 0, 0x40ff0000, 3);
    c.s.alpha = 0;
    c.rect(0, 0, 20, 10, paint(kWhite));
    CHECK(c.at(19, 9) == 0);

    // Antialiased edges cover a part of their pixel.
    Canvas e(12, 4);
    e.rect(2.25f, 1, 6.5f, 2.75f, paint(kRed));
    PIXEL(e, 2, 1, 0xbfff0000, 12);
    PIXEL(e, 6, 1, 0x80ff0000, 12);
    PIXEL(e, 4, 1, kRed, 1);
    PIXEL(e, 4, 2, 0xbfff0000, 12);
    CHECK(e.at(1, 1) == 0 && e.at(7, 1) == 0 && e.at(4, 3) == 0);

    // Without antialiasing, the pixels whose centre is inside.
    Canvas a(12, 4);
    a.rect(2.25f, 0.6f, 6.75f, 2.4f, paint(kRed, kNoAntialias));
    for (int x = 0; x < 12; ++x) CHECK(a.at(x, 1) == (x >= 2 && x <= 6 ? kRed : 0));
    CHECK(a.at(4, 0) == 0 && a.at(4, 2) == 0);
    a.rect(2.5f, 3, 6.5f, 4, paint(kBlue, kNoAntialias));
    for (int x = 0; x < 12; ++x) CHECK(a.at(x, 3) == (x >= 2 && x <= 5 ? kBlue : 0));

    // Nothing to draw, or not a number.
    Canvas n(4, 4);
    n.rect(1, 1, 1, 3, paint(kRed));
    n.rect(std::numeric_limits<float>::quiet_NaN(), 0, 4, 4, paint(kRed));
    n.rect(0, 0, std::numeric_limits<float>::infinity(), 4, paint(kRed));
    n.matrix(0, 0, 0, 1, 0, 0);
    n.rect(0, 0, 4, 4, paint(kRed));
    n.matrix(std::numeric_limits<float>::quiet_NaN(), 0, 0, 1, 0, 0);
    n.rect(0, 0, 4, 4, paint(kRed));
    CHECK(n.ink() == 0);
    n.matrix(1, 0, 0, 1, 0, 0);
    n.rect(-1e7f, -1e7f, 1e7f, 1e7f, paint(kRed));
    CHECK(n.at(0, 0) == kRed && n.at(3, 3) == kRed);
}

static void test_clip() {
    Canvas c(10, 10);
    c.clip(2, 3, 6, 5);
    c.matrix(2, 0, 0, 2, -4, -4);  // the clip stays in pixels
    c.rect(0, 0, 20, 20, paint(kRed));
    for (int y = 0; y < 10; ++y)
        for (int x = 0; x < 10; ++x) CHECK(c.at(x, y) == (x >= 2 && x < 6 && y >= 3 && y < 5 ? kRed : 0));
    c.matrix(1, 0, 0, 1, 0, 0);
    c.clip(8, 8, 8, 10);
    c.rect(0, 0, 10, 10, paint(kBlue));
    c.clip(9, 9, 8, 8);
    c.rect(0, 0, 10, 10, paint(kBlue));
    CHECK(c.at(8, 8) == 0 && c.at(9, 9) == 0);
    c.clip(-100, 8, 100, 100);
    c.rect(0, 0, 10, 10, paint(kBlue));
    CHECK(c.at(0, 8) == kBlue && c.at(9, 9) == kBlue && c.at(0, 7) == 0);
}

static void test_scale() {
    Canvas c(20, 20);
    c.matrix(2, 0, 0, 3, 4, 1);  // scale, then translate
    c.rect(1, 2, 3, 4, paint(kRed));
    CHECK(c.at(6, 7) == kRed && c.at(9, 12) == kRed);
    CHECK(c.at(5, 7) == 0 && c.at(10, 12) == 0 && c.at(6, 6) == 0 && c.at(9, 13) == 0);
    c.matrix(-1, 0, 0, 1, 20, 0);  // mirrored
    c.rect(1, 1, 3, 3, paint(kBlue));
    CHECK(c.at(17, 1) == kBlue && c.at(18, 2) == kBlue && c.at(19, 1) == 0 && c.at(16, 2) == 0);
}

static void test_rotation() {
    Canvas c(20, 20);
    // x' = 15 - y, y' = 3 + x: a quarter turn clockwise.
    c.matrix(0, 1, -1, 0, 15, 3);
    c.rect(1, 2, 6, 4, paint(kRed));
    PIXEL(c, 11, 4, kRed, 1);
    PIXEL(c, 12, 8, kRed, 1);
    CHECK(c.at(10, 5) == 0 && c.at(13, 5) == 0 && c.at(11, 3) == 0 && c.at(11, 9) == 0);
    NEAR(c.ink(), 10, 0.1);
    c.rect(1, 6, 3, 8, paint(kBlue, kNoAntialias));
    CHECK(c.at(7, 4) == kBlue && c.at(8, 5) == kBlue && c.at(9, 5) == 0 && c.at(7, 6) == 0);

    Canvas d(40, 40);
    const float r = std::numbers::sqrt2_v<float> / 2;
    d.matrix(r, r, -r, r, 20, 5);  // an eighth turn about 20,5
    d.rect(0, 0, 20, 20, paint(kGreen));
    PIXEL(d, 20, 19, kGreen, 1);  // the middle
    PIXEL(d, 20, 7, kGreen, 1);
    PIXEL(d, 7, 19, kGreen, 1);
    PIXEL(d, 32, 19, kGreen, 1);
    CHECK(d.at(8, 8) == 0 && d.at(32, 8) == 0 && d.at(8, 32) == 0);
    NEAR(d.ink(), 400, 4);

    Canvas k(30, 20);
    k.matrix(1, 0, 0.5f, 1, 2, 0);  // x' = x + y / 2 + 2: skewed to the right further down
    k.rect(0, 0, 10, 20, paint(kGreen));
    PIXEL(k, 4, 1, kGreen, 1);
    PIXEL(k, 20, 18, kGreen, 1);
    CHECK(k.at(16, 1) == 0 && k.at(6, 18) == 0);
}

static void test_round_rects() {
    Canvas c(40, 24);
    c.rect(4, 2, 36, 22, paint(kGreen), 8, 8);
    CHECK(c.at(4, 2) == 0 && c.at(35, 2) == 0 && c.at(4, 21) == 0 && c.at(35, 21) == 0);
    PIXEL(c, 20, 2, kGreen, 1);
    PIXEL(c, 4, 12, kGreen, 1);
    PIXEL(c, 35, 12, kGreen, 1);
    PIXEL(c, 7, 5, kGreen, 1);
    NEAR(c.ink(), 32 * 20 - (4 - std::numbers::pi) * 64, 6);
    Canvas large(40, 24);  // the radii end at half the size
    large.rect(4, 2, 36, 22, paint(kGreen), 100, 100);
    NEAR(large.ink(), std::numbers::pi * 16 * 10, 6);
    Canvas square(40, 24);  // no corner without both radii
    square.rect(4, 2, 36, 22, paint(kGreen), 8, 0);
    CHECK(square.at(4, 2) == kGreen && square.at(35, 21) == kGreen);
}

// --- shapes ------------------------------------------------------------------------------

static void test_strokes() {
    Canvas c(30, 30);
    c.rect(5, 5, 25, 25, paint(kRed, kStroke, 4));
    CHECK(c.at(3, 3) == kRed && c.at(26, 26) == kRed && c.at(6, 15) == kRed);  // centred on the edge, with corners
    CHECK(c.at(2, 15) == 0 && c.at(7, 15) == 0 && c.at(27, 15) == 0 && c.at(15, 15) == 0);
    NEAR(c.ink(), 24 * 24 - 16 * 16, 0.5);

    Canvas join(30, 30);
    join.rect(5, 5, 25, 25, paint(kRed, kStroke | kBevelJoin, 4));
    NEAR(join.ink(), 24 * 24 - 16 * 16 - 4 * 2, 1);
    Canvas round(30, 30);
    round.rect(5, 5, 25, 25, paint(kRed, kStroke | kRoundJoin, 4));
    NEAR(round.ink(), 24 * 24 - 16 * 16 - (4 - std::numbers::pi) * 4, 2);

    // Fill and stroke are two draws: where they overlap, both show.
    Canvas both(30, 30);
    both.rect(5, 5, 25, 25, paint(0x80ff0000, kFillAndStroke, 4));
    PIXEL(both, 15, 15, 0x80ff0000, 2);
    PIXEL(both, 3, 15, 0x80ff0000, 2);
    PIXEL(both, 5, 15, 0xc0ff0000, 3);

    // The width follows the matrix; no width is a width of one.
    Canvas scaled(30, 30);
    scaled.matrix(3, 0, 0, 2, 0, 0);
    scaled.rect(3, 3, 7, 12, paint(kRed, kStroke, 2));
    CHECK(scaled.at(6, 12) == kRed && scaled.at(11, 12) == kRed && scaled.at(5, 12) == 0 && scaled.at(12, 12) == 0);
    CHECK(scaled.at(15, 4) == kRed && scaled.at(15, 7) == kRed && scaled.at(15, 3) == 0 && scaled.at(15, 8) == 0);
    Canvas hairline(20, 10);
    g->DrawLine(hairline.b, hairline.s, 2, 4.5f, 18, 4.5f, paint(kBlack, kStroke));
    PIXEL(hairline, 10, 4, kBlack, 1);
    CHECK(hairline.at(10, 3) == 0 && hairline.at(10, 5) == 0 && hairline.at(1, 4) == 0 && hairline.at(18, 4) == 0);
    hairline.matrix(2, 0, 0, 2, 0, 0);
    g->DrawLine(hairline.b, hairline.s, 1, 4, 9, 4, paint(kRed, kStroke));
    PIXEL(hairline, 10, 7, kRed, 1);
    PIXEL(hairline, 10, 8, kRed, 1);
    CHECK(hairline.at(10, 6) == 0 && hairline.at(10, 9) == 0);
}

static void test_lines() {
    const struct {
        int cap;
        double extra;  // coverage past the ends
        double dot;    // of a line without length
    } caps[] = {{0, 0, 0}, {kRoundCap, std::numbers::pi * 9, std::numbers::pi * 9}, {kSquareCap, 36, 36}};
    for (const auto& [cap, extra, dot] : caps) {
        Canvas c(40, 20);
        g->DrawLine(c.b, c.s, 10, 10, 30, 10, paint(kBlue, kStroke | cap, 6));
        NEAR(c.ink(), 20 * 6 + extra, 1);
        CHECK(c.at(20, 7) == kBlue && c.at(20, 12) == kBlue && c.at(20, 6) == 0 && c.at(20, 13) == 0);
        CHECK((c.at(8, 10) != 0) == (cap != 0) && c.at(6, 10) == 0 && c.at(33, 10) == 0);
        CHECK((c.at(7, 7) == kBlue) == (cap == kSquareCap));
        Canvas d(20, 20);
        g->DrawLine(d.b, d.s, 10, 10, 10, 10, paint(kBlue, kStroke | cap, 6));
        NEAR(d.ink(), dot, 1);
    }
    Canvas c(30, 30);
    g->DrawLine(c.b, c.s, 5, 5, 25, 25, paint(kBlue, kStroke, 4));
    NEAR(c.ink(), std::sqrt(800.0) * 4, 2);
    PIXEL(c, 15, 15, kBlue, 1);
    CHECK(c.at(20, 10) == 0 && c.at(10, 20) == 0);
    Canvas jagged(30, 30);  // not antialiased: full pixels only
    g->DrawLine(jagged.b, jagged.s, 5, 5, 25, 20, paint(kBlue, 1 << kPaintStyleShift, 3));
    for (uint32_t p : jagged.stored()) CHECK(p == 0 || p == kBlue);
    NEAR(jagged.ink(), 25 * 3, 8);
}

static void test_ovals() {
    Canvas c(40, 30);
    g->DrawOval(c.b, c.s, 5, 5, 35, 25, paint(kRed));
    NEAR(c.ink(), std::numbers::pi * 15 * 10, 5);
    PIXEL(c, 20, 5, kRed, 40);
    PIXEL(c, 6, 14, kRed, 40);
    PIXEL(c, 20, 15, kRed, 0);
    CHECK(c.at(7, 7) == 0 && c.at(32, 22) == 0 && c.at(4, 15) == 0);
    Canvas ring(40, 30);
    g->DrawOval(ring.b, ring.s, 5, 5, 35, 25, paint(kRed, kStroke, 4));
    PIXEL(ring, 4, 15, kRed, 1);
    PIXEL(ring, 20, 5, kRed, 1);
    CHECK(ring.at(20, 15) == 0 && ring.at(8, 15) == 0 && ring.at(2, 15) == 0);
    Canvas jagged(40, 30);
    g->DrawOval(jagged.b, jagged.s, 5, 5, 35, 25, paint(kRed, kNoAntialias));
    for (uint32_t p : jagged.stored()) CHECK(p == 0 || p == kRed);
    NEAR(jagged.ink(), std::numbers::pi * 15 * 10, 16);
}

static void test_arcs() {
    // Angles run clockwise from three o'clock.
    Canvas pie(40, 40);
    g->DrawArc(pie.b, pie.s, 0, 0, 40, 40, 0, 90, true, paint(kRed));
    PIXEL(pie, 25, 25, kRed, 1);
    PIXEL(pie, 22, 36, kRed, 1);
    CHECK(pie.at(15, 25) == 0 && pie.at(25, 15) == 0 && pie.at(15, 15) == 0 && pie.at(37, 37) == 0);
    NEAR(pie.ink(), std::numbers::pi * 100, 4);
    Canvas back(40, 40);
    g->DrawArc(back.b, back.s, 0, 0, 40, 40, 0, -90, true, paint(kRed));
    PIXEL(back, 25, 15, kRed, 1);
    CHECK(back.at(25, 25) == 0 && back.at(15, 15) == 0);
    Canvas large(40, 40);
    g->DrawArc(large.b, large.s, 0, 0, 40, 40, 45, 270, true, paint(kRed));
    PIXEL(large, 5, 20, kRed, 1);
    PIXEL(large, 20, 30, kRed, 1);
    CHECK(large.at(35, 20) == 0);
    NEAR(large.ink(), std::numbers::pi * 300, 10);
    Canvas chord(40, 40);  // without the centre: closed by a straight line for the fill
    g->DrawArc(chord.b, chord.s, 0, 0, 40, 40, 0, 90, false, paint(kRed));
    PIXEL(chord, 32, 32, kRed, 1);
    CHECK(chord.at(24, 24) == 0);
    NEAR(chord.ink(), std::numbers::pi * 100 - 200, 4);
    Canvas curve(40, 40);  // and open for the stroke
    g->DrawArc(curve.b, curve.s, 5, 5, 35, 35, 180, 90, false, paint(kRed, kStroke, 4));
    NEAR(curve.ink(), std::numbers::pi / 2 * 15 * 4, 2);
    PIXEL(curve, 9, 9, kRed, 40);
    CHECK(curve.at(13, 13) == 0 && curve.at(30, 30) == 0);
    Canvas slice(40, 40);  // with the centre, both straight edges are stroked
    g->DrawArc(slice.b, slice.s, 5, 5, 35, 35, 180, 90, true, paint(kRed, kStroke, 4));
    PIXEL(slice, 12, 20, kRed, 1);
    PIXEL(slice, 20, 12, kRed, 1);
    Canvas full(40, 40);
    g->DrawArc(full.b, full.s, 5, 5, 35, 35, 30, 360, false, paint(kRed));
    NEAR(full.ink(), std::numbers::pi * 225, 8);
    g->DrawArc(full.b, full.s, 5, 5, 35, 35, 30, -400, true, paint(kBlue));
    NEAR(full.ink(), std::numbers::pi * 225, 16);  // the soft edges twice
    PIXEL(full, 20, 30, kBlue, 1);
    Canvas none(40, 40);
    g->DrawArc(none.b, none.s, 5, 5, 35, 35, 30, 0, true, paint(kRed, kFillAndStroke, 3));
    CHECK(none.ink() == 0);
}

static void test_paths() {
    // Two squares, one in the other, in the same direction.
    const std::vector<float> squares = {0, 2, 2, 1, 28, 2, 1, 28, 28, 1, 2, 28, 4, 0, 10, 10, 1, 20, 10, 1, 20, 20, 1, 10, 20, 4};
    Canvas odd(30, 30), nonzero(30, 30);
    odd.path(squares, paint(kRed), true);
    nonzero.path(squares, paint(kRed));
    CHECK(odd.at(5, 5) == kRed && odd.at(15, 15) == 0 && odd.at(20, 20) == kRed);
    CHECK(nonzero.at(5, 5) == kRed && nonzero.at(15, 15) == kRed && nonzero.at(1, 5) == 0);

    Canvas curves(40, 20);
    curves.path({0, 2, 18, 2, 10, -14, 18, 18, 4}, paint(kGreen));       // apex 10, 2
    curves.path({0, 22, 18, 3, 22, 2, 38, 2, 38, 18, 4}, paint(kBlue));  // apex 30, 6
    PIXEL(curves, 10, 3, kGreen, 60);
    CHECK(curves.at(10, 1) == 0 && curves.at(2, 5) == 0 && curves.at(17, 5) == 0);
    PIXEL(curves, 30, 7, kBlue, 1);
    CHECK(curves.at(30, 4) == 0 && curves.at(23, 4) == 0);
    NEAR(curves.ink(0, 0, 20, 20), 16.0 * 32 / 3, 6);
    NEAR(curves.ink(20, 0, 40, 20), 153.6, 6);

    // An open figure is closed for the fill, not for the stroke.
    Canvas open(30, 30);
    open.path({0, 5, 5, 1, 25, 5, 1, 25, 25}, paint(kRed));
    PIXEL(open, 20, 10, kRed, 1);
    CHECK(open.at(10, 20) == 0);
    Canvas outline(30, 30);
    outline.path({0, 5, 5, 1, 25, 5, 1, 25, 25}, paint(kRed, kStroke, 2));
    CHECK(outline.at(15, 5) == kRed && outline.at(25, 15) == kRed && outline.at(15, 15) == 0);
    outline.path({0, 5, 5, 1, 25, 5, 1, 25, 25, 4}, paint(kRed, kStroke, 2));
    PIXEL(outline, 15, 15, kRed, 1);

    // What is not a path draws nothing; a move alone neither.
    Canvas bad(20, 20);
    bad.path({0, 0, 0, 1, 20, 0, 1, 20, 20, 1, 5}, paint(kRed));
    bad.path({0, 0, 0, 1, 20, 0, 1, 20, 20, 9}, paint(kRed));
    bad.path({0, 0, 0, 1, std::numeric_limits<float>::quiet_NaN(), 0, 1, 20, 20}, paint(kRed));
    bad.path({}, paint(kRed));
    bad.path({0, 5, 5, 4}, paint(kRed, kFillAndStroke, 4));
    CHECK(bad.ink() == 0);
}

static void test_miters() {
    const std::vector<float> corner = {0, 10, 30, 1, 10, 10, 1, 30, 10};  // a right angle: its miter is 1.41 widths long
    auto pointed = [&](int flags, float limit) {
        Canvas c(40, 40);
        c.path(corner, paint(kBlack, flags, 8, limit));
        CHECK(c.at(10, 20) == kBlack && c.at(20, 10) == kBlack);
        return c.at(6, 6) == kBlack;
    };
    CHECK(pointed(kStroke, 4) && pointed(kStroke, 1.5f));
    CHECK(!pointed(kStroke, 1.3f) && !pointed(kStroke, 0));
    CHECK(!pointed(kStroke | kRoundJoin, 4) && !pointed(kStroke | kBevelJoin, 4));
}

// --- gradients ----------------------------------------------------------------------------

static void test_linear_gradients() {
    auto draw = [&](Canvas& c, const std::vector<float>& shader, uint32_t color = kBlack) { c.rect(0, 0, 16, 2, shaded(shader, color)); };
    const std::vector<uint32_t> colors = {kRed, kBlue};
    Canvas clamp(16, 2);
    draw(clamp, gradient(0, {4, 0, 12, 0}, colors));
    PIXEL(clamp, 0, 0, kRed, 1);
    PIXEL(clamp, 4, 0, 0xffef0010, 3);
    PIXEL(clamp, 8, 1, 0xff6f0090, 3);
    PIXEL(clamp, 11, 0, 0xff1000ef, 3);
    PIXEL(clamp, 15, 0, kBlue, 1);
    Canvas repeat(16, 2);
    draw(repeat, gradient(1, {4, 0, 8, 0}, colors));
    for (int x = 0; x < 16; x += 4) {
        PIXEL(repeat, x, 0, 0xffdf0020, 3);
        PIXEL(repeat, x + 3, 0, 0xff2000df, 3);
    }
    Canvas mirror(16, 2);
    draw(mirror, gradient(2, {4, 0, 8, 0}, colors));
    PIXEL(mirror, 0, 0, 0xff2000df, 3);
    PIXEL(mirror, 3, 0, 0xffdf0020, 3);
    PIXEL(mirror, 4, 0, 0xffdf0020, 3);
    PIXEL(mirror, 7, 0, 0xff2000df, 3);
    PIXEL(mirror, 8, 0, 0xff2000df, 3);
    PIXEL(mirror, 11, 0, 0xffdf0020, 3);

    Canvas positions(16, 2);
    draw(positions, gradient(0, {0, 0, 16, 0}, colors, {0.25f, 0.75f}));
    PIXEL(positions, 2, 0, kRed, 1);
    PIXEL(positions, 7, 0, 0xff8f0070, 3);
    PIXEL(positions, 13, 0, kBlue, 1);
    Canvas hard(16, 2);
    draw(hard, gradient(0, {0, 0, 16, 0}, {kRed, kRed, kBlue, kBlue}, {0, 0.5f, 0.5f, 1}));
    PIXEL(hard, 7, 0, kRed, 1);
    PIXEL(hard, 8, 0, kBlue, 1);

    // Colours are mixed before they are multiplied with their alpha.
    Canvas fade(16, 2);
    draw(fade, gradient(0, {0, 0, 16, 0}, {kRed, 0x000000ff}));
    PIXEL(fade, 8, 0, 0x78790088, 5);
    Canvas faint(16, 2);
    faint.s.alpha = 0.5f;
    draw(faint, gradient(0, {0, 0, 16, 0}, {kRed, kRed}), 0x80123456);  // of the paint's colour, the alpha
    PIXEL(faint, 8, 0, 0x40ff0000, 3);

    // The gradient lies in the canvas' coordinates, moved by its own matrix first.
    Canvas local(16, 2);
    draw(local, gradient(0, {0, 0, 4, 0}, colors, {}, {2, 0, 0, 1, 4, 0}));
    PIXEL(local, 3, 0, kRed, 1);
    PIXEL(local, 8, 0, 0xff6f0090, 3);
    PIXEL(local, 12, 0, kBlue, 1);
    Canvas moved(16, 2);
    moved.matrix(2, 0, 0, 2, 4, 0);
    draw(moved, gradient(0, {0, 0, 4, 0}, colors));
    PIXEL(moved, 4, 0, 0xffef0010, 3);
    PIXEL(moved, 11, 0, 0xff1000ef, 3);
    CHECK(moved.at(3, 0) == 0);
    Canvas composed(24, 2);  // its own matrix first: 0..4 is 2..6 on the canvas, 4..12 in pixels
    composed.matrix(2, 0, 0, 2, 0, 0);
    composed.rect(0, 0, 12, 1, shaded(gradient(0, {0, 0, 4, 0}, colors, {}, {1, 0, 0, 1, 2, 0})));
    PIXEL(composed, 3, 0, kRed, 1);
    PIXEL(composed, 8, 0, 0xff6f0090, 3);
    PIXEL(composed, 12, 0, kBlue, 1);
    Canvas down(8, 16);  // the axis may point anywhere
    down.rect(0, 0, 8, 16, shaded(gradient(0, {0, 0, 0, 16}, colors)));
    PIXEL(down, 3, 0, 0xfff70008, 3);
    PIXEL(down, 3, 15, 0xff0800f7, 3);

    Canvas point(16, 2);  // an axis without length: everything mixed
    draw(point, gradient(0, {4, 0, 4, 0}, colors));
    PIXEL(point, 2, 0, 0xff800080, 3);
    // Another kind of shader, or one colour, is not a gradient.
    Canvas other(16, 2);
    std::vector<float> unknown = gradient(0, {8, 1, 8}, colors);
    unknown[0] = 3;
    draw(other, unknown, kGreen);
    CHECK(other.at(8, 0) == kGreen);
    draw(other, gradient(0, {0, 0, 16, 0}, {kRed}), kBlue);
    CHECK(other.at(8, 0) == kBlue);
}

static void test_radial_gradients() {
    const std::vector<uint32_t> colors = {kRed, kBlue};
    Canvas c(32, 32);
    c.rect(0, 0, 32, 32, shaded(gradient(0, {16, 16, 12}, colors)));
    PIXEL(c, 16, 16, 0xfff0000f, 4);
    PIXEL(c, 22, 16, 0xff73008b, 8);
    PIXEL(c, 16, 9, 0xff73008b, 8);
    PIXEL(c, 1, 1, kBlue, 1);
    Canvas repeat(32, 3);
    repeat.rect(0, 0, 32, 3, shaded(gradient(1, {0, 1.5f, 8}, colors)));
    PIXEL(repeat, 1, 1, 0xffcf0030, 4);
    PIXEL(repeat, 9, 1, 0xffcf0030, 4);
    PIXEL(repeat, 15, 1, 0xff1000ef, 4);
    Canvas mirror(32, 3);
    mirror.rect(0, 0, 32, 3, shaded(gradient(2, {0, 1.5f, 8}, colors)));
    PIXEL(mirror, 9, 1, 0xff3000cf, 4);
    PIXEL(mirror, 14, 1, 0xffcf0030, 4);
    Canvas wide(32, 16);  // an ellipse through the matrix
    wide.rect(0, 0, 32, 16, shaded(gradient(0, {0, 0, 8}, colors, {}, {2, 0, 0, 1, 16, 8})));
    PIXEL(wide, 24, 8, 0xff760088, 8);
    PIXEL(wide, 16, 12, 0xff6f0090, 8);
}

static void test_gradient_shapes() {
    const std::vector<float> shader = gradient(0, {0, 0, 40, 0}, {kRed, kBlue});
    Canvas oval(40, 20, kWhite);
    g->DrawOval(oval.b, oval.s, 0, 0, 40, 20, shaded(shader));
    CHECK(oval.at(0, 0) == kWhite);
    PIXEL(oval, 4, 10, 0xffe3001c, 4);
    PIXEL(oval, 35, 10, 0xff1c00e3, 4);
    PIXEL(oval, 20, 0, 0xff7c0082, 80);
    Canvas stroke(40, 20);
    stroke.rect(4, 4, 36, 16, shaded(shader, kBlack, kStroke, 4));
    PIXEL(stroke, 3, 10, 0xffe90016, 4);
    PIXEL(stroke, 36, 10, 0xff1600e9, 4);
    CHECK(stroke.at(20, 10) == 0 && stroke.at(1, 10) == 0);
    Canvas jagged(40, 20);
    jagged.clip(10, 5, 30, 15);
    g->DrawOval(jagged.b, jagged.s, 0, 0, 40, 20, shaded(shader, kBlack, kNoAntialias));
    for (uint32_t p : jagged.stored()) CHECK(p >> 24 == 0 || p >> 24 == 255);
    NEAR(jagged.ink(), 200, 0);
    Canvas both(30, 30);
    const std::vector<float> flat = gradient(0, {0, 0, 40, 0}, {kRed, kRed});
    both.rect(5, 5, 25, 25, shaded(flat, 0x80000000, kFillAndStroke, 4));
    PIXEL(both, 15, 15, 0x80ff0000, 2);
    PIXEL(both, 5, 15, 0xc0ff0000, 3);
}

// --- bitmaps drawn and copied -----------------------------------------------------------------

static void test_draw_bitmap() {
    Canvas source(4, 2);
    source.set({kRed, kGreen, kBlue, kWhite, kBlack, 0x80ff0000, 0, kGreen});
    Canvas c(12, 8);
    c.bitmap(source, {0, 0, 4, 2}, {3, 2, 7, 4});  // the first row on top
    CHECK(c.at(3, 2) == kRed && c.at(4, 2) == kGreen && c.at(5, 2) == kBlue && c.at(6, 2) == kWhite);
    CHECK(c.at(3, 3) == kBlack && c.at(4, 3) == 0x80ff0000 && c.at(5, 3) == 0 && c.at(6, 3) == kGreen);
    CHECK(c.at(2, 2) == 0 && c.at(7, 2) == 0 && c.at(3, 1) == 0 && c.at(3, 4) == 0);
    c.matrix(1, 0, 0, 1, 2, 4);  // moved by whole pixels, it stays exact with a filter
    c.bitmap(source, {0, 0, 4, 2}, {3, 0, 7, 2}, 255, true);
    CHECK(c.at(5, 4) == kRed && c.at(6, 4) == kGreen && c.at(7, 4) == kBlue && c.at(5, 5) == kBlack && c.at(8, 5) == kGreen);

    Canvas blend(4, 2, kBlue);
    blend.bitmap(source, {0, 0, 4, 2}, {0, 0, 4, 2}, 128);
    PIXEL(blend, 0, 0, 0xff80007f, 2);
    PIXEL(blend, 1, 1, 0xff4000bf, 3);
    CHECK(blend.at(2, 1) == kBlue);
    blend.s.alpha = 0;
    blend.bitmap(source, {0, 0, 4, 2}, {0, 0, 4, 2});
    CHECK(blend.at(2, 0) == kBlue);

    // A part of it, scaled, inside a clip.
    Canvas part(12, 8);
    part.clip(1, 0, 12, 7);
    part.bitmap(source, {1, 0, 3, 1}, {0, 0, 8, 8});
    CHECK(part.at(1, 0) == kGreen && part.at(3, 6) == kGreen && part.at(4, 0) == kBlue && part.at(7, 6) == kBlue);
    CHECK(part.at(0, 0) == 0 && part.at(8, 0) == 0 && part.at(3, 7) == 0);
    Canvas swapped(4, 2);  // swapped edges do not mirror
    swapped.bitmap(source, {0, 0, 4, 2}, {4, 2, 0, 0});
    CHECK(swapped.at(0, 0) == kRed && swapped.at(3, 1) == kGreen);

    // A bitmap draws neither into itself nor when it changed, its old pixels.
    const uint64_t generation = g->Generation(source.b);
    source.bitmap(source, {0, 0, 4, 2}, {1, 0, 5, 2});
    CHECK(g->Generation(source.b) == generation && source.at(1, 0) == kGreen);
    g->EraseColor(source.b, kGreen);
    c.matrix(1, 0, 0, 1, 0, 0);
    c.bitmap(source, {0, 0, 4, 2}, {3, 2, 7, 4});
    CHECK(c.at(3, 2) == kGreen);
    source.rect(0, 0, 4, 2, paint(kRed));
    c.bitmap(source, {0, 0, 4, 2}, {3, 2, 7, 4});
    CHECK(c.at(3, 2) == kRed && c.at(6, 3) == kRed);

    Canvas opaque(2, 2, 0, false);  // without alpha, but as it is stored
    Canvas below(2, 2, kWhite);
    below.bitmap(opaque, {0, 0, 2, 2}, {0, 0, 2, 2});
    CHECK(below.at(0, 0) == kWhite);
}

static void test_filter() {
    Canvas source(4, 1);
    source.set({kRed, kRed, kBlue, kBlue});
    Canvas nearest(16, 1), linear(16, 1);
    nearest.bitmap(source, {0, 0, 4, 1}, {0, 0, 16, 1});
    for (int x = 0; x < 16; ++x) CHECK(nearest.at(x, 0) == (x < 8 ? kRed : kBlue));
    linear.bitmap(source, {0, 0, 4, 1}, {0, 0, 16, 1}, 255, true);
    CHECK(linear.at(0, 0) == kRed && linear.at(15, 0) == kBlue);  // no soft edge around it
    PIXEL(linear, 5, 0, kRed, 1);
    PIXEL(linear, 6, 0, 0xffdf0020, 3);
    PIXEL(linear, 7, 0, 0xff9f0060, 3);
    PIXEL(linear, 9, 0, 0xff2000df, 3);
    PIXEL(linear, 10, 0, kBlue, 1);
    Canvas half(16, 1);  // the part's neighbours are mixed in, past the bitmap its edge
    half.bitmap(source, {0, 0, 2, 1}, {0, 0, 16, 1}, 255, true);
    PIXEL(half, 11, 0, kRed, 1);
    PIXEL(half, 15, 0, 0xff8f0070, 3);
    Canvas outside(16, 1);
    outside.bitmap(source, {-2, 0, 6, 1}, {0, 0, 16, 1});
    CHECK(outside.at(0, 0) == kRed && outside.at(7, 0) == kRed && outside.at(8, 0) == kBlue && outside.at(15, 0) == kBlue);
    // Edges inside a pixel cover a part of it.
    Canvas edge(8, 1);
    edge.bitmap(source, {0, 0, 4, 1}, {0.5f, 0, 4.5f, 1});
    PIXEL(edge, 0, 0, 0x80ff0000, 12);
    PIXEL(edge, 1, 0, kRed, 1);
    PIXEL(edge, 3, 0, kBlue, 1);
    PIXEL(edge, 4, 0, 0x800000ff, 12);
    CHECK(edge.at(5, 0) == 0);
    Canvas shrunk(4, 1);
    Canvas stripes(8, 1);
    stripes.set({kBlack, kWhite, kBlack, kWhite, kBlack, kWhite, kBlack, kWhite});
    shrunk.bitmap(stripes, {0, 0, 8, 1}, {0, 0, 4, 1}, 255, true);
    PIXEL(shrunk, 1, 0, 0xff808080, 2);
}

static void test_turned_bitmaps() {
    Canvas source(2, 2);
    source.set({kRed, kGreen, kBlue, kWhite});
    Canvas c(20, 20);
    c.matrix(0, 1, -1, 0, 18, 2);  // x' = 18 - y, y' = 2 + x
    c.bitmap(source, {0, 0, 2, 2}, {0, 0, 16, 16});
    PIXEL(c, 14, 5, kRed, 1);
    PIXEL(c, 14, 14, kGreen, 1);
    PIXEL(c, 5, 5, kBlue, 1);
    PIXEL(c, 5, 14, kWhite, 1);
    CHECK(c.at(1, 5) == 0 && c.at(18, 5) == 0 && c.at(5, 1) == 0 && c.at(5, 18) == 0);
    Canvas d(40, 40);
    const float r = std::numbers::sqrt2_v<float> / 2;
    d.matrix(r, r, -r, r, 20, 5);
    d.bitmap(source, {0, 0, 2, 2}, {0, 0, 20, 20}, 255, true);
    PIXEL(d, 20, 8, kRed, 4);
    PIXEL(d, 31, 19, kGreen, 4);
    PIXEL(d, 8, 19, kBlue, 4);
    PIXEL(d, 20, 30, kWhite, 4);
    NEAR(d.ink(), 400, 4);
}

static void test_copy() {
    std::string error;
    Canvas source(16, 2);
    std::vector<uint32_t> pixels(32);
    for (uint32_t i = 0; i < 16; ++i) pixels[i] = kBlack | i * 16 * 0x10101, pixels[16 + i] = kGreen;
    source.set(pixels);
    auto row = [&](int x, int y, int w, int h, int dw, int dh, bool filter, int line) {
        std::vector<uint32_t> out(static_cast<size_t>(dw));
        NativeBitmap* b = g->Copy(source.b, x, y, w, h, dw, dh, filter, &error);
        CHECK(b && g->Width(b) == dw && g->Height(b) == dh && g->GetPixels(b, 0, line, dw, 1, out.data(), dw));
        if (b) g->Free(b);
        for (uint32_t& p : out) p &= 0xff;
        return out;
    };
    using Row = std::vector<uint32_t>;
    CHECK((row(3, 0, 4, 2, 4, 2, false, 0) == Row{0x30, 0x40, 0x50, 0x60}));
    CHECK((row(0, 0, 16, 1, 4, 1, true, 0) == Row{0x18, 0x58, 0x98, 0xd8}));  // the mean
    CHECK((row(0, 0, 16, 1, 4, 1, false, 0) == Row{0x30, 0x70, 0xb0, 0xf0}));
    CHECK((row(0, 0, 16, 1, 6, 1, false, 0) == Row{0x20, 0x50, 0x70, 0xa0, 0xd0, 0xf0}));
    CHECK((row(4, 0, 4, 1, 6, 1, false, 0) == Row{0x40, 0x50, 0x50, 0x60, 0x70, 0x70}));
    const Row uneven = row(0, 0, 16, 1, 6, 1, true, 0), expected = {0x0e, 0x39, 0x63, 0x8e, 0xb9, 0xe3};
    for (size_t i = 0; i < 6; ++i) NEAR(uneven[i], expected[i], 2);
    const Row larger = row(0, 0, 16, 1, 32, 1, true, 0);  // between the pixels, starting on the first
    for (int i = 0; i < 31; ++i) NEAR(larger[static_cast<size_t>(i)], i * 8, 2);
    CHECK(row(0, 0, 16, 2, 16, 4, false, 1)[3] == 0x30 && row(0, 0, 16, 2, 16, 4, false, 2)[3] == 0);
    CHECK(!g->Copy(source.b, 1, 0, 16, 1, 16, 1, false, &error) && !error.empty());
    CHECK(!g->Copy(source.b, 0, 0, 16, 1, 0, 1, false, &error));

    Canvas clear(4, 1);  // transparent pixels have no colour to mix in
    clear.set({kRed, 0x0000ff00, kRed, 0x80ff0000});
    NativeBitmap* b = g->Copy(clear.b, 0, 0, 4, 1, 2, 1, true, &error);
    uint32_t mean[2] = {};
    CHECK(b && g->GetPixels(b, 0, 0, 2, 1, mean, 2));
    NEAR(mean[0] >> 24, 0x80, 1);
    NEAR(mean[1] >> 24, 0xc0, 1);
    CHECK((mean[0] & 0xffffff) == 0xff0000 && (mean[1] & 0xffffff) == 0xff0000);
    g->Free(b);
    Canvas opaque(2, 2, kRed, false);
    b = g->Copy(opaque.b, 0, 0, 2, 2, 2, 2, false, &error);
    CHECK(b && !g->HasAlpha(b));
    g->Free(b);
}

// --- image files ----------------------------------------------------------------------------------

using Bytes = std::vector<uint8_t>;

// A PNG with 8 bits per channel. `rows`: a filter byte and the pixels of every row.
static Bytes png(uint32_t width, uint32_t height, uint8_t color_type, const Bytes& rows, const std::vector<std::pair<std::string, Bytes>>& chunks = {}) {
    Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    auto number = [](Bytes& to, uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) to.push_back(static_cast<uint8_t>(v >> shift));
    };
    auto chunk = [&](const std::string& type, const Bytes& data) {
        number(out, static_cast<uint32_t>(data.size()));
        const size_t start = out.size();
        out.insert(out.end(), type.begin(), type.end());
        out.insert(out.end(), data.begin(), data.end());
        uint32_t crc = 0xffffffff;
        for (size_t i = start; i < out.size(); ++i) {
            crc ^= out[i];
            for (int bit = 0; bit < 8; ++bit) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
        }
        number(out, ~crc);
    };
    Bytes header;
    number(header, width);
    number(header, height);
    header.insert(header.end(), {8, color_type, 0, 0, 0});
    chunk("IHDR", header);
    for (const auto& [type, data] : chunks) chunk(type, data);
    const auto size = static_cast<uint16_t>(rows.size());  // one stored deflate block
    Bytes data = {0x78, 0x01, 0x01, static_cast<uint8_t>(size), static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(~size), static_cast<uint8_t>(~size >> 8)};
    data.insert(data.end(), rows.begin(), rows.end());
    uint32_t a = 1, b = 0;
    for (uint8_t v : rows) a = (a + v) % 65521, b = (b + a) % 65521;
    number(data, b << 16 | a);
    chunk("IDAT", data);
    chunk("IEND", {});
    return out;
}
static std::vector<uint32_t> decoded(const Bytes& file, bool* alpha = nullptr, int w = 0, int h = 0) {
    std::string error;
    NativeBitmap* b = g->Decode(file, w, h, &error);
    if (!b) return {};
    std::vector<uint32_t> pixels(static_cast<size_t>(g->Width(b) * g->Height(b)));
    CHECK(g->GetPixels(b, 0, 0, g->Width(b), g->Height(b), pixels.data(), g->Width(b)));
    if (alpha) *alpha = g->HasAlpha(b);
    g->Free(b);
    return pixels;
}

static void test_decode_png() {
    using Pixels = std::vector<uint32_t>;
    bool alpha = true;
    // The values of the file, whatever it says about their colour space.
    const Bytes linear = {0, 1, 0x86, 0xa0};  // gamma 1
    CHECK((decoded(png(2, 1, 2, {0, 200, 100, 50, 10, 20, 30}), &alpha) == Pixels{0xffc86432, 0xff0a141e}) && !alpha);
    CHECK((decoded(png(2, 1, 2, {0, 200, 100, 50, 10, 20, 30}, {{"gAMA", linear}})) == Pixels{0xffc86432, 0xff0a141e}));
    CHECK((decoded(png(2, 1, 6, {0, 200, 100, 50, 255, 255, 0, 0, 128}), &alpha) == Pixels{0xffc86432, 0x80ff0000}) && alpha);
    CHECK((decoded(png(4, 1, 0, {0, 0, 64, 128, 255}), &alpha) == Pixels{kBlack, 0xff404040, 0xff808080, kWhite}) && !alpha);
    CHECK((decoded(png(4, 1, 0, {0, 0, 64, 128, 255}, {{"gAMA", linear}})) == Pixels{kBlack, 0xff404040, 0xff808080, kWhite}));
    CHECK((decoded(png(4, 1, 4, {0, 0, 255, 64, 255, 255, 128, 200, 0}), &alpha) == Pixels{kBlack, 0xff404040, 0x80ffffff, 0}) && alpha);
    CHECK((decoded(png(4, 1, 3, {0, 0, 1, 2, 1}, {{"PLTE", {200, 100, 50, 10, 20, 30, 0, 0, 255}}}), &alpha) ==
           Pixels{0xffc86432, 0xff0a141e, kBlue, 0xff0a141e}) &&
          !alpha);
    // The five row filters, on grey pixels.
    CHECK((decoded(png(3, 5, 0, {0, 10, 20, 30, 1, 5, 5, 5, 2, 1, 2, 3, 3, 4, 4, 4, 4, 1, 1, 1})) ==
           Pixels{0xff0a0a0a, 0xff141414, 0xff1e1e1e, 0xff050505, 0xff0a0a0a, 0xff0f0f0f, 0xff060606, 0xff0c0c0c, 0xff121212, 0xff070707, 0xff0d0d0d,
                  0xff131313, 0xff080808, 0xff0e0e0e, 0xff141414}));

    const Bytes file = png(4, 2, 0, {0, 0, 40, 80, 120, 0, 0, 40, 80, 120});
    int width = 0, height = 0;
    CHECK(g->DecodeBounds(file, &width, &height) && width == 4 && height == 2);
    const Pixels half = decoded(file, nullptr, 2, 1);
    CHECK(half.size() == 2);
    if (half.size() == 2) NEAR(half[0] & 0xff, 20, 1), NEAR(half[1] & 0xff, 100, 1);
    std::string error;
    const Bytes text = {'n', 'o', ' ', 'i', 'm', 'a', 'g', 'e'};
    CHECK(!g->Decode(text, 0, 0, &error) && !error.empty() && !g->DecodeBounds(text, &width, &height));
    error.clear();
    CHECK(!g->Decode({}, 0, 0, &error) && !error.empty() && !g->DecodeBounds({}, &width, &height));
}

static void test_encode_png() {
    Canvas c(3, 2);
    c.set({kRed, 0x80ff8040, 0, 0xff102030, 0x40ffffff, kWhite});
    std::string error;
    const Bytes file = g->Encode(c.b, 1, 100, &error);
    CHECK(file.size() > 8 && file[0] == 0x89 && file[1] == 'P');
    CHECK((decoded(file) == std::vector<uint32_t>{kRed, 0x80ff8040, 0, 0xff102030, 0x40ffffff, kWhite}));
    const std::filesystem::path path = std::filesystem::temp_directory_path() / u"axrb-canvas-t\u00e4st.png";
    CHECK(g->WritePng(c.b, path).empty() && std::filesystem::file_size(path) == file.size());
    std::filesystem::remove(path);
    CHECK(!g->WritePng(c.b, std::filesystem::temp_directory_path() / "axrb-no-such-folder" / "a.png").empty());
}

static void test_jpeg() {
    Canvas c(32, 32, kRed);
    c.rect(0, 16, 32, 32, paint(0xff2060c0));
    std::string error;
    const Bytes fine = g->Encode(c.b, 0, 95, &error), coarse = g->Encode(c.b, 0, 5, &error);
    CHECK(fine.size() > 2 && fine[0] == 0xff && fine[1] == 0xd8 && coarse.size() > 2 && coarse.size() < fine.size());
    bool alpha = true;
    const std::vector<uint32_t> pixels = decoded(fine, &alpha);
    CHECK(pixels.size() == 32 * 32 && !alpha);
    Canvas back(32, 32);
    if (pixels.size() == 32 * 32) back.set(pixels);
    PIXEL(back, 5, 5, kRed, 6);
    PIXEL(back, 25, 28, 0xff2060c0, 6);
    Canvas faint(16, 16, 0x80ff8040);  // the alpha is dropped, the colour stays
    const std::vector<uint32_t> dropped = decoded(g->Encode(faint.b, 0, 95, &error));
    back.set(std::vector<uint32_t>(32 * 32, dropped.empty() ? 0 : dropped[0]));
    PIXEL(back, 0, 0, 0xffff8040, 6);
}

// --- text ---------------------------------------------------------------------------------------

static FontSpec font(float size, int family = 0, int weight = 400, bool italic = false) {
    FontSpec f;
    f.size = size;
    f.family = family;
    f.weight = weight;
    f.italic = italic;
    return f;
}

static void test_font_metrics() {
    for (int family = 0; family < 3; ++family) {
        const FontMetrics m = g->Metrics(font(100, family));
        CHECK(m.ascent < -60 && m.ascent > -130 && m.descent > 10 && m.descent < 50);  // up is negative
        CHECK(m.top <= m.ascent && m.bottom >= m.descent && m.leading >= 0 && m.leading < 30);
        const FontMetrics half = g->Metrics(font(50, family));
        NEAR(half.ascent, m.ascent / 2, 0.01);
        NEAR(half.descent, m.descent / 2, 0.01);
    }
}

static void test_text_widths() {
    const FontSpec f = font(32);
    CHECK(g->MeasureText(u"", f) == 0);
    const float word = g->MeasureText(u"Hello", f);
    CHECK(word > 32 && word < 5 * 32);
    NEAR(g->MeasureText(u"Hello", font(64)), 2 * word, 1);
    CHECK(g->MeasureText(u"ab  ", f) > g->MeasureText(u"ab", f) + 4);  // spaces at the end count
    const std::u16string_view texts[] = {u"Hello, world", u"office AVATAR", u"ab  ", u"\u4f60\u597d", u"e\u0301x", u"a\U0001F600b", u"\u05e9\u05dc\u05d5\u05dd"};
    for (std::u16string_view text : texts) {
        std::vector<float> widths(text.size() + 1, -7.0f);
        g->TextWidths(text, f, widths.data());
        CHECK(widths.back() == -7.0f);
        double sum = 0;
        for (size_t i = 0; i < text.size(); ++i) {
            CHECK(widths[i] >= 0);
            sum += widths[i];
        }
        NEAR(sum, g->MeasureText(text, f), 0.1);
    }
    std::vector<float> widths(4);
    g->TextWidths(u"a\U0001F600b", f, widths.data());
    CHECK(widths[0] > 0 && widths[1] > 16 && widths[2] == 0 && widths[3] > 0);  // a surrogate pair is one cluster
}

static void test_fonts() {
    const FontSpec f = font(32);
    CHECK(g->MeasureText(u"iiii", f) < 0.6f * g->MeasureText(u"WWWW", f));
    NEAR(g->MeasureText(u"iiii", font(32, 2)), g->MeasureText(u"WWWW", font(32, 2)), 0.1);  // monospace
    CHECK(std::abs(g->MeasureText(u"Hamburg", f) - g->MeasureText(u"Hamburg", font(32, 1))) > 0.5f);
    std::vector<float> widths(3);
    g->TextWidths(u"e\u0301x", f, widths.data());
    CHECK(widths[0] > 0 && widths[1] == 0 && widths[2] > 0);  // an accent belongs to its letter
    widths.resize(6);
    g->TextWidths(u"office", f, widths.data());
    for (float w : widths) CHECK(w > 0);  // no ligature takes a letter's width
    auto drawn = [&](std::u16string_view text, const FontSpec& spec) {
        Canvas c(220, 60);
        c.text(text, 10, 40, spec, paint(kBlack));
        return c.stored();
    };
    auto ink = [](const std::vector<uint32_t>& pixels) {
        double sum = 0;
        for (uint32_t p : pixels) sum += p >> 24;
        return sum;
    };
    const auto regular = drawn(u"Hamburg", f);
    CHECK(ink(drawn(u"Hamburg", font(32, 0, 700))) > 1.15 * ink(regular));  // bold
    CHECK(ink(drawn(u"Hamburg", font(32, 0, 300))) < 0.95 * ink(regular));  // light
    CHECK(drawn(u"Hamburg", font(32, 0, 400, true)) != regular && drawn(u"Hamburg", font(32, 1, 400, true)) != drawn(u"Hamburg", font(32, 1)));
    for (std::u16string_view other : {u"\u4f60\u597d", u"\U0001F600", u"\u05e9\u05dc\u05d5\u05dd", u"\u0416"}) CHECK(ink(drawn(other, f)) > 60 * 255);
}

static void test_text_ink() {
    const FontSpec f = font(32);
    const FontMetrics m = g->Metrics(f);
    const std::u16string_view text = u"Hamburg";
    const float width = g->MeasureText(text, f);
    Canvas c(200, 80);
    const uint64_t generation = g->Generation(c.b);
    c.text(text, 20, 50, f, paint(kBlack));
    CHECK(g->Generation(c.b) > generation);
    const int l = 18, t = static_cast<int>(50 + m.ascent) - 1, r = static_cast<int>(20 + width) + 3, b = static_cast<int>(50 + m.descent) + 2;
    CHECK(c.ink() > 150);
    NEAR(c.ink(l, t, r, b), c.ink(), 0.01);                        // inside its bounds
    CHECK(c.ink(20, 50 - 25, static_cast<int>(20 + width), 50) > 0.7 * c.ink());  // on the baseline
    CHECK(c.ink(static_cast<int>(20 + width) - 20, t, r, b) > 20);  // to the end
    PaintSpec half = paint(0x80ff0000);
    Canvas alpha(200, 80);
    alpha.s.alpha = 0.5f;
    alpha.text(text, 20, 50, f, half);
    uint32_t strongest = 0;
    for (uint32_t p : alpha.stored()) strongest = std::max(strongest, p >> 24);
    NEAR(strongest, 64, 3);
    Canvas clipped(200, 80);
    clipped.clip(0, 0, 40, 80);
    clipped.text(text, 20, 50, f, paint(kBlack));
    CHECK(clipped.ink() > 10 && clipped.ink(40, 0, 200, 80) == 0);
    Canvas nothing(20, 20);
    nothing.text(u"", 2, 15, f, paint(kBlack));
    nothing.text(u"   ", 2, 15, f, paint(kBlack));
    CHECK(nothing.ink() == 0);
}

static void test_text_shapes() {
    // An L stands upright: ink on the left and at the bottom, none top right.
    const FontSpec f = font(80);
    const float width = g->MeasureText(u"L", f);
    Canvas c(100, 100);
    c.text(u"L", 20, 80, f, paint(kBlack));
    const int middle = static_cast<int>(20 + width / 2), right = static_cast<int>(20 + width) + 2;
    CHECK(c.ink(20, 20, middle, 60) > 100 && c.ink(middle + 2, 20, right, 65) == 0 && c.ink(middle, 65, right, 81) > 50);
    CHECK(c.ink(0, 82, 100, 100) == 0);
    Canvas turned(100, 100);
    turned.matrix(0, 1, -1, 0, 80, 0);  // x' = 80 - y, y' = x: read downwards, top to the right
    turned.text(u"L", 20, 60, f, paint(kBlack));
    CHECK(turned.ink(40, 20, 80, middle) > 100 && turned.ink(35, middle + 2, 100, right) == 0 && turned.ink(19, middle, 35, right) > 50);
    Canvas scaled(100, 100);
    scaled.matrix(2, 0, 0, 2, 0, 0);
    scaled.text(u"L", 10, 40, font(40), paint(kBlack));
    NEAR(scaled.ink(), c.ink(), 0.05 * c.ink());
    PIXEL(scaled, 34, 78, kBlack, 60);

    // Lines under and through the text, but not under spaces after it.
    auto rows = [&](int flags) {
        Canvas line(200, 60);
        line.text(u"aa    ", 10, 40, font(32), paint(kBlack, 1 | flags));
        const int end = static_cast<int>(10 + g->MeasureText(u"aa", font(32)));
        CHECK(line.ink(end + 3, 0, 200, 60) == 0);
        std::vector<double> sums;
        for (int y = 0; y < 60; ++y) sums.push_back(line.ink(0, y, 200, y + 1));
        return sums;
    };
    const std::vector<double> plain = rows(0), under = rows(kPaintUnderline), through = rows(kPaintStrikeThru);
    double below = 0, across = 0;
    for (size_t y = 0; y < 60; ++y) {
        if (y > 40) below += under[y] - plain[y];
        if (y > 20 && y < 39) across += through[y] - plain[y];
    }
    const double length = g->MeasureText(u"aa", font(32));
    CHECK(below > length && below < 6 * length && across > 0.4 * length && across < 5 * length);

    const std::vector<float> shader = gradient(0, {20, 0, 20 + width, 0}, {kRed, kBlue});
    Canvas colored(100, 100);
    colored.text(u"H", 20, 80, f, shaded(shader));
    uint32_t left_color = 0, right_color = 0;
    for (int x = 0; x < 100; ++x) {
        const uint32_t p = colored.at(x, 40);
        if (p >> 24 != 255) continue;
        if (!left_color) left_color = p;
        right_color = p;
    }
    CHECK((left_color >> 16 & 0xff) > 160 && (left_color & 0xff) < 95 && (right_color >> 16 & 0xff) < 30 && (right_color & 0xff) > 225);
}

// --- threads --------------------------------------------------------------------------------------

// Every word and colour that a filter gives, against its formula. All modes: tests/container/views/.../ColorFilters.java.
static void test_color_filters() {
    using axrb::hle::ColorFilter;
    std::vector<uint32_t> all;
    for (uint32_t a = 0; a < 256; ++a)
        for (uint32_t v = 0; v <= a; ++v) all.push_back(a << 24 | v << 16 | (a - v) << 8 | v / 2);
    auto filtered = [&](const std::vector<int32_t>& spec) {
        std::vector<uint32_t> out = all;
        ColorFilter(spec).words(out.data(), static_cast<int>(out.size()));
        return out;
    };
    const auto part = [](uint32_t p, int shift) { return static_cast<double>(p >> shift & 255); };
    // The same words come back from what changes nothing: no filter, DST, SRC_ATOP without a colour, the plain matrix.
    std::vector<int32_t> plain(20);
    const float one = 1;
    for (const int i : {0, 6, 12, 18}) std::memcpy(&plain[static_cast<size_t>(i)], &one, 4);
    CHECK(filtered({}) == all && filtered({2, -1}) == all && filtered({9, 0x00ffffff}) == all && filtered(plain) == all);
    const uint32_t color = 0xc0ff8020;
    const std::vector<uint32_t> in = filtered({5, static_cast<int32_t>(color)}), atop = filtered({9, static_cast<int32_t>(color)}),
                                added = filtered({16, static_cast<int32_t>(color)});
    for (size_t i = 0; i < all.size(); ++i) {
        const double a = part(all[i], 24);
        for (const int shift : {0, 8, 16, 24}) {
            const double s = (shift == 24 ? 255 : part(color, shift)) * 0xc0 / 255.0, d = part(all[i], shift);
            NEAR(part(in[i], shift), s * a / 255, 0.51);
            NEAR(part(atop[i], shift), s * a / 255 + d * (255 - 0xc0) / 255.0, 0.51);
            NEAR(part(added[i], shift), std::min({255.0, s + d}), 0.51);
        }
    }
    CHECK(ColorFilter({5, static_cast<int32_t>(0xff123456)}).color(0x40ffffff) == 0x40123456);
    CHECK(ColorFilter({2, 0}).color(0x01fe7f03) == 0x01fe7f03 && ColorFilter({0, 0}).color(kRed) == 0);
}

#ifdef _WIN32
// Pictures as paints. Which pixels an app sees: tests/container/views/.../BitmapShaders.java.
static void test_bitmap_shaders() {
    Canvas source(2, 2), other(2, 2, kGreen);
    source.set({kRed, kBlue, 0x80ffffff, kWhite});
    PaintSpec p = paint(0xff123456, kPaintAntiAlias);
    const float repeat[] = {3, 1, 1, 1, 0, 0, 1, 0, 0, 0}, clamp[] = {3, 0, 0, 2, 0, 0, 2, 4, 0, 0};
    p.shader = repeat;
    p.bitmap = source.b;
    Canvas c(8, 8);
    c.rect(0, 0, 8, 8, p);
    PIXEL(c, 0, 0, kRed, 0), PIXEL(c, 5, 6, kBlue, 0), PIXEL(c, 2, 7, 0x80ffffff, 1), PIXEL(c, 7, 7, kWhite, 0);
    p.shader = clamp;
    p.color = 0x80000000;
    Canvas d(8, 8);
    d.rect(0, 0, 8, 8, p);
    PIXEL(d, 0, 0, 0x80ff0000, 1), PIXEL(d, 5, 1, 0x80ff0000, 1), PIXEL(d, 6, 1, 0x800000ff, 1), PIXEL(d, 7, 7, 0x80ffffff, 1);
    // What is changed in between, by drawing or not, shows at once.
    source.rect(0, 0, 2, 2, paint(kGreen));
    d.rect(0, 0, 8, 8, p);
    p.color = 0xff000000;
    Canvas e(4, 4);
    e.rect(0, 0, 4, 4, p);
    PIXEL(e, 1, 1, kGreen, 0);
    // The canvas itself, a bitmap that is gone and a shader that is cut short: the plain colour.
    p.bitmap = e.b;
    e.rect(0, 0, 4, 4, p);
    PIXEL(e, 1, 1, 0xff000000, 0);
    std::string error;
    NativeBitmap* gone = g->CreateBitmap(2, 2, true, &error);
    g->Free(gone);
    p.bitmap = gone;
    p.color = kBlue;
    e.rect(0, 0, 4, 4, p);
    PIXEL(e, 1, 1, kBlue, 0);
    p.bitmap = other.b;
    p.shader = std::span<const float>(clamp, 9);
    p.color = kRed;
    e.rect(0, 0, 4, 4, p);
    PIXEL(e, 1, 1, kRed, 0);
}

// DrawState::paths. A pixel that a path covers in part gets that much of what all calls under it draw together.
static void test_clip_paths() {
    constexpr int kSize = 32;
    const std::vector<float> star = {0, 16, 1, 1, 25, 30, 1, 2, 12, 1, 30, 12, 1, 7, 30, 4}, kite = {0, 3, 28, 1, 6, 9, 1, 29, 5, 1, 26, 21, 4};
    const auto entry = [](int flags, const std::vector<float>& path) {
        std::vector<float> out = {static_cast<float>(flags), 0, 0, kSize, kSize, static_cast<float>(path.size())};
        out.insert(out.end(), path.begin(), path.end());
        return out;
    };
    const auto shares = [&](int flags, const std::vector<float>& path) {
        Canvas c(kSize, kSize);
        g->DrawPath(c.b, c.s, path, (flags & kClipEvenOdd) != 0, paint(kBlack, flags & kClipHard ? 0 : kPaintAntiAlias));
        std::vector<uint32_t> covered = c.stored();
        for (uint32_t& p : covered) p = flags & kClipOut ? 255 - (p >> 24) : p >> 24;
        return covered;
    };
    // `one` with that much of `other` over it. No curves, of which a shape is up to a quarter of a pixel off, and in the edges Direct2D finds a little more or less for a layer than for a shape.
    const auto check = [&](int line, const char* what, const Canvas& c, uint32_t one, uint32_t other, const std::vector<uint32_t>& share, uint32_t by = 255) {
        const std::vector<uint32_t> got = c.stored();
        for (int i = 0; i < kSize * kSize; ++i) {
            const double part = share[i] * by / 65025.0;
            for (int shift = 0; shift < 32; shift += 8) {
                const double expected = (one >> shift & 255) * (1 - part) + (other >> shift & 255) * part;
                if (std::abs(expected - static_cast<double>(got[i] >> shift & 255)) <= (share[i] % 255 ? 20 : 5)) continue;
                ++failures;
                std::printf("FAILED line %d, %s at %d,%d: %08x, not %.0f of 255\n", line, what, i % kSize, i / kSize, got[i], expected);
                return;
            }
        }
    };
    for (int flags = 0; flags < 8; ++flags) {
        const std::vector<float> path = entry(flags, star);
        std::vector<uint32_t> share = shares(flags, star);
        const auto halves = [&](const Canvas& on) {  // without smooth edges either is right where a line meets the centre of a pixel
            const std::vector<uint32_t> smooth = shares(flags & ~kClipHard, star), got = on.stored();
            for (int i = 0; i < kSize * kSize; ++i)
                if (flags & kClipHard && smooth[i] > 96 && smooth[i] < 160) share[i] = 255 - (got[i] >> 16 & 255);
        };
        Canvas c(kSize, kSize, kWhite);
        c.s.paths = path;
        for (int i = 0; i < 8; ++i) c.rect(static_cast<float>(4 * i), 0, static_cast<float>(4 * i + 4), kSize, paint(kBlue, 0));  // one layer for all
        halves(c);
        check(__LINE__, "in pieces", c, kWhite, kBlue, share);
        // The same shape elsewhere, by moving it.
        Canvas d(kSize, kSize, kWhite);
        std::vector<float> moved = path;
        for (size_t i : {1, 3}) moved[i] += 100;
        for (size_t i = 7; i < moved.size(); i += 3) moved[i] += 100;  // x follows its verb
        d.s.paths = moved;
        d.s.paths_at[0] = -100;
        g->Clear(d.b, d.s, kBlue, false);
        halves(d);
        check(__LINE__, "moved", d, kWhite, kBlue, share);
    }
    // Without a look in between: another path of the same length, and the same one moved.
    std::vector<float> upside_down = star;
    for (size_t i = 2; i < star.size(); i += 3) upside_down[i] = kSize - star[i];
    const std::vector<float> star_path = entry(0, star), other_path = entry(0, upside_down);
    for (const bool other : {true, false}) {
        Canvas c(kSize, kSize, kWhite);
        c.s.paths = star_path;
        c.rect(0, 0, 16, kSize, paint(kBlue, 0));
        if (other) c.s.paths = other_path; else c.s.paths_at[0] = 5;
        c.rect(16, 0, kSize, kSize, paint(kBlue, 0));
        std::vector<uint32_t> share = shares(0, star);
        const std::vector<uint32_t> right = other ? shares(0, upside_down) : share;
        for (int i = 0; i < kSize * kSize; ++i)
            if (i % kSize >= 16) share[i] = right[other ? i : i - 5];
        check(__LINE__, other ? "another path" : "the same path moved", c, kWhite, kBlue, share);
    }
    const std::vector<float> outer = entry(0, star), inner = entry(kClipOut, kite);
    std::vector<float> nested = outer;
    nested.insert(nested.end(), inner.begin(), inner.end());
    std::vector<uint32_t> outer_share = shares(0, star), share = shares(kClipOut, kite);
    for (int i = 0; i < kSize * kSize; ++i) share[i] = (share[i] * outer_share[i] + 127) / 255;
    // Into the second path and out of it again; a look at the pixels in between ends the layers, and they come back.
    Canvas c(kSize, kSize, kWhite), d(kSize, kSize, kWhite), e(kSize, kSize, kWhite);
    for (Canvas* on : {&c, &d}) {
        const auto look = [&] { if (on == &d) d.at(0, 0); };
        on->s.paths = outer;
        on->rect(0, 0, kSize, 16, paint(kBlue, 0));
        look();
        on->rect(0, 16, kSize, kSize, paint(kBlue, 0));
        check(__LINE__, "outer", *on, kWhite, kBlue, outer_share);
        on->s.paths = {};
        on->rect(0, 0, kSize, kSize, paint(kWhite, 0));
        on->s.paths = nested;
        on->rect(0, 0, 16, kSize, paint(kBlue, 0));
        look();
        on->rect(16, 0, kSize, kSize, paint(kBlue, 0));
        check(__LINE__, "nested", *on, kWhite, kBlue, share);
        on->s.paths = inner;
        on->rect(0, 0, kSize, kSize, paint(kWhite, 0));
        on->s.paths = {};
        on->rect(0, 0, kSize, kSize, paint(kWhite, 0));
        check(__LINE__, "none", *on, kWhite, kWhite, share);
    }
    // Half of it, and a picture that is itself drawn into between two uses.
    Canvas picture(kSize, kSize, kRed);
    e.s.paths = outer;
    e.s.alpha = 0.5f;
    const float all[4] = {0, 0, kSize, kSize};
    g->DrawBitmap(e.b, e.s, picture.b, all, all, 255, true);
    check(__LINE__, "half a picture", e, kWhite, kRed, outer_share, 128);
    picture.rect(0, 0, kSize, kSize, paint(kBlue, 0));
    e.s.alpha = 1;
    g->DrawBitmap(e.b, e.s, picture.b, all, all, 255, true);
    PIXEL(e, 16, 14, kBlue, 0);
    // What is cut short or no path clips no further than the rectangles.
    const std::vector<float> broken = {0, 4, 4, 8, 8, 9, 0, 1};
    e.s.paths = broken;
    e.rect(0, 0, kSize, kSize, paint(kGreen, 0));
    PIXEL(e, 20, 20, kGreen, 0);
    const std::vector<float> none = {0, 0, 0, 4, 4, 2, 9, 1};
    e.s.paths = none;
    e.rect(0, 0, 4, 4, paint(kRed, 0));
    PIXEL(e, 1, 1, kRed, 0);
}
#endif

static void test_threads() {
    Canvas shared(64, 64, kWhite);
    std::vector<std::thread> threads;
    std::vector<int> wrong(4);
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&, i] {
            for (int round = 0; round < 50; ++round) {
                std::string error;
                NativeBitmap* b = g->CreateBitmap(16, 16, true, &error);
                DrawState s;
                s.clip[2] = s.clip[3] = 16;
                g->DrawRect(b, s, 0, 0, 16, 16, 0, 0, paint(kGreen));
                g->DrawText(b, s, u"gy", 1, 12, font(static_cast<float>(8 + round % 5)), paint(kGreen));
                const float from[4] = {0, 0, 16, 16}, to[4] = {static_cast<float>(i * 16), 0, static_cast<float>(i * 16 + 16), 16};
                DrawState all;
                all.clip[2] = all.clip[3] = 64;
                g->DrawBitmap(shared.b, all, b, from, to, 255, false);
                uint32_t pixel = 0;
                if (!g->GetPixels(shared.b, i * 16 + 8, 8, 1, 1, &pixel, 1) || pixel != kGreen) ++wrong[static_cast<size_t>(i)];
                g->Free(b);
            }
        });
    }
    for (std::thread& t : threads) t.join();
    for (int count : wrong) CHECK(count == 0);
}

// The files of a picture that is large enough to wait for its turn, and what
// they show in full size and as thumbnails.
struct Photo {
    Canvas canvas{1200, 900, 0, false};
    std::vector<uint32_t> pixels = std::vector<uint32_t>(1200 * 900);
    std::vector<Bytes> files;
    std::vector<std::vector<uint32_t>> whole, quarter;

    Photo() {
        std::string error;
        for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = kBlack | i * 2654435761u >> 28 | i / 1200 / 4 << 8 | i % 1200 / 5 << 16;
        canvas.set(pixels);
        files = {g->Encode(canvas.b, 1, 100, &error), g->Encode(canvas.b, 0, 90, &error)};
        if (files[1].empty()) files.pop_back();  // JPEG, where it is known
        CHECK(decoded(files[0]) == pixels);
        files.emplace_back(files[0].begin(), files[0].begin() + static_cast<std::ptrdiff_t>(files[0].size() / 2));  // cut off
        for (const Bytes& file : files) whole.push_back(decoded(file)), quarter.push_back(decoded(file, nullptr, 300, 225));
    }
};

// Pictures are loaded, saved and copied while others are drawn into, resized
// and freed: no draw call is lost, no picture shows what was never there.
static void test_busy_threads() {
    const Photo photo;
    const auto& [canvas, pixels, files, whole, quarter] = photo;
    constexpr int kWidth = 240, kHeight = 160, kHalf = kHeight / 2;
    Canvas shared(kWidth, kHeight, kRed);
    std::atomic<NativeBitmap*> doomed{nullptr};
    std::atomic<bool> stop{false};
    std::atomic<int> wrong[8] = {};
    auto only = [](const std::vector<uint32_t>& all, uint32_t a, uint32_t b) {
        return std::all_of(all.begin(), all.end(), [&](uint32_t p) { return p == a || p == b; });
    };
    auto taken = [](NativeBitmap* b) {
        std::vector<uint32_t> all;
        g->CopyPixels(b, &all);
        g->Free(b);
        return all;
    };
    const std::function<void(int)> loops[8] = {
        [&](int i) {  // loads
            const size_t file = static_cast<size_t>(i) % files.size();
            if (decoded(files[file]) != whole[file]) ++wrong[0];
        },
        [&](int i) {  // loads thumbnails
            const size_t file = static_cast<size_t>(i) % files.size();
            if (decoded(files[file], nullptr, 300, 225) != quarter[file]) ++wrong[1];
        },
        [&](int i) {  // saves what is drawn into
            std::string e;
            const Bytes png = g->Encode(shared.b, 1, 100, &e);
            const std::vector<uint32_t> saved = decoded(png);
            if (saved.size() != kWidth * kHeight || !only(saved, kRed, kGreen)) ++wrong[2];
            if (i % 8 == 0 && decoded(g->Encode(canvas.b, 1, 100, &e)) != pixels) ++wrong[2];
        },
        [&](int i) {  // copies it, sometimes scaled
            std::string e;
            const int part = i % 3 == 0 ? 2 : 1;
            NativeBitmap* b = g->Copy(shared.b, 0, 0, kWidth, kHeight, kWidth / part, kHeight / part, false, &e);
            if (!b || !only(taken(b), kRed, kGreen)) ++wrong[3];
        },
        [&](int i) {  // draws into the upper half
            DrawState s;
            s.clip[2] = kWidth;
            s.clip[3] = kHalf;
            const uint32_t color = i % 2 ? kRed : kGreen;
            g->DrawRect(shared.b, s, 0, 0, kWidth, kHalf, 0, 0, paint(color));
            Canvas other(kWidth, kHalf);
            other.bitmap(shared, {0, 0, kWidth, kHalf}, {0, 0, kWidth, kHalf});
            if (shared.at(i % kWidth, i % kHalf) != color || other.at(i % kWidth, i % kHalf) != color) ++wrong[4];
        },
        [&](int i) {  // writes the lower half
            const std::vector<uint32_t> half(kWidth * kHalf, i % 2 ? kRed : kGreen);
            std::vector<uint32_t> back(half.size());
            if (!g->SetPixels(shared.b, 0, kHalf, kWidth, kHalf, half.data(), kWidth) ||
                !g->GetPixels(shared.b, 0, kHalf, kWidth, kHalf, back.data(), kWidth) || back != half)
                ++wrong[5];
        },
        [&](int i) {  // resizes and frees what the last one reads
            std::string e;
            NativeBitmap* b = g->CreateBitmap(331, 97, true, &e);
            g->EraseColor(b, kBlue);
            doomed = b;
            std::this_thread::yield();
            if (i % 2 && !g->Resize(b, 97, 331, kBlue, &e)) ++wrong[6];
            g->Free(b);
        },
        [&](int i) {
            NativeBitmap* b = doomed;
            if (!b) return;
            std::string e;
            // What got its address since is of another size, or not filled yet.
            const std::vector<uint32_t> read = i % 2 ? decoded(g->Encode(b, 1, 100, &e)) : std::vector<uint32_t>();
            NativeBitmap* copy = g->Copy(b, 0, 0, 97, 97, 97, 97, false, &e);
            if (read.size() == 331 * 97 && !only(read, kBlue, 0)) ++wrong[7];
            if (copy && g->Width(copy) != 97) ++wrong[7];
            if (copy) g->Free(copy);
        },
    };
    std::vector<std::thread> threads;
    // With one lock, nobody may free a bitmap that another thread is about to use.
    const int count = g->parallel_images ? 8 : 6;
    for (int t = 0; t < count; ++t) {
        threads.emplace_back([&, t] {
            // 0 to 3 count, the others go on until those are done.
            for (int i = 0; t < 4 ? i < 40 : !stop; ++i) loops[t](i);
        });
    }
    for (size_t t = 0; t < threads.size(); ++t) {
        if (t == 4) stop = true;
        threads[t].join();
    }
    for (const std::atomic<int>& found : wrong) CHECK(found == 0);
}

struct Random {
    uint64_t state;
    // 0 to `below` - 1.
    int operator()(int below) {
        uint64_t v = state += 0x9e3779b97f4a7c15u;
        v = (v ^ v >> 30) * 0xbf58476d1ce4e5b9u;
        v = (v ^ v >> 27) * 0x94d049bb133111ebu;
        return static_cast<int>((v ^ v >> 31) % static_cast<uint64_t>(below));
    }
};

// Large images never exceed what may be in work at once, those above the
// budget are alone, and everyone gets a turn while others keep coming.
static void test_turns() {
    static std::atomic<size_t> budget;
    budget = 10 * ImageTurns::kSmall;
    ImageTurns turns(3, [] { return budget.load(); });
    std::atomic<int> wrong{0}, count{0}, alone{0}, small{0};
    std::atomic<size_t> total{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            Random random{static_cast<uint64_t>(t)};
            // Two threads always want more than there is; the others keep on until those are done.
            for (int i = 0; t < 2 ? i < 100 : !stop; ++i) {
                const size_t pixels = t == 0 ? ImageTurns::kAlone : ImageTurns::kSmall * static_cast<size_t>(t == 1 ? 11 : 2 + random(6));
                const ImageTurns::Turn turn(&turns, pixels);
                const bool only = pixels > 10 * ImageTurns::kSmall;
                const size_t now = total += only ? 0 : pixels;
                if (++count > 3 || now > 10 * ImageTurns::kSmall || (only && count != 1) || (!only && alone != 0)) ++wrong;
                if (only) ++alone;
                const ImageTurns::Turn icon(&turns, ImageTurns::kSmall), none(nullptr, ImageTurns::kAlone);  // no waiting
                ++small;
                std::this_thread::yield();
                if (only) --alone;
                --count;
                total -= only ? 0 : pixels;
                if (t == 2 && i % 16 == 0) budget = ImageTurns::kSmall * static_cast<size_t>(1 + random(10));  // memory gets short
            }
        });
    }
    for (size_t t = 0; t < threads.size(); ++t) {
        if (t == 2) stop = true;
        threads[t].join();
    }
    CHECK(wrong == 0 && count == 0 && total == 0 && small >= 200);
}

// Every thread makes its own random sequence of calls for pictures of its own
// and compares them with a plain model of the pixels. All threads replace,
// resize, draw into, save and copy the `common` pictures at the same time, of
// which each has only colours of its own.
static uint64_t first_seed = 1;
static int seeds = 2;

class RandomThread {
public:
    static constexpr int kCommon = 5;
    struct Place {
        std::atomic<NativeBitmap*> bitmap{nullptr};
        std::atomic<int> freed{0};  // so many are about to be freed, or are
    };
    using Common = Place[kCommon];

    RandomThread(uint64_t seed, const Photo& photo, Common& common) : random_{seed}, photo_(photo), common_(common) {}
    ~RandomThread() {
        for (Picture& p : own_)
            if (p.b) g->Free(p.b);
    }
    void run(int steps) {
        for (int i = 0; i < steps && !wrong_; ++i) {
            const int what = random_(20);
            if (random_(16) == 0) std::thread([&] { step(what); }).join();  // on a thread that ends right after
            else step(what);
            if (wrong_) std::printf("random-threads: wrong after step %d, kind %d\n", i, what);
        }
        for (Picture& p : own_) compare(p);
    }
    bool wrong() const { return wrong_; }

    // Colours of common picture `which`.
    static uint32_t color(int which, int shade) { return kBlack | static_cast<uint32_t>((which + 1) * 0x282828 + shade); }

private:
    struct Picture {
        NativeBitmap* b = nullptr;
        int w = 0, h = 0;
        std::vector<uint32_t> pixels;  // opaque or empty
    };

    void check(bool right) { wrong_ |= !right; }
    uint32_t any_color() { return random_(8) ? kBlack | static_cast<uint32_t>(random_(1 << 24)) : 0; }
    static DrawState all(int w, int h) {
        DrawState s;
        s.clip[2] = w;
        s.clip[3] = h;
        return s;
    }
    void size(int* w, int* h) {
        const bool large = random_(12) == 0;  // waits for its turn
        *w = large ? 1100 + random_(200) : 1 + random_(200);
        *h = large ? 960 + random_(60) : 1 + random_(200);
    }
    void take(Picture& p, NativeBitmap* b, int w, int h, std::vector<uint32_t> pixels) {
        if (p.b) g->Free(p.b);
        p = {b, w, h, std::move(pixels)};
        check(b != nullptr);
        if (b) compare(p);
        else p = {};
    }
    void compare(const Picture& p) {
        std::vector<uint32_t> stored;
        if (p.b) check(g->CopyPixels(p.b, &stored) && stored == p.pixels && g->Width(p.b) == p.w && g->Height(p.b) == p.h);
    }
    void step(int what) {
        if (what >= 13) return step_common(what);
        Picture& p = own_[random_(4)];
        std::string e;
        if (!p.b || what == 0) {
            int w, h;
            size(&w, &h);
            NativeBitmap* b = g->CreateBitmap(w, h, true, &e);
            return take(p, b, w, h, std::vector<uint32_t>(static_cast<size_t>(w) * h));
        }
        // A part of it.
        const int x = random_(p.w), y = random_(p.h), w = 1 + random_(p.w - x), h = 1 + random_(p.h - y);
        const auto at = [&](std::vector<uint32_t>& pixels, int col, int row) -> uint32_t& { return pixels[static_cast<size_t>(row) * p.w + col]; };
        std::vector<uint32_t> part(static_cast<size_t>(w) * h);
        const auto cut_out = [&] {
            for (int row = 0; row < h; ++row) std::copy_n(&at(p.pixels, x, y + row), w, part.data() + static_cast<size_t>(row) * w);
        };
        const uint32_t c = any_color();
        Picture& other = own_[random_(4)];
        switch (what) {
            case 1:
                check(g->EraseColor(p.b, c));
                std::fill(p.pixels.begin(), p.pixels.end(), c);
                break;
            case 2:
            case 3:
                for (uint32_t& v : part) v = any_color();
                check(g->SetPixels(p.b, x, y, w, h, part.data(), w));
                for (int row = 0; row < h; ++row) std::copy_n(part.data() + static_cast<size_t>(row) * w, w, &at(p.pixels, x, y + row));
                break;
            case 4:
            case 5:
                g->DrawRect(p.b, all(p.w, p.h), static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + w), static_cast<float>(y + h), 0, 0, paint(c | kBlack));
                for (int row = 0; row < h; ++row) std::fill_n(&at(p.pixels, x, y + row), w, c | kBlack);
                break;
            case 6: {
                std::vector<uint32_t> read(part.size());
                cut_out();
                check(g->GetPixels(p.b, x, y, w, h, read.data(), w) && read == part);
                break;
            }
            case 7: {
                cut_out();
                NativeBitmap* copy = g->Copy(p.b, x, y, w, h, w, h, random_(2) != 0, &e);
                take(other, copy, w, h, std::move(part));
                break;
            }
            case 8:
            case 9: {
                const Bytes png = g->Encode(p.b, 1, 100, &e);
                NativeBitmap* back = g->Decode(png, 0, 0, &e);
                take(other, back, p.w, p.h, std::vector<uint32_t>(p.pixels));
                break;
            }
            case 10: {
                int to_w, to_h;
                size(&to_w, &to_h);
                check(g->Resize(p.b, to_w, to_h, c, &e));
                p = {p.b, to_w, to_h, std::vector<uint32_t>(static_cast<size_t>(to_w) * to_h, c)};
                compare(p);
                break;
            }
            default: {
                const size_t file = static_cast<size_t>(random_(static_cast<int>(photo_.files.size())));
                if (what == 11) check(decoded(photo_.files[file]) == photo_.whole[file]);
                else check(decoded(photo_.files[file], nullptr, 300, 225) == photo_.quarter[file]);
            }
        }
    }
    // With one lock nobody may use a bitmap that another thread may free: whoever uses it takes it away.
    void step_common(int what) {
        std::string e;
        const int which = random_(kCommon), shade = random_(8);
        std::atomic<NativeBitmap*>& place = common_[which].bitmap;
        const auto free = [&](NativeBitmap* b) { ++common_[which].freed, g->Free(b); };
        const bool parallel = Graphics::parallel_images;
        if (what == 13) {
            if (parallel && random_(4) == 0) Graphics::failures_to_test = 1 + random_(3);
            int w, h;
            size(&w, &h);
            NativeBitmap* fresh = g->CreateBitmap(w, h, true, &e);
            g->EraseColor(fresh, color(which, shade));
            if (NativeBitmap* old = place.exchange(fresh)) free(old);
        } else if (what <= 15) {
            NativeBitmap* mine = place.exchange(nullptr);
            if (!mine) return;
            if (what == 14) {
                int w, h;
                size(&w, &h);
                check(g->Resize(mine, w, h, color(which, shade), &e));
            } else {
                const int w = g->Width(mine), h = g->Height(mine), x = random_(w), y = random_(h);
                g->DrawRect(mine, all(w, h), 0, 0, static_cast<float>(w), static_cast<float>(y + 1), 0, 0, paint(color(which, shade)));
                uint32_t pixel = 0;
                check(g->GetPixels(mine, x, y, 1, 1, &pixel, 1) && pixel == color(which, shade));
            }
            NativeBitmap* none = nullptr;
            if (!place.compare_exchange_strong(none, mine)) free(mine);
        } else {
            const int freed = common_[which].freed;
            NativeBitmap* b = parallel ? place.load() : place.exchange(nullptr);
            if (!b) return;
            std::vector<uint32_t> seen;
            if (what <= 17) {
                seen = decoded(g->Encode(b, 1, 100, &e));
            } else {
                const int w = 1 + random_(150), h = 1 + random_(150), part = 1 + random_(2);
                if (NativeBitmap* copy = g->Copy(b, 0, 0, w, h, w * part, h * part, false, &e)) {
                    check(g->CopyPixels(copy, &seen) && seen.size() == static_cast<size_t>(w * part) * (h * part));
                    g->Free(copy);
                }
            }
            // Freed meanwhile: it may have been a picture of any thread that got the address.
            if (common_[which].freed == freed) {
                check(!seen.empty() || (what > 17 && e == "bitmap region out of range"));
                // Resize empties it before it fills it.
                for (const uint32_t p : seen) check(p == 0 || p >> 3 == color(which, 0) >> 3);
            }
            if (!parallel) {
                NativeBitmap* none = nullptr;
                if (!place.compare_exchange_strong(none, b)) free(b);
            }
        }
    }

    Random random_;
    const Photo& photo_;
    Common& common_;
    Picture own_[4];
    bool wrong_ = false;
};

static void test_random_threads() {
    const Photo photo;
    static int retries;
    retries = 0;
    Graphics::on_retry = [](const char*) { ++retries; };
    for (uint64_t seed = first_seed; seed < first_seed + static_cast<uint64_t>(seeds); ++seed) {
        RandomThread::Common common;
        std::vector<std::unique_ptr<RandomThread>> work;
        std::vector<std::thread> threads;
        for (uint64_t t = 0; t < 8; ++t) work.push_back(std::make_unique<RandomThread>(seed << 8 | t, photo, common));
        for (const auto& w : work) threads.emplace_back([&w] { w->run(100); });
        for (std::thread& t : threads) t.join();
        const bool wrong = std::any_of(work.begin(), work.end(), [](const auto& w) { return w->wrong(); });
        CHECK(!wrong);
        for (RandomThread::Place& place : common)
            if (place.bitmap) g->Free(place.bitmap);
        if (wrong) {
            std::printf("random-threads: seed %llu\n", static_cast<unsigned long long>(seed));
            break;
        }
    }
    Graphics::on_retry = nullptr;
    Graphics::failures_to_test = 0;
    CHECK(retries == (Graphics::parallel_images ? 1 : 0));  // one line in the log for all of them
}

// The collector frees bitmaps when every thread that drew is gone. On Windows
// the system's image library must still be there then.
static int late_free() {
    std::vector<NativeBitmap*> bitmaps;
    std::thread([&] {
        std::string error;
        g = Graphics::Get(&error);
        for (int i = 0; g && i < 100; ++i) bitmaps.push_back(g->CreateBitmap(1024, 512, true, &error));
    }).join();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    for (NativeBitmap* b : bitmaps) g->Free(b);
    std::printf("late free: %zu bitmaps\n", bitmaps.size());
    return bitmaps.size() == 100 ? 0 : 1;
}

// An app that ends while other threads load, save, copy and draw.
static int exit_busy() {
    std::string error;
    g = Graphics::Get(&error);
    if (!g) return 1;
    const Photo& photo = *new Photo;  // stays: the threads use it to the end
    static std::atomic<int> done{0};
    for (int t = 0; t < 8; ++t) {
        std::thread([&photo, t] {
            std::string e;
            const Canvas& canvas = *new Canvas(400, 300, kRed);
            for (;; ++done) {
                if (t % 4 == 0) decoded(photo.files[1], nullptr, 300, 225);
                if (t % 4 == 1) g->Encode(t == 1 ? photo.canvas.b : canvas.b, t / 5, 90, &e);
                if (t % 4 == 2) g->Free(g->Copy(photo.canvas.b, 0, 0, 1200, 900, 1200, 900, false, &e));
                if (t % 4 == 3) g->DrawRect(canvas.b, canvas.s, 0, 0, 400, 300, 0, 0, paint(kGreen));
            }
        }).detach();
    }
    while (done < 40) std::this_thread::yield();
    std::printf("exit busy\n");
    return 0;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash loses nothing
    static const struct {
        const char* name;
        void (*run)();
        bool basic;  // in every implementation
    } tests[] = {
        {"bitmaps", test_bitmaps, true},
#ifdef _WIN32
        {"keep-even", test_keep_even, false},
#endif
        {"pixels", test_pixels, true},
        {"half-floats", test_half_floats, true},
        {"one-pass", test_one_pass, true},
        {"clear", test_clear, true},
        {"rects", test_rects, true},
        {"clip", test_clip, true},
        {"scale", test_scale, true},
        {"rotation", test_rotation, false},
        {"round-rects", test_round_rects, false},
        {"strokes", test_strokes, false},
        {"lines", test_lines, false},
        {"ovals", test_ovals, false},
        {"arcs", test_arcs, false},
        {"paths", test_paths, false},
        {"miters", test_miters, false},
        {"linear-gradients", test_linear_gradients, false},
        {"radial-gradients", test_radial_gradients, false},
        {"gradient-shapes", test_gradient_shapes, false},
        {"draw-bitmap", test_draw_bitmap, true},
        {"filter", test_filter, true},
        {"turned-bitmaps", test_turned_bitmaps, false},
        {"copy", test_copy, true},
        {"decode-png", test_decode_png, true},
        {"encode-png", test_encode_png, true},
        {"jpeg", test_jpeg, false},
        {"font-metrics", test_font_metrics, true},
        {"text-widths", test_text_widths, true},
        {"fonts", test_fonts, false},
        {"text-ink", test_text_ink, true},
        {"text-shapes", test_text_shapes, false},
        {"color-filters", test_color_filters, true},
#ifdef _WIN32  // the other renderers paint the plain colour
        {"bitmap-shaders", test_bitmap_shaders, false},
        {"clip-paths", test_clip_paths, false},
#endif
        {"threads", test_threads, true},
        {"busy-threads", test_busy_threads, true},
        {"turns", test_turns, true},
        {"random-threads", test_random_threads, true},
    };
    bool basic = false;
#ifdef _WIN32
    Graphics::parallel_images = true;
#endif
    std::vector<std::string> names;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--basic") basic = true;
        else if (argument == "--one-lock") Graphics::parallel_images = false;
        else if (argument == "--late-free") return late_free();
        else if (argument == "--exit-busy") return exit_busy();
        else if (argument == "--seeds" && i + 2 < argc) first_seed = std::strtoull(argv[++i], nullptr, 10), seeds = std::atoi(argv[++i]);
        else if (argument == "--out" && i + 1 < argc) out_folder = argv[++i];
        else if (!argument.empty()) names.push_back(argument);
    }
    if (!out_folder.empty()) std::filesystem::create_directories(out_folder);
    std::string error;
    g = Graphics::Get(&error);
    if (!g) {
        std::printf("no graphics: %s\n", error.c_str());
        return 1;
    }
    int run = 0;
    for (const auto& test : tests) {
        if (!names.empty() && std::find(names.begin(), names.end(), test.name) == names.end()) continue;
        if (basic && !test.basic) {
            std::printf("skipped: %s\n", test.name);
            continue;
        }
        current = test.name;
        pictures = 0;
        const int before = failures;
        test.run();
        ++run;
        std::printf("%s: %s\n", failures == before ? "ok" : "FAILED", test.name);
    }
    std::printf("canvas test: %d tests, %d failures\n", run, failures);
    return failures || !run ? 1 : 0;
}
