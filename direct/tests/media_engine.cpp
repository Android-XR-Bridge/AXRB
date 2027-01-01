// The media engine (src/media_engine.h, media_picture.h) on Windows' own
// codecs: a clip made here with the H.264 and AAC encoders is demuxed and
// decoded again. With files as arguments: decodes those and prints what came
// out (pictures, colours of four points of the middle one, time per picture).
// What the HLE runtime does with pictures that stay on the GPU
// (src/hle/video_layer_windows.h) is compared with the CPU's pixels.

// --shaders FILE compiles the shaders in video_layer_shaders.h again and writes
// them into it.

#include "../src/hle/video_layer_shaders.h"
#include "../src/hle/video_layer_windows.h"
#include "../src/media_engine.h"

#include <d3dcompiler.h>

#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>

static int warnings = 0;
static bool quiet = false;
namespace axrb {  // log.h
void log_write(LogLevel level, const char* tag, const char* format, ...) {
    warnings += level == LogLevel::Warn;
    if (quiet) return;
    va_list args;
    va_start(args, format);
    std::printf("[%s] ", tag);
    std::vprintf(format, args);
    std::printf("\n");
    va_end(args);
}
}  // namespace axrb

using namespace axrb;
using namespace axrb::media;

static int failures = 0;
#define CHECK(x) \
    do { \
        if (!(x)) ++failures, std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); \
    } while (0)

struct Rgb {
    int r, g, b;
};
static Rgb at(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t x, uint32_t y) {
    const uint8_t* p = &rgba[(size_t{y} * width + x) * 4];
    return {p[0], p[1], p[2]};
}
static bool near_to(Rgb a, Rgb b, int limit) { return std::abs(a.r - b.r) <= limit && std::abs(a.g - b.g) <= limit && std::abs(a.b - b.b) <= limit; }

static void test_conversion() {
    // Colours in both standards, an odd width and a crop that starts at an odd place.
    struct {
        uint8_t y, u, v;
        int matrix;
        bool full;
        Rgb rgb;
    } const cases[] = {
        {16, 128, 128, 709, false, {0, 0, 0}},     {235, 128, 128, 709, false, {255, 255, 255}}, {63, 102, 240, 709, false, {255, 0, 0}},
        {173, 42, 26, 709, false, {0, 255, 0}},    {32, 240, 118, 709, false, {0, 0, 255}},      {81, 90, 240, 601, false, {255, 0, 0}},
        {145, 54, 34, 601, false, {0, 255, 0}},    {41, 240, 110, 601, false, {0, 0, 255}},      {128, 128, 128, 709, true, {128, 128, 128}},
        {255, 128, 128, 601, true, {255, 255, 255}},
    };
    for (const auto& c : cases) {
        for (const uint32_t size : {20u, 900u}) {  // the second one by several threads
            Picture p;
            p.width = p.height = size;
            p.crop_x = 2;
            p.crop_y = 1;
            p.crop_width = size - 5;
            p.crop_height = size - 3;
            p.matrix = c.matrix;
            p.full_range = c.full;
            p.bytes.assign(p.stored_size(), c.y);
            for (size_t i = size_t{size} * size; i < p.bytes.size(); i += 2) p.bytes[i] = c.u, p.bytes[i + 1] = c.v;
            std::vector<uint8_t> out(size_t{p.crop_width} * p.crop_height * 4 + 16, 0xcd);
            picture_to_rgba(p, out.data(), size_t{p.crop_width} * 4);
            bool all = true;
            for (uint32_t y = 0; y < p.crop_height; ++y)
                for (uint32_t x = 0; x < p.crop_width; ++x) all &= near_to(at(out, p.crop_width, x, y), c.rgb, 3) && out[(size_t{y} * p.crop_width + x) * 4 + 3] == 255;
            CHECK(all);
            CHECK(out.back() == 0xcd && out[out.size() - 16] == 0xcd);  // nothing behind the picture
        }
    }
    Picture rgba;
    rgba.format = Picture::Format::kRgba;
    rgba.width = rgba.crop_width = rgba.height = rgba.crop_height = 1;
    rgba.bytes = {1, 2, 3, 4};
    uint8_t out[4];
    picture_to_rgba(rgba, out, 4);
    CHECK(out[0] == 1 && out[2] == 3 && out[3] == 4);
    picture_to_rgba(rgba, out, 4, true);
    CHECK(out[0] == 3 && out[1] == 2 && out[2] == 1 && out[3] == 4);
}

