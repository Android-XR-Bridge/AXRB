#include "tracking.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace axrb::hle::rincast {

#if defined(_WIN32)

std::unique_ptr<TrackingFile> TrackingFile::open(const std::string& path) {
    // Writable: the header's acquire load is an interlocked operation with MSVC.
    const HANDLE file = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    const HANDLE mapping = size.QuadPart >= static_cast<LONGLONG>(sizeof(RcaxTrackingShm)) ? CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 0, nullptr) : nullptr;
    CloseHandle(file);
    if (!mapping) return nullptr;
    void* at = MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(RcaxTrackingShm));
    if (!at) {
        CloseHandle(mapping);
        return nullptr;
    }
    std::unique_ptr<TrackingFile> out(new TrackingFile());
    out->shm_ = static_cast<const RcaxTrackingShm*>(at);
    out->mapping_ = mapping;
    return out;
}
TrackingFile::~TrackingFile() {
    if (shm_) UnmapViewOfFile(shm_);
    if (mapping_) CloseHandle(mapping_);
}

#else

std::unique_ptr<TrackingFile> TrackingFile::open(const std::string& path) {
    const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) return nullptr;
    struct stat info {};
    void* at = MAP_FAILED;
    // Beyond the end of a file that is too short, reading is a SIGBUS.
    if (fstat(file, &info) == 0 && info.st_size >= static_cast<off_t>(sizeof(RcaxTrackingShm)))
        at = mmap(nullptr, sizeof(RcaxTrackingShm), PROT_READ, MAP_SHARED, file, 0);
    ::close(file);
    if (at == MAP_FAILED) return nullptr;
    std::unique_ptr<TrackingFile> out(new TrackingFile());
    out->shm_ = static_cast<const RcaxTrackingShm*>(at);
    return out;
}
TrackingFile::~TrackingFile() {
    if (shm_) munmap(const_cast<RcaxTrackingShm*>(shm_), sizeof(RcaxTrackingShm));
}

#endif

void Tracking::use_file(const std::string& path) {
    std::lock_guard<std::mutex> held(lock_);
    // Also for the same path: a server that starts again makes a new file.
    path_ = path;
    file_.reset();
    next_try_ = 0;
}

void Tracking::add(const RcaxTrackingState& state, int64_t now) {
    std::lock_guard<std::mutex> held(lock_);
    if (path_.empty()) put(state, now);
}

void Tracking::put(const RcaxTrackingState& state, int64_t now) {
    if (any_ && state.sample_id == newest_.sample_id && state.sample_time_ns == newest_.sample_time_ns) return;
    // Another epoch is another space: nothing is between the two. Nor between
    // samples that go back in time (another server).
    if (!any_ || state.recenter_epoch != newest_.recenter_epoch || state.sample_time_ns <= newest_.sample_time_ns) first_ = count_ = 0;
    any_ = true;
    newest_ = state;
    seen_ = now;
    if (count_ == kKept) first_ = (first_ + 1) % kKept, --count_;
    Moment& m = moments_[(first_ + count_++) % kKept];
    m.time = state.sample_time_ns;
    m.devices[static_cast<size_t>(Device::Head)] = from_rcax(state.hmd);
    for (int hand = 0; hand < 2; ++hand) {
        const RcaxController& c = state.controller[hand];
        const bool active = (c.flags & RCAX_CONTROLLER_ACTIVE) != 0;
        m.devices[static_cast<size_t>(Device::LeftGrip) + static_cast<size_t>(hand)] = active ? from_rcax(c.grip) : Motion{};
        m.devices[static_cast<size_t>(Device::LeftAim) + static_cast<size_t>(hand)] = active ? from_rcax(c.aim) : Motion{};
    }
}

void Tracking::refresh(int64_t now) {
    if (path_.empty()) return;
    if (!file_) {
        if (now < next_try_) return;
        next_try_ = now + 100'000'000;
        file_ = TrackingFile::open(path_);
        if (!file_) return;
    }
    RcaxTrackingState state;
    if (file_->read(&state)) put(state, now);
}

bool Tracking::newest(RcaxTrackingState* out, int64_t* seen, int64_t now) {
    std::lock_guard<std::mutex> held(lock_);
    refresh(now);
    if (!any_) return false;
    *out = newest_;
    if (seen) *seen = seen_;
    return true;
}

Motion Tracking::at(Device device, int64_t time, int64_t now) {
    std::lock_guard<std::mutex> held(lock_);
    refresh(now);
    if (!count_) return {};
    const size_t d = static_cast<size_t>(device);
    const auto moment = [&](size_t i) -> const Moment& { return moments_[(first_ + i) % kKept]; };
    const auto seconds = [](int64_t ns) { return static_cast<float>(static_cast<double>(std::clamp(ns, -kFarthest, kFarthest)) * 1e-9); };
    Motion out;
    const Moment& last = moment(count_ - 1);
    if (time >= last.time || count_ == 1) {
        out = moved(last.devices[d], seconds(time - last.time));
    } else {
        size_t next = count_ - 1;
        while (next > 0 && moment(next).time > time) --next;
        const Moment& a = moment(next);
        if (a.time > time) {
            out = moved(a.devices[d], seconds(time - a.time));  // before all of them
        } else {
            const Moment& b = moment(next + 1);
            const float t = static_cast<float>(static_cast<double>(time - a.time) / static_cast<double>(b.time - a.time));
            // Of a controller that was picked up in between there is one end only.
            out = !a.devices[d].flags ? b.devices[d] : !b.devices[d].flags ? a.devices[d] : between(a.devices[d], b.devices[d], t);
        }
    }
    if (now - last.time > kStale && now - seen_ > kStale) out.flags &= ~static_cast<uint32_t>(RCAX_POSE_ORIENTATION_TRACKED | RCAX_POSE_POSITION_TRACKED);
    return out;
}

}  // namespace axrb::hle::rincast
