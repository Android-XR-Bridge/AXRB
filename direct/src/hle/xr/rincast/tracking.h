#pragma once
// What the server tracks: the newest TRACKING_STATE, from the socket or from
// the shared memory file, and where things are at another time.

#include "poses.h"

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace axrb::hle::rincast {

// The file of RCAX_CONFIG_TRACKING_SHM, mapped.
class TrackingFile {
public:
    // Null if the file is not there or too small.
    static std::unique_ptr<TrackingFile> open(const std::string& path);
    ~TrackingFile();
    TrackingFile(const TrackingFile&) = delete;
    TrackingFile& operator=(const TrackingFile&) = delete;
    bool read(RcaxTrackingState* out) const { return rcax_tracking_read(shm_, out) != 0; }

private:
    TrackingFile() = default;
    const RcaxTrackingShm* shm_ = nullptr;
#if defined(_WIN32)
    void* mapping_ = nullptr;
#endif
};

enum class Device { Head, LeftGrip, RightGrip, LeftAim, RightAim };
constexpr size_t kDevices = 5;

class Tracking {
public:
    // Where samples come from: a file, or add() if the path is empty.
    void use_file(const std::string& path);
    void add(const RcaxTrackingState& state, int64_t now);
    // The newest sample and when this side saw it first; false: none ever.
    bool newest(RcaxTrackingState* out, int64_t* seen, int64_t now);
    // Where a device is at `time`: ahead of the newest sample by its
    // velocities (kFarthest at most), before it between two samples.
    // Flags are 0 for a device that is not there.
    Motion at(Device device, int64_t time, int64_t now);

    static constexpr int64_t kFarthest = 120'000'000;  // of a prediction, in ns
    static constexpr int64_t kStale = 500'000'000;     // samples older than this are not "tracked"

private:
    struct Moment {
        int64_t time = 0;
        std::array<Motion, kDevices> devices;
    };
    void refresh(int64_t now);                           // lock_ held
    void put(const RcaxTrackingState& state, int64_t now);  // lock_ held

    std::mutex lock_;
    std::string path_;
    std::unique_ptr<TrackingFile> file_;
    int64_t next_try_ = 0;
    bool any_ = false;
    RcaxTrackingState newest_{};
    int64_t seen_ = 0;
    // The last samples of this recenter epoch, oldest first from first_.
    static constexpr size_t kKept = 64;
    std::array<Moment, kKept> moments_;
    size_t first_ = 0, count_ = 0;
};

}  // namespace axrb::hle::rincast