// 320x240, 30 pictures at 30 Hz: red, green, blue and white quarters, whose
// top-left one is black in odd pictures; and one second of a 440 Hz tone.
static bool write_clip(const wchar_t* path) {
    if (!media_foundation()) return false;
    Com<IMFSinkWriter> writer;
    if (FAILED(MFCreateSinkWriterFromURL(path, nullptr, nullptr, writer.put()))) return false;
    Com<IMFMediaType> out, in, audio_out, audio_in;
    MFCreateMediaType(out.put());
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, 2000000);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(out.p, MF_MT_FRAME_SIZE, 320, 240);
    MFSetAttributeRatio(out.p, MF_MT_FRAME_RATE, 30, 1);
    MFSetAttributeRatio(out.p, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    MFCreateMediaType(in.put());
    out->CopyAllItems(in.p);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    in->SetUINT32(MF_MT_DEFAULT_STRIDE, 320 * 4);
    for (auto* type : {&audio_out, &audio_in}) {
        MFCreateMediaType(type->put());
        (*type)->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        (*type)->SetGUID(MF_MT_SUBTYPE, type == &audio_out ? MFAudioFormat_AAC : MFAudioFormat_PCM);
        (*type)->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        (*type)->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
        (*type)->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    }
    audio_out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
    audio_in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    DWORD video = 0, audio = 0;
    if (FAILED(writer->AddStream(out.p, &video)) || FAILED(writer->SetInputMediaType(video, in.p, nullptr))) return false;
    if (FAILED(writer->AddStream(audio_out.p, &audio)) || FAILED(writer->SetInputMediaType(audio, audio_in.p, nullptr))) return false;
    if (FAILED(writer->BeginWriting())) return false;
    const auto write = [&](DWORD stream, const void* data, DWORD size, int64_t time, int64_t duration) {
        Com<IMFMediaBuffer> buffer;
        Com<IMFSample> sample;
        MFCreateMemoryBuffer(size, buffer.put());
        BYTE* to = nullptr;
        buffer->Lock(&to, nullptr, nullptr);
        std::memcpy(to, data, size);
        buffer->Unlock();
        buffer->SetCurrentLength(size);
        MFCreateSample(sample.put());
        sample->AddBuffer(buffer.p);
        sample->SetSampleTime(time);
        sample->SetSampleDuration(duration);
        return SUCCEEDED(writer->WriteSample(stream, sample.p));
    };
    bool ok = true;
    for (int i = 0; i < 30; ++i) {
        std::vector<uint32_t> pixels(320 * 240);
        for (int y = 0; y < 240; ++y)
            for (int x = 0; x < 320; ++x)
                pixels[static_cast<size_t>(y) * 320 + x] = y < 120 ? (x < 160 ? (i & 1 ? 0u : 0xff0000u) : 0x00ff00u) : (x < 160 ? 0x0000ffu : 0xffffffu);
        ok &= write(video, pixels.data(), 320 * 240 * 4, i * 333333ll, 333333);
        std::vector<int16_t> tone(1600 * 2);
        for (int n = 0; n < 1600; ++n) tone[n * 2] = tone[n * 2 + 1] = static_cast<int16_t>(12000 * std::sin((i * 1600 + n) * 2 * 3.14159265 * 440 / 48000));
        ok &= write(audio, tone.data(), 6400, i * 333333ll, 333333);
    }
    return ok && SUCCEEDED(writer->Finalize());
}

