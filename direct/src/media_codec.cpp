// AMediaExtractor and AMediaCodec (libmediandk) on Media Foundation. AOSP's
// implementations need the media.extractor and media.codec services, which
// Direct mode does not run. The guest proxy (direct/art/ndk_media.cpp) calls
// "art.mediandk" instead: a Source Reader demuxes compressed samples and
// decoder MFTs turn them into PCM, NV12 buffers or Surface frames.

#include "media.h"
#include "media_engine.h"
#include "cpu.h"
#include "kernel.h"
#include "linux.h"
#include "log.h"
#include "memory.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>


namespace axrb {
using namespace media;
namespace {

// Shared with direct/art/ndk_media.cpp; plain fixed-size layouts.
enum Op : uint64_t {
    kExtractorNew = 0, kExtractorSourceFd, kExtractorTrackCount, kExtractorTrack, kExtractorCsd,
    kExtractorSelect, kExtractorSeek, kExtractorSample, kExtractorRead, kExtractorAdvance,
    kExtractorDelete, kExtractorFileFormat,
    kCodecNew = 20, kCodecConfigure, kCodecStart, kCodecStop, kCodecFlush, kCodecDelete,
    kCodecInput, kCodecOutput, kCodecRelease, kCodecFormat, kCodecSurface,
    kWindowHandle = 40, kWindowRegister,
};
int64_t sys(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    GuestThread* t = current_thread();
    if (!t) return -linux_abi::EBADF_;
    return do_syscall(*t, nr, a0, a1, a2, a3, 0, 0);
}

bool guest_writable(uint64_t address, uint64_t size) {
    return address && address_space().check(address, size, linux_abi::PROT_WRITE_) && address_space().populate(address, size);
}
bool guest_readable(uint64_t address, uint64_t size) {
    return address && address_space().check(address, size, linux_abi::PROT_READ_) && address_space().populate(address, size);
}

std::mutex g_lock;
std::map<uint64_t, int64_t> g_windows;  // ANativeWindow of a host surface -> media handle
std::map<int64_t, std::shared_ptr<Extractor>> g_extractors;
std::map<int64_t, std::shared_ptr<Codec>> g_codecs;
int64_t g_next = 1;

template <typename T>
std::shared_ptr<T> find(std::map<int64_t, std::shared_ptr<T>>& map, int64_t id) {
    std::lock_guard<std::mutex> guard(g_lock);
    auto it = map.find(id);
    return it == map.end() ? nullptr : it->second;
}

int64_t read_fd(uint64_t fd, int64_t offset, int64_t length, std::vector<uint8_t>& bytes) {
    constexpr uint64_t kPread64 = 67, kFstat = 80;
    linux_abi::kstat st{};
    if (offset < 0 || sys(kFstat, fd, reinterpret_cast<uint64_t>(&st), 0, 0) != 0 || offset > st.st_size) return kErrorMalformed;
    if (length <= 0 || length > st.st_size - offset) length = st.st_size - offset;
    if (length <= 0) return kErrorMalformed;
    if (length > (int64_t{1} << 31)) {
        LOGW("media", "AMediaExtractor: %lld MB source is too large", static_cast<long long>(length >> 20));
        return kErrorUnsupported;
    }
    bytes.resize(static_cast<size_t>(length));
    int64_t done = 0;
    while (done < length) {
        const int64_t n = sys(kPread64, fd, reinterpret_cast<uint64_t>(bytes.data() + done), static_cast<uint64_t>(length - done),
                              static_cast<uint64_t>(offset + done));
        if (n <= 0) return kErrorMalformed;
        done += n;
    }
    return 0;
}

int64_t extractor_call(HostCall& call, uint64_t op) {
    const int64_t id = static_cast<int64_t>(call.x(1));
    if (op == kExtractorNew) {
        std::lock_guard<std::mutex> guard(g_lock);
        const int64_t created = g_next++;
        g_extractors[created] = std::make_shared<Extractor>();
        return created;
    }
    if (op == kExtractorDelete) {
        std::shared_ptr<Extractor> gone;
        std::lock_guard<std::mutex> guard(g_lock);
        auto it = g_extractors.find(id);
        if (it != g_extractors.end()) { gone = std::move(it->second); g_extractors.erase(it); }
        return 0;
    }
    auto x = find(g_extractors, id);
    if (!x) return kErrorInvalidOperation;
    std::lock_guard<std::mutex> serial(x->calls);
    switch (op) {
        case kExtractorSourceFd: {
            std::vector<uint8_t> bytes;
            const int64_t status = read_fd(call.x(2), static_cast<int64_t>(call.x(3)), static_cast<int64_t>(call.x(4)), bytes);
            return status ? status : x->open(std::move(bytes));
        }
        case kExtractorTrackCount: return static_cast<int64_t>(x->track_count());
        case kExtractorTrack: {
            const auto* t = x->track(call.x(2));
            if (!t || !guest_writable(call.x(3), sizeof(TrackInfo))) return kErrorInvalidOperation;
            std::memcpy(reinterpret_cast<void*>(call.x(3)), &t->info, sizeof(TrackInfo));
            return 0;
        }
        case kExtractorCsd: {
            const auto* t = x->track(call.x(2));
            if (!t || call.x(3) >= t->csd.size()) return -1;
            const auto& csd = t->csd[call.x(3)];
            if (call.x(5) >= csd.size() && guest_writable(call.x(4), csd.size()))
                std::memcpy(reinterpret_cast<void*>(call.x(4)), csd.data(), csd.size());
            return static_cast<int64_t>(csd.size());
        }
        case kExtractorSelect: return x->select(call.x(2), call.x(3) != 0);
        case kExtractorSeek: return x->seek(static_cast<int64_t>(call.x(2)));
        case kExtractorSample: {
            if (!x->current()) return -1;
            if (!guest_writable(call.x(2), sizeof(SampleInfo))) return kErrorInvalidOperation;
            SampleInfo info{x->time_us(), x->sample_track(), x->sample_flags(), static_cast<int32_t>(x->sample().size()), 0};
            std::memcpy(reinterpret_cast<void*>(call.x(2)), &info, sizeof info);
            return 0;
        }
        case kExtractorRead: {
            if (!x->current()) return -1;
            const auto& s = x->sample();
            if (call.x(3) < s.size()) return kErrorInvalidOperation;
            if (!s.empty() && !guest_writable(call.x(2), s.size())) return kErrorInvalidOperation;
            if (!s.empty()) std::memcpy(reinterpret_cast<void*>(call.x(2)), s.data(), s.size());
            return static_cast<int64_t>(s.size());
        }
        case kExtractorAdvance: return x->advance() ? 1 : 0;
        case kExtractorFileFormat: {
            const std::string format = x->file_format();
            if (call.x(3) <= format.size() || !guest_writable(call.x(2), format.size() + 1)) return kErrorInvalidOperation;
            std::memcpy(reinterpret_cast<void*>(call.x(2)), format.c_str(), format.size() + 1);
            return 0;
        }
        default: return kErrorUnsupported;
    }
}

int64_t codec_call(HostCall& call, uint64_t op) {
    const int64_t id = static_cast<int64_t>(call.x(1));
    if (op == kWindowRegister || op == kWindowHandle) {
        std::lock_guard<std::mutex> guard(g_lock);
        if (op == kWindowRegister) {
            g_windows[call.x(2)] = static_cast<int64_t>(call.x(3));
            return 0;
        }
        auto it = g_windows.find(call.x(2));
        return it == g_windows.end() ? 0 : it->second;
    }
    if (op == kCodecNew) {
        char name[64]{};
        for (size_t i = 0; i + 1 < sizeof name; ++i) {
            if (!guest_readable(call.x(2) + i, 1)) return 0;
            name[i] = *reinterpret_cast<const char*>(call.x(2) + i);
            if (!name[i]) break;
        }
        const Mime* mime = mime_named(name);
        if (!mime || *mime->subtype == MFAudioFormat_PCM) {
            LOGW("media", "AMediaCodec: no decoder for %s", name);
            return 0;
        }
        std::lock_guard<std::mutex> guard(g_lock);
        const int64_t created = g_next++;
        g_codecs[created] = std::make_shared<Codec>(mime, [](int64_t surface, PicturePtr picture) {
            std::vector<uint8_t> rgba(size_t{picture->crop_width} * picture->crop_height * 4);
            picture_to_rgba(*picture, rgba.data(), size_t{picture->crop_width} * 4);
            media_publish_frame(surface, picture->crop_width, picture->crop_height, rgba.data());
        });
        return created;
    }
    if (op == kCodecDelete) {
        std::shared_ptr<Codec> gone;
        std::lock_guard<std::mutex> guard(g_lock);
        auto it = g_codecs.find(id);
        if (it != g_codecs.end()) { gone = std::move(it->second); g_codecs.erase(it); }
        return 0;
    }
    auto c = find(g_codecs, id);
    if (!c) return kErrorInvalidOperation;
    std::unique_lock<std::mutex> serial(c->calls);
    switch (op) {
        case kCodecConfigure: {
            if (!guest_readable(call.x(2), sizeof(CodecConfig))) return kErrorInvalidOperation;
            CodecConfig config;
            std::memcpy(&config, reinterpret_cast<const void*>(call.x(2)), sizeof config);
            for (int i = 0; i < 2; ++i)
                if (config.csd[i] && (config.csd_size[i] <= 0 || !guest_readable(config.csd[i], config.csd_size[i]))) config.csd[i] = 0;
            return c->configure(config, static_cast<int64_t>(call.x(3)));
        }
        case kCodecStart: return c->start();
        case kCodecStop: c->stop(); return 0;
        case kCodecFlush: c->flush(); return 0;
        case kCodecSurface: c->set_surface(static_cast<int64_t>(call.x(2))); return 0;
        case kCodecInput: {
            const uint64_t size = call.x(3);
            if (size && !guest_readable(call.x(2), size)) return kErrorInvalidOperation;
            return c->input(reinterpret_cast<const uint8_t*>(call.x(2)), size, static_cast<int64_t>(call.x(4)), static_cast<int32_t>(call.x(5)));
        }
        case kCodecOutput: {
            if (!guest_writable(call.x(2), sizeof(OutputInfo))) return kErrorInvalidOperation;
            const uint64_t dst = call.x(3), capacity = call.x(4);
            const int64_t timeout_us = static_cast<int64_t>(call.x(5));
            if (dst && capacity && !guest_writable(dst, capacity)) return kErrorInvalidOperation;
            OutputInfo info{};
            int64_t result = c->output(info, reinterpret_cast<uint8_t*>(dst), capacity);
            // Nothing decodable is queued: honour a short part of the timeout
            // so polling loops do not spin, as a device codec would block.
            if (result == -1 && timeout_us > 0) serial.unlock(), std::this_thread::sleep_for(std::chrono::microseconds(std::min<int64_t>(timeout_us, 2000)));
            std::memcpy(reinterpret_cast<void*>(call.x(2)), &info, sizeof info);
            return result;
        }
        case kCodecRelease: c->release(call.x(2), call.x(3) != 0); return 0;
        case kCodecFormat: {
            if (!guest_writable(call.x(2), sizeof(OutputFormat))) return kErrorInvalidOperation;
            OutputFormat format;
            c->format(format);
            std::memcpy(reinterpret_cast<void*>(call.x(2)), &format, sizeof format);
            return 0;
        }
        default: return kErrorUnsupported;
    }
}

}  // namespace

void art_media_codec_init() {
    register_named_function("art.mediandk", [](HostCall& call) {
        // Media Foundation objects are used from whichever guest thread calls.
        thread_local const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        (void)com;
        const uint64_t op = call.x(0);
        const int64_t result = op < kCodecNew ? extractor_call(call, op) : codec_call(call, op);
        call.ret(static_cast<uint64_t>(result));
    });
}

}  // namespace axrb
