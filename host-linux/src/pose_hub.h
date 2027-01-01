#pragma once

#include "pose_frame.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace axrb::linux_host {

// The newest tracking sample, published by the frame loop and streamed by
// every pose connection. Mirrors OpenXrSession::publish_pose/wait_for_pose.
class PoseHub {
public:
    void publish(const protocol::PoseFrame& frame)
    {
        {
            std::lock_guard lock(mutex_);
            latest_ = frame;
            ++generation_;
        }
        updated_.notify_all();
    }

    protocol::PoseFrame latest()
    {
        std::lock_guard lock(mutex_);
        return latest_;
    }

    // A bounded heartbeat keeps reconnects and session transitions responsive;
    // the capture sequence and timestamp are preserved, not relabeled.
    protocol::PoseFrame wait(uint64_t& generation)
    {
        std::unique_lock lock(mutex_);
        updated_.wait_for(lock, std::chrono::milliseconds(100), [&] { return generation_ != generation; });
        generation = generation_;
        return latest_;
    }

    void wake_all() { updated_.notify_all(); }

private:
    std::mutex mutex_;
    std::condition_variable updated_;
    protocol::PoseFrame latest_{};
    uint64_t generation_ = 0;
};

} // namespace axrb::linux_host