struct Decoded {
    std::vector<std::shared_ptr<Picture>> pictures;
    std::vector<int16_t> samples;
    OutputFormat format{};
    double seconds = 0;
};
static Decoded decode(Extractor& x, uint64_t index, size_t keep = ~size_t{0}, bool on_gpu = false) {
    Decoded result;
    const auto& track = *x.track(index);
    const Mime* mime = mime_named(track.info.mime);
    CHECK(mime);
    if (!mime) return result;
    Codec codec(mime);
    if (on_gpu) codec.reuse_pictures(), codec.keep_on_gpu(true);
    CodecConfig config{track.info.width, track.info.height, track.info.sample_rate, track.info.channels, track.info.is_adts};
    for (size_t i = 0; i < track.csd.size() && i < 2; ++i) config.csd[i] = reinterpret_cast<uint64_t>(track.csd[i].data()), config.csd_size[i] = static_cast<int32_t>(track.csd[i].size());
    if (codec.configure(config, 0) || codec.start()) {
        CHECK(!"the decoder starts");
        return result;
    }
    x.select(index, true);
    const auto start = std::chrono::steady_clock::now();
    const auto collect = [&] {
        Codec::Frame frame;
        while (codec.take(frame)) {
            if (frame.picture) {
                if (result.pictures.size() >= keep) result.pictures.erase(result.pictures.begin());
                result.pictures.push_back(std::move(frame.picture));
            } else {
                const auto* s = reinterpret_cast<const int16_t*>(frame.bytes.data());
                result.samples.insert(result.samples.end(), s, s + frame.bytes.size() / 2);
            }
        }
    };
    for (bool more = x.current(); more; more = x.advance()) {
        CHECK(codec.input(x.sample().data(), x.sample().size(), x.time_us(), 0) == 0);
        collect();
    }
    codec.input(nullptr, 0, 0, kFlagEndOfStream);
    collect();
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    codec.format(result.format);
    x.select(index, false);
    return result;
}

// `width` x `height` pixels of a picture as the display's CPU way makes them.
static std::vector<uint32_t> scaled(const Picture& p, int width, int height) {
    std::vector<uint32_t> argb(size_t{p.crop_width} * p.crop_height), out(size_t(width) * height);
    picture_to_rgba(p, reinterpret_cast<uint8_t*>(argb.data()), size_t{p.crop_width} * 4, true);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) out[size_t(y) * width + x] = argb[size_t(y * int64_t{p.crop_height} / height) * p.crop_width + x * int64_t{p.crop_width} / width];
    return out;
}

static void test_reuse() {
    const auto pool = std::make_shared<Pool<Picture>>(3);
    auto first = pool->take(), second = pool->take();
    CHECK(first && second && first != second);
    first->bytes.assign(1000, 7);
    const uint8_t* const memory = first->bytes.data();
    first.reset();
    auto third = pool->take();
    CHECK(third->bytes.data() == memory && third->bytes.size() == 1000);
    std::vector<std::shared_ptr<Picture>> many;
    for (int i = 0; i < 20; ++i) many.push_back(pool->take());
    many.clear();  // most of them are not kept
}

// The shaders against the CPU's conversion: noise in every matrix and range,
// with 8 and 10 bits, a crop at an odd place, larger and smaller.
static void test_shaders() {
    if (!decoder_gpu().manager || !hle::video_layers_work()) {
        std::printf("SKIPPED: no GPU that decodes\n");
        return;
    }
    std::mt19937 random(1);
    for (const bool ten_bit : {false, true}) {
        constexpr uint32_t width = 128, height = 96;
        std::vector<uint8_t> noise(width * height * 3 / 2 * (ten_bit ? 2 : 1));
        for (uint8_t& b : noise) b = static_cast<uint8_t>(random());
        D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, ten_bit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        const D3D11_SUBRESOURCE_DATA data{noise.data(), width * (ten_bit ? 2 : 1), 0};
        Com<ID3D11Texture2D> texture;
        if (FAILED(decoder_gpu().device->CreateTexture2D(&desc, &data, texture.put()))) {
            std::printf("SKIPPED: no textures with %d bits\n", ten_bit ? 10 : 8);
            continue;
        }
        const auto gpu = std::make_shared<GpuPicture>();
        CHECK(gpu->store(texture.p, 0) && gpu->ten_bit == ten_bit);
        for (const int matrix : {601, 709, 2020})
            for (const bool full : {false, true}) {
                auto p = std::make_shared<Picture>();
                p->width = width, p->height = height;
                p->crop_x = 3, p->crop_y = 5, p->crop_width = 101, p->crop_height = 77;
                p->matrix = matrix, p->full_range = full;
                p->gpu = gpu;
                CHECK(!p->valid());
                const PicturePtr whole = picture_in_memory(p);
                CHECK(whole && whole->valid() && whole->gpu && picture_in_memory(whole) == whole);
                if (!whole) continue;
                for (size_t i = 0; i < whole->bytes.size(); ++i)
                    if (whole->bytes[i] != noise[ten_bit ? 2 * i + 1 : i]) {
                        CHECK(!"the texture's bytes");
                        break;
                    }
                for (const auto [w, h] : {std::pair{101, 77}, {250, 200}, {33, 20}, {1, 1}}) {
                    std::vector<uint32_t> pixels;
                    CHECK(hle::video_layer_render(*p, w, h, pixels) && pixels == scaled(*whole, w, h));
                }
            }
    }
}

