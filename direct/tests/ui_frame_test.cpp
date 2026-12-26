// The picture of the app's views when only what differs from the frame before is
// drawn (src/hle/ui_frame.h), compared with one that is drawn as a whole: random
// frames of all kinds of calls, of which some change, come or go.
//
//   ui_frame_test [seed [frames]]

#include "../src/hle/ui_frame.h"
#include "../src/log.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace axrb {  // log.h
void log_write(LogLevel, const char*, const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::printf("\n");
}
}  // namespace axrb

using namespace arun::fw;
using axrb::hle::DrawCall;
using axrb::hle::Rect;
using axrb::hle::UiFrame;

static int failures = 0;
#define CHECK(x) \
    do { \
        if (!(x)) ++failures, std::printf("FAILED line %d: %s\n", __LINE__, #x); \
    } while (0)

static Graphics* g;
static std::mt19937 random_bits;
static int number(int from, int to) { return std::uniform_int_distribution<int>(from, to)(random_bits); }
static bool one_in(int n) { return number(1, n) == 1; }
static float place(int from, int to) { return static_cast<float>(number(from, to)) + (one_in(2) ? static_cast<float>(number(0, 99)) / 100 : 0); }

static NativeBitmap* bitmap(int width, int height) {
    std::string error;
    NativeBitmap* b = g->CreateBitmap(width, height, !one_in(4), &error);
    CHECK(b);
    return b;
}

static void fill(NativeBitmap* b) {
    const int width = g->Width(b), height = g->Height(b);
    std::vector<uint32_t> pixels(static_cast<size_t>(width) * height);
    for (uint32_t& p : pixels) p = random_bits();
    g->SetPixels(b, 0, 0, width, height, pixels.data(), width);
}

static int width, height, modes_in = 3;
static bool edges;  // in this run: small shapes, most of them where the clip paths end
static std::vector<NativeBitmap*> images;

static DrawCall clear(uint32_t color, bool replaces) {
    DrawCall c;
    c.state.clip[2] = width, c.state.clip[3] = height;
    c.paint.color = color;
    c.state.mode = replaces ? axrb::hle::kSrc : axrb::hle::kSrcOver;
    return c;
}

static void take_source(DrawCall& c) {
    c.has_source = true;
    c.source = images[static_cast<size_t>(number(0, static_cast<int>(images.size()) - 1))];
    c.generation = g->Generation(c.source);
    c.source_alpha = g->HasAlpha(c.source);
}

// Clips to one path or two, of this run. Many calls have the same, and some begin with that of others.
static std::vector<std::vector<float>> clips;
static void add_path(std::vector<float>& to, const float* outer) {
    const float l = static_cast<float>(number(static_cast<int>(outer[0]), static_cast<int>(outer[2]) - 1)), t = static_cast<float>(number(static_cast<int>(outer[1]), static_cast<int>(outer[3]) - 1));
    const float r = static_cast<float>(number(static_cast<int>(l) + 1, static_cast<int>(outer[2]))), b = static_cast<float>(number(static_cast<int>(t) + 1, static_cast<int>(outer[3])));
    if (one_in(4)) {  // a group
        static float group;
        to.insert(to.end(), {8, l, t, r, b, 2, place(0, 1), ++group});
        return;
    }
    const float x = (l + r) / 2, y = (t + b) / 2;
    std::vector<float> path = {0, x, t};
    if (one_in(2)) path.insert(path.end(), {2, r, t, r, y, 2, r, b, x, b, 2, l, b, l, y, 2, l, t, x, t, 4});
    else path.insert(path.end(), {1, r, b, 1, l, y - 3.3f, 1, r, y + 2.6f, 1, l, b, 4});
    to.insert(to.end(), {static_cast<float>(number(0, 7)), l, t, r, b, static_cast<float>(path.size())});
    to.insert(to.end(), path.begin(), path.end());
}
static void make_clips() {
    const float all[4] = {0, 0, static_cast<float>(width), static_cast<float>(height)};
    clips.assign(4, {});
    for (std::vector<float>& c : clips) {
        if (&c == &clips[3]) c = clips[2];  // the same, and one more
        add_path(c, &c == &clips[3] ? c.data() + 1 : all);
    }
}
static void clip_to(axrb::hle::State& s, const std::vector<float>& paths) {
    s.clip_paths = paths;
    for (size_t at = 0; at < paths.size(); at += 6 + static_cast<size_t>(paths[at + 5]))
        for (int i = 0; i < 4; ++i) s.clip[i] = i < 2 ? std::max(s.clip[i], static_cast<int>(paths[at + 1 + i])) : std::min(s.clip[i], static_cast<int>(paths[at + 1 + i]));
}

static DrawCall any_call() {
    DrawCall c;
    c.kind = static_cast<DrawCall::Kind>(number(0, 7));
    DrawState& s = c.state;
    // A view's clip, or the whole window.
    if (one_in(4)) {
        s.clip[2] = width, s.clip[3] = height;
    } else {
        s.clip[0] = number(-20, width), s.clip[1] = number(-20, height);
        s.clip[2] = s.clip[0] + number(1, width / 2), s.clip[3] = s.clip[1] + number(1, height / 2);
        s.m[4] = static_cast<float>(s.clip[0]), s.m[5] = static_cast<float>(s.clip[1]);
    }
    if (one_in(4)) {  // turned, scaled, or both
        const float angle = place(0, 6), size = place(1, 200) / 60;
        s.m[0] = std::cos(angle) * size, s.m[1] = std::sin(angle) * size, s.m[2] = -s.m[1], s.m[3] = s.m[0] * (one_in(3) ? -1 : 1);
    }
    if (one_in(4)) s.alpha = place(0, 1) / 2;
    if (one_in(modes_in)) c.state.mode = number(0, 28);
    static size_t last;
    if (one_in(3)) last = static_cast<size_t>(number(0, 7));
    if (edges) {
        const uint32_t mode = c.state.mode;
        c = DrawCall{.kind = DrawCall::kRect, .numbers = {static_cast<float>(number(0, width)), static_cast<float>(number(0, height))}};
        c.state.mode = mode, c.state.clip[2] = width, c.state.clip[3] = height;
        c.numbers[2] = c.numbers[0] + static_cast<float>(number(5, 40)), c.numbers[3] = c.numbers[1] + static_cast<float>(number(5, 40));
        c.paint.color = random_bits() | 0xff000000u;
    }
    if (last < clips.size()) clip_to(c.state, clips[last]);
    if (edges) return c;
    for (int i = 0; i < 4; ++i) c.numbers[i] = place(-10, i & 1 ? height / 2 : width / 2);
    c.numbers[4] = place(0, 20), c.numbers[5] = place(0, 20);
    c.paint.color = random_bits() | (one_in(2) ? 0xff000000u : 0);
    c.paint.flags = number(0, 1) | number(0, 2) << kPaintStyleShift | number(0, 2) << kPaintCapShift | number(0, 2) << kPaintJoinShift;
    c.paint.stroke_width = one_in(3) ? 0 : place(0, 12);
    c.flag = one_in(2);
    if (c.kind != DrawCall::kClear && c.kind != DrawCall::kBitmap && one_in(5)) {  // a gradient from one side to the other
        const uint32_t colors[2] = {random_bits(), random_bits()};
        c.shader = {1, static_cast<float>(number(0, 2)), 2, 1, 0, 0, 1, 0, 0, 0, 0, place(5, 100), place(0, 100), 0, 0, 0, 1};
        std::memcpy(&c.shader[13], colors, sizeof colors);
    } else if (c.kind != DrawCall::kClear && c.kind != DrawCall::kBitmap && one_in(5)) {  // or a bitmap
        c.shader = {3, static_cast<float>(number(0, 2)), static_cast<float>(number(0, 2)), place(1, 3), 0, 0, place(1, 3), place(-20, 20), place(-20, 20), static_cast<float>(number(0, 1))};
        take_source(c);
    }
    switch (c.kind) {
        case DrawCall::kArc: c.numbers[4] = place(0, 360), c.numbers[5] = place(-400, 400); break;
        case DrawCall::kPath:
            c.path = {0, place(0, 100), place(0, 100)};
            for (int i = number(1, 5); i > 0; --i) c.path.insert(c.path.end(), {1, place(0, 100), place(0, 100)});
            c.path.insert(c.path.end(), {2, place(0, 100), place(0, 100), place(0, 100), place(0, 100), 4});
            break;
        case DrawCall::kBitmap:
            take_source(c);
            for (int i = 4; i < 8; ++i) c.numbers[i] = place(-10, 100);
            c.numbers[0] = c.numbers[1] = 0, c.numbers[2] = place(1, 40), c.numbers[3] = place(1, 40);
            c.alpha = number(0, 255);
            break;
        case DrawCall::kText:
            for (int i = number(0, 20); i > 0; --i) c.text += static_cast<char16_t>(one_in(10) ? number(0x300, 0x36f) : number(0x20, 0x17f));
            c.font = {place(5, 40), number(1, 9) * 100, number(0, 2), one_in(3)};
            if (one_in(5)) c.paint.flags |= kPaintUnderline;
            break;
        default: break;
    }
    return c;
}

// A call, or a layer with what is drawn in it: Canvas.saveLayer makes a bitmap in every frame, and restore draws and frees it.
struct Step {
    DrawCall call;
    std::vector<DrawCall> inside;
    bool layer = false;
};
static bool layers;  // in this run: a frame with one is drawn as a whole, which would leave the others untried
static Step any_step() {
    Step step{any_call(), {}, layers && one_in(12)};
    if (!step.layer) return step;
    DrawCall& c = step.call;
    const int mode = one_in(2) ? axrb::hle::kSrcOver : number(0, 17), l = number(0, width - 1), top = number(0, height - 1);
    const int w = number(1, width - l), h = number(1, height - top);
    c = DrawCall{.kind = DrawCall::kBitmap, .flag = true, .numbers = {0, 0, static_cast<float>(w), static_cast<float>(h), static_cast<float>(l), static_cast<float>(top), static_cast<float>(l + w), static_cast<float>(top + h)}};
    c.state.clip[0] = l, c.state.clip[1] = top, c.state.clip[2] = l + w, c.state.clip[3] = top + h;
    c.state.mode = mode;
    c.alpha = one_in(2) ? 255 : number(0, 255);
    for (int i = number(0, 4); i > 0; --i) step.inside.push_back(any_call());
    return step;
}

static int64_t rounded = 0;
static int apart(uint32_t a, uint32_t b) {
    int most = 0;
    for (int shift = 0; shift < 32; shift += 8) most = std::max(most, std::abs(static_cast<int>(a >> shift & 0xff) - static_cast<int>(b >> shift & 0xff)));
    return most;
}

static std::vector<uint32_t> pixels_of(NativeBitmap* b) {
    std::vector<uint32_t> pixels;
    CHECK(g->CopyPixels(b, &pixels));
    return pixels;
}

static void test_random(unsigned seed, int frames) {
    random_bits.seed(seed);
    edges = seed > 200;
    layers = seed % 4 == 0 && !edges;
    width = edges ? 90 : number(50, 400), height = edges ? 70 : number(50, 300);
    NativeBitmap *const target = bitmap(width, height), *const whole = bitmap(width, height);
    g->SetHasAlpha(target, true), g->SetHasAlpha(whole, true);
    for (int i = 0; i < 4; ++i) images.push_back(bitmap(number(1, 40), number(1, 40))), fill(images.back());
    UiFrame frame(UiFrame::Mode::kOn);
    frame.open(g, target);
    if (seed % 3 || edges) make_clips(); else clips.clear();
    modes_in = seed % 2 ? 3 : 12;  // each of them ends what clip paths mix as one
    std::vector<Step> scene;
    for (int i = edges ? 40 : number(0, 30); i > 0; --i) scene.push_back(any_step());
    std::vector<uint32_t> before;
    double drawn = 0;
    int same = 0;
    for (int n = 0; n < frames; ++n) {
        // What an app does between two frames.
        for (int changes = one_in(4) ? 0 : edges ? 1 : number(1, 3); changes > 0; --changes) {
            const size_t at = static_cast<size_t>(number(0, static_cast<int>(scene.size())));
            switch (number(0, 6)) {
                case 0: scene.insert(scene.begin() + static_cast<ptrdiff_t>(at), any_step()); break;
                case 1: if (at < scene.size()) scene.erase(scene.begin() + static_cast<ptrdiff_t>(at)); break;
                case 2: if (at < scene.size()) scene[at] = any_step(); break;
                case 3: if (at < scene.size()) scene[at].call.state.m[4] += place(-9, 9); break;
                case 4: if (at < scene.size()) (scene[at].inside.empty() ? scene[at].call : scene[at].inside[0]).paint.color = random_bits(); break;
                case 5: {
                    NativeBitmap* const b = images[static_cast<size_t>(number(0, 3))];
                    frame.before_change(b);
                    fill(b);
                    break;
                }
                case 6: if (at < scene.size() && !clips.empty()) clip_to(scene[at].call.state, one_in(3) ? std::vector<float>() : clips[static_cast<size_t>(number(0, 3))]); break;
            }
        }
        if (one_in(40)) frame.restart();
        const bool clears = !one_in(30);
        std::vector<Step> steps;
        if (clears) steps.push_back({clear(0xff000000u, one_in(2)), {}});
        steps.insert(steps.end(), scene.begin(), scene.end());
        const auto as_it_is = [](DrawCall& c) {
            if (!c.has_source) return;
            if (std::find(images.begin(), images.end(), c.source) == images.end()) take_source(c);
            c.generation = g->Generation(c.source);
            c.source_alpha = g->HasAlpha(c.source);
        };
        for (Step& step : steps) {
            DrawCall& c = step.call;
            NativeBitmap* layer = nullptr;
            if (step.layer) {
                std::string error;
                layer = g->CreateBitmap(static_cast<int>(c.numbers[2]), static_cast<int>(c.numbers[3]), true, &error);
                for (DrawCall& inner : step.inside) {
                    as_it_is(inner);
                    frame.draw(*g, layer, DrawCall(inner));
                }
                c.has_source = true;
                c.source = layer;
                c.generation = g->Generation(layer);
                c.source_alpha = true;
            } else {
                as_it_is(c);
            }
            // The one at a time is what the canvas gets without any of this.
            c.draw(*g, whole, c.state);
            // One with a mode ends what is mixed as one, also if it draws nothing.
            if (uint32_t pixel; c.state.mode != axrb::hle::kSrcOver) g->GetPixels(whole, 0, 0, 1, 1, &pixel, 1);
            frame.draw(*g, target, DrawCall(c));
            if (layer) {
                frame.before_change(layer, true);
                g->Free(layer);
                c.source = nullptr;
            }
            if (one_in(300)) {  // a bitmap that has been drawn changes, or is gone, before the frame is shown
                NativeBitmap*& b = images[static_cast<size_t>(number(0, 3))];
                const bool gone = one_in(2);
                frame.before_change(b, gone);
                if (gone) g->Free(b), b = bitmap(number(1, 40), number(1, 40));
                fill(b);
            }
        }
        const Rect part = frame.finish();
        const std::vector<uint32_t> got = pixels_of(target), wanted = pixels_of(whole);
        // Direct2D rounds the last bit of a scaled bitmap or a smooth edge by where the
        // clip begins. That never adds up: a new pixel starts with the background. An overlay doubles it.
        int rounding = 1;
        for (const Step& step : steps) {
            if (step.call.state.mode == axrb::hle::kOverlay) rounding *= 2;
            for (const DrawCall& c : step.inside)
                if (c.state.mode == axrb::hle::kOverlay) rounding *= 2;
        }
        rounding = std::min(rounding, 8);
        for (size_t i = 0; i < got.size(); ++i) {
            if (got[i] == wanted[i]) continue;
            ++rounded;
            if (apart(got[i], wanted[i]) <= rounding) continue;
            ++failures;
            std::printf("FAILED seed %u, frame %d, %d,%d to %d,%d of %dx%d: %08x instead of %08x at %d,%d\n", seed, n, part.left, part.top, part.right, part.bottom,
                        width, height, got[i], wanted[i], static_cast<int>(i) % width, static_cast<int>(i) / width);
            break;
        }
        // What is said to be new is all that is.
        if (!before.empty())
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    if (x < part.left || x >= part.right || y < part.top || y >= part.bottom)
                        if (got[static_cast<size_t>(y) * width + x] != before[static_cast<size_t>(y) * width + x]) {
                            ++failures;
                            std::printf("FAILED seed %u, frame %d: %d,%d changed outside of %d,%d to %d,%d\n", seed, n, x, y, part.left, part.top, part.right, part.bottom);
                            y = height;
                            break;
                        }
        before = got;
        drawn += static_cast<double>(part.width()) * part.height() / width / height;
        same += part.width() == 0;
    }
    frame.close();
    for (NativeBitmap* b : images) g->Free(b);
    images.clear();
    g->Free(target), g->Free(whole);
    static double all_drawn = 0;
    static int all_frames = 0, all_same = 0;
    all_drawn += drawn, all_frames += frames, all_same += same;
    if (seed % 20 == 0) std::printf("%d frames: %.0f %% of their pixels drawn, %d with nothing new, %lld pixels rounded otherwise\n", all_frames, 100 * all_drawn / all_frames, all_same, static_cast<long long>(rounded));
}

// The part that is new is no larger than need be.
static void test_part() {
    width = 300, height = 200;
    NativeBitmap* const target = bitmap(width, height);
    UiFrame frame(UiFrame::Mode::kOn);
    frame.open(g, target);
    const auto show = [&](const std::vector<DrawCall>& calls) {
        frame.draw(*g, target, clear(0xff000000u, false));
        for (const DrawCall& c : calls) frame.draw(*g, target, DrawCall(c));
        return frame.finish();
    };
    DrawCall label, box;
    label.kind = DrawCall::kText;
    label.text = u"12:34";
    label.numbers[1] = 20;
    label.state.clip[0] = 10, label.state.clip[1] = 20, label.state.clip[2] = 70, label.state.clip[3] = 50;
    label.state.m[4] = 10, label.state.m[5] = 20;
    box.kind = DrawCall::kRect;
    box.state.clip[2] = width, box.state.clip[3] = height;
    box.numbers[0] = 100, box.numbers[1] = 100, box.numbers[2] = 110, box.numbers[3] = 110;
    CHECK((show({label, box}) == Rect{0, 0, width, height}));
    CHECK((show({label, box}) == Rect{}));
    label.text = u"12:35";
    CHECK((show({label, box}) == Rect{10, 20, 70, 50}));
    box.numbers[0] += 5, box.numbers[2] += 5;  // from 100 to 115
    CHECK((show({label, box}) == Rect{99, 99, 116, 111}));
    CHECK((show({label}) == Rect{104, 99, 116, 111}));
    CHECK((show({box, label}) == Rect{104, 99, 116, 111}));
    frame.restart();
    CHECK((show({box, label}) == Rect{0, 0, width, height}));
    // Within a clip path only what changes is new. All of the path is if a call comes between two within it, or goes.
    DrawCall small = box, large = box, other = box;
    std::vector<float> path = {0, 80, 60, 200, 160, 16, 0, 140, 60, 1, 200, 110, 1, 140, 160, 1, 80, 110, 1, 140, 60, 4};
    clip_to(small.state, path), clip_to(large.state, path);
    large.numbers[0] = 80, large.numbers[1] = 60, large.numbers[2] = 200, large.numbers[3] = 160;
    other.numbers[0] = 5, other.numbers[1] = 5, other.numbers[2] = 10, other.numbers[3] = 10;
    show({large, small});
    CHECK((show({large, small}) == Rect{}));
    small.paint.color = 0xff00ff00u;
    CHECK((show({large, small}) == Rect{104, 99, 116, 111}));
    CHECK((show({large, other, small}) == Rect{4, 4, 200, 160}));
    other.paint.color = 0xff00ff00u;
    CHECK((show({large, other, small}) == Rect{4, 4, 11, 11}));
    CHECK((show({large, small}) == Rect{4, 4, 200, 160}));
    frame.close();
    g->Free(target);
}

// A change that nobody announced costs at most the frame it happens in.
static void test_unannounced() {
    width = 60, height = 40;
    NativeBitmap *const target = bitmap(width, height), *const image = bitmap(8, 8);
    UiFrame frame(UiFrame::Mode::kOn);
    frame.open(g, target);
    for (int n = 0; n < 5; ++n) {
        DrawCall c;
        c.kind = DrawCall::kBitmap;
        c.state.clip[2] = width, c.state.clip[3] = height;
        c.has_source = true;
        c.source = image;
        c.generation = g->Generation(image);
        c.numbers[2] = c.numbers[3] = c.numbers[6] = c.numbers[7] = 8;
        frame.draw(*g, target, clear(0xff000000u, false));
        frame.draw(*g, target, std::move(c));
        // In frame 1 nothing has to be drawn, in frame 2 the image; from there on all is drawn at once,
        // so that what changes later in frame 4 is not in it.
        if (n == 1 || n == 2 || n == 4) g->EraseColor(image, 0xff000010u + static_cast<uint32_t>(n));
        const int part = frame.finish().width();
        CHECK(n == 1 ? part == 0 : n == 2 ? part > 0 && part < 12 : part == width);
        if (n > 2) CHECK(pixels_of(target)[0] == 0xff000012u);
    }
    frame.close();
    g->Free(target), g->Free(image);
}

int main(int argc, char** argv) {
    std::string error;
    g = Graphics::Get(&error);
    if (!g) return std::printf("SKIPPED: no canvas: %s\n", error.c_str()), 0;
    test_part();
    test_unannounced();
    if (argc > 1) test_random(static_cast<unsigned>(std::atoi(argv[1])), argc > 2 ? std::atoi(argv[2]) : 40);
    else
        for (unsigned seed = 1; seed <= 250 && failures < 5; ++seed) test_random(seed, seed > 200 ? 100 : 40);
    std::printf("%d failures\n", failures);
    return failures != 0;
}