// What Windows has of a window, `width` x `height` pixels.
static std::vector<uint32_t> captured(HWND window, int width, int height) {
    const BITMAPINFO info{{sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB}};
    void* bits = nullptr;
    const HDC dc = CreateCompatibleDC(nullptr);
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    const HGDIOBJ old = SelectObject(dc, bitmap);
    std::vector<uint32_t> pixels(size_t(width) * height);
    if (PrintWindow(window, dc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */) && GdiFlush()) std::memcpy(pixels.data(), bits, pixels.size() * 4);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    for (uint32_t& p : pixels) p |= 0xff000000u;
    return pixels;
}

// Pictures in a window, also after it changed its size and closed.
static void test_window(const std::vector<PicturePtr>& pictures) {
    for (int round = 0; round < 2; ++round) {
        const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP | WS_DISABLED, -30000, -30000, 320, 180, nullptr, nullptr, nullptr, nullptr);
        CHECK(window);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        for (const auto [w, h] : {std::pair{320, 180}, {500, 400}, {64, 48}}) {
            SetWindowPos(window, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            for (const PicturePtr& p : pictures) CHECK(hle::video_layer_show(window, *p, w, h));
            const auto wanted = scaled(*picture_in_memory(pictures.back()), w, h);
            bool same = false;
            for (int tries = 0; tries < 100 && !(same = captured(window, w, h) == wanted); ++tries) Sleep(20);
            CHECK(same);
        }
        hle::video_layer_close(window);
        DestroyWindow(window);
        CHECK(!hle::video_layer_show(window, *pictures[0], 320, 180) && hle::video_layers_work());
    }
}

// The first `count` pictures of a clip in a window that changes its size, and
// one of them is read in between, as for a screenshot. Every picture must be
// shown or have the pixels of `wanted`. Returns how many could do neither.
static int play(Extractor& x, uint64_t index, const std::vector<std::shared_ptr<Picture>>& wanted, size_t count, HWND window) {
    const auto& track = *x.track(index);
    Codec codec(mime_named(track.info.mime));
    codec.reuse_pictures();
    CodecConfig config{track.info.width, track.info.height};
    for (size_t i = 0; i < track.csd.size() && i < 2; ++i) config.csd[i] = reinterpret_cast<uint64_t>(track.csd[i].data()), config.csd_size[i] = static_cast<int32_t>(track.csd[i].size());
    CHECK(!codec.configure(config, 0) && !codec.start());
    x.seek(0);
    x.select(index, true);
    size_t seen = 0;
    int lost = 0;
    for (bool more = x.current(); more && seen < count; more = x.advance()) {
        codec.keep_on_gpu(hle::video_layers_work_at(window));
        CHECK(codec.input(x.sample().data(), x.sample().size(), x.time_us(), 0) == 0);
        Codec::Frame frame;
        while (seen < count && codec.take(frame)) {
            const size_t i = seen++;
            CHECK(frame.picture && frame.picture->time_us == wanted[i]->time_us);
            if (i == 3) picture_in_memory(frame.picture);
            if (frame.picture->gpu && hle::video_layer_show(window, *frame.picture, i < 5 ? 320 : 200, 180)) continue;
            const PicturePtr whole = picture_in_memory(frame.picture);
            lost += !whole;
            CHECK(!whole || whole->bytes == wanted[i]->bytes);
        }
    }
    x.select(index, false);
    hle::video_layer_close(window);
    CHECK(seen == count);
    return lost;
}

// Every call of Direct3D fails once, alone and with all that come after it.
static void test_failures(Extractor& x, uint64_t index, const std::vector<std::shared_ptr<Picture>>& wanted) {
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP | WS_DISABLED, -30000, -30000, 320, 180, nullptr, nullptr, nullptr, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    GpuPictures& g = gpu_pictures();
    quiet = true;
    for (const auto how : {g.kOnce, g.kFromThere}) {
        int n = 1;
        for (;; ++n) {
            g.fail = n, g.how = how, g.calls = 0;
            const int before = warnings, lost = play(x, index, wanted, 10, window);
            const bool failed = !g.work;
            g.work = true;
            if (!failed) break;
            CHECK(warnings == before + 1);  // says so once
            CHECK(lost <= (how == g.kOnce ? 0 : 1));
        }
        CHECK(n > 30);
        std::printf("%d calls of Direct3D for 10 pictures\n", n - 1);
    }
    g.fail = 0;
    quiet = false;
    CHECK(play(x, index, wanted, 10, window) == 0 && g.work);
    DestroyWindow(window);
}

static void test_clip() {
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    swprintf_s(path, L"%saxrb-media-%lu.mp4", folder, GetCurrentProcessId());
    if (!write_clip(path)) {
        std::printf("SKIPPED: this Windows has no H.264 or AAC encoder\n");
        return;
    }
    {
        Extractor x;
        const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(x.open(file, 0, 0) == 0);
        CHECK(x.track_count() == 2 && x.file_format() == "video/mp4");
        uint64_t video = 0, audio = 1;
        if (x.track_count() == 2 && std::strncmp(x.track(0)->info.mime, "audio", 5) == 0) std::swap(video, audio);
        CHECK(std::string(x.track(video)->info.mime) == "video/avc" && x.track(video)->info.width == 320 && x.track(video)->csd.size() == 2);
        const Decoded v = decode(x, video);
        CHECK(v.pictures.size() == 30);
        for (size_t i = 0; i < v.pictures.size(); ++i) {
            const Picture& p = *v.pictures[i];
            CHECK(std::abs(p.time_us - static_cast<int64_t>(i) * 33333) < 100);
            CHECK(p.crop_width == 320 && p.crop_height == 240);
            std::vector<uint8_t> rgba(320 * 240 * 4);
            picture_to_rgba(p, rgba.data(), 320 * 4);
            CHECK(near_to(at(rgba, 320, 80, 60), i & 1 ? Rgb{0, 0, 0} : Rgb{255, 0, 0}, 30));
            CHECK(near_to(at(rgba, 320, 240, 60), {0, 255, 0}, 30));
            CHECK(near_to(at(rgba, 320, 80, 180), {0, 0, 255}, 30));
            CHECK(near_to(at(rgba, 320, 240, 180), {255, 255, 255}, 30));
        }
        // The same pictures when they stay on the GPU.
        if (decoder_gpu().manager) {
            if (hle::video_layers_work_at(GetDesktopWindow())) test_failures(x, video, v.pictures);
            else std::printf("SKIPPED: failures, the monitor has another GPU\n");
            x.seek(0);
            const Decoded g = decode(x, video, ~size_t{0}, true);
            CHECK(g.pictures.size() == v.pictures.size());
            for (size_t i = 0; i < std::min(g.pictures.size(), v.pictures.size()); ++i) {
                const Picture& p = *g.pictures[i];
                CHECK(p.gpu && p.bytes.empty() && p.time_us == v.pictures[i]->time_us);
                const PicturePtr whole = picture_in_memory(g.pictures[i]);
                CHECK(whole && whole->bytes == v.pictures[i]->bytes);
                std::vector<uint32_t> pixels;
                CHECK(hle::video_layer_render(p, 200, 300, pixels) && pixels == scaled(*v.pictures[i], 200, 300));
            }
            test_window({g.pictures[0], g.pictures[1], g.pictures.back()});
        }
        x.seek(0);
        const Decoded a = decode(x, audio);
        CHECK(a.format.sample_rate == 48000 && a.format.channels == 2);
        CHECK(a.samples.size() / 2 > 45000 && a.samples.size() / 2 < 54000);
        int crossings = 0;  // of the tone's 440 periods
        for (size_t i = 9602; i + 9600 < a.samples.size(); i += 2) crossings += (a.samples[i] >= 0) != (a.samples[i - 2] >= 0);
        const double hz = crossings / 2.0 / ((a.samples.size() - 19200) / 2 / 48000.0);
        CHECK(std::abs(hz - 440) < 10);
        x.seek(500000);
        x.select(video, true);
        CHECK(x.current() && x.time_us() <= 500000 && (x.sample_flags() & 1));  // a key frame at or before it
    }
    DeleteFileW(path);
}

static bool write_shaders(const char* path) {
    const HMODULE library = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto compile = library ? reinterpret_cast<pD3DCompile>(GetProcAddress(library, "D3DCompile")) : nullptr;
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    constexpr char kMarker[] = "// --- made by axrb-media-engine-test --shaders ---";
    const auto strip = library ? reinterpret_cast<decltype(&D3DStripShader)>(GetProcAddress(library, "D3DStripShader")) : nullptr;
    const size_t at = text.find(kMarker);
    if (!compile || !strip || at == text.npos) return false;
    const auto source = hle::kShaderSource;
    char line[128];
    snprintf(line, sizeof line, "%s\ninline constexpr uint64_t kShaderHash = 0x%016llx;\n", kMarker, hle::shader_source_hash(source));
    text = text.substr(0, at) + line;
    for (const auto& [name, entry, target] : {std::tuple{"kVertexShader", "vertex", "vs_4_0"}, {"kPixelShader", "pixel", "ps_4_0"}}) {
        Com<ID3DBlob> whole, code, errors;
        if (FAILED(compile(source.data(), source.size(), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, whole.put(), errors.put())) ||
            FAILED(strip(whole->GetBufferPointer(), whole->GetBufferSize(), D3DCOMPILER_STRIP_REFLECTION_DATA | D3DCOMPILER_STRIP_DEBUG_INFO, code.put()))) {
            std::printf("%s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : entry);
            return false;
        }
        text += std::string("inline constexpr uint8_t ") + name + "[] = {";
        const auto* bytes = static_cast<const uint8_t*>(code->GetBufferPointer());
        for (size_t i = 0; i < code->GetBufferSize(); ++i) text += (i % 32 ? "" : "\n    ") + std::to_string(bytes[i]) + ",";
        text += "\n};\n";
    }
    std::ofstream(path, std::ios::binary) << text << "\n}  // namespace axrb::hle\n";
    return true;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (argc == 3 && !std::strcmp(argv[1], "--shaders")) return write_shaders(argv[2]) ? 0 : 1;
    CHECK(hle::shader_source_hash(hle::kShaderSource) == hle::kShaderHash);  // else: --shaders
    if (argc < 2) {
        test_conversion();
        test_reuse();
        test_clip();
        test_shaders();
    }
    for (int i = 1; i < argc; ++i) {
        Extractor x;
        const HANDLE file = CreateFileA(argv[i], GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        std::printf("== %s\n", argv[i]);
        CHECK(file != INVALID_HANDLE_VALUE);
        if (file == INVALID_HANDLE_VALUE) continue;
        CHECK(x.open(file, 0, 0) == 0);
        for (uint64_t t = 0; t < x.track_count(); ++t) {
            x.seek(0);
            const Decoded d = decode(x, t, 8);
            if (d.pictures.empty()) {
                std::printf("%s: %zu samples, %d Hz, %d channels\n", x.track(t)->info.mime, d.samples.size(), d.format.sample_rate, d.format.channels);
                CHECK(!d.samples.empty());
                continue;
            }
            const Picture& p = *d.pictures.back();
            std::vector<uint8_t> rgba(size_t{p.crop_width} * p.crop_height * 4);
            const auto start = std::chrono::steady_clock::now();
            picture_to_rgba(p, rgba.data(), size_t{p.crop_width} * 4);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            std::printf("%s: %ux%u of %ux%u, last at %.3f s, matrix %d, %.2f s to decode, %.2f ms to RGBA; colours", x.track(t)->info.mime, p.crop_width,
                        p.crop_height, p.width, p.height, p.time_us / 1e6, p.matrix, d.seconds, ms);
            for (const uint32_t q : {0u, 1u, 2u, 3u}) {
                const Rgb c = at(rgba, p.crop_width, p.crop_width * (q & 1 ? 3 : 1) / 4, p.crop_height * (q & 2 ? 3 : 1) / 4);
                std::printf(" %d,%d,%d", c.r, c.g, c.b);
            }
            std::printf("\n");
        }
    }
    std::printf("media engine test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
