#pragma once

#include "image_frame.h"
#include "layer_color.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace axrb::linux_host {

// One composition layer as received: a projection (two eyes), one or two
// packed quads, an equirect sphere, or a legacy untagged image.
struct ReceivedLayer {
    protocol::ImageFrameHeader header{};
    protocol::ImageProjection projection{};
    std::shared_ptr<const std::vector<uint8_t>> pixels; // Wire layout: slices, rows bottom-up.
    uint64_t id = 0;                // Unique per received layer; identifies uploaded content.
    bool runtimeColor = false;      // Apply colors via XR_KHR_composition_layer_color_scale_bias.
};

// The ordered stack the game submitted in one xrEndFrame. An empty
// composition is an explicit "no layers" frame (ImageFrameHeader v12).
struct Composition {
    uint64_t sequence = 0;
    bool empty = false;
    std::vector<ReceivedLayer> layers;
    std::chrono::steady_clock::time_point receivedAt{};
};

// Latest-frame-wins handoff between the image receiver and the frame loop.
class FrameStore {
public:
    void store(std::shared_ptr<const Composition> next)
    {
        const uint64_t sequence = next->sequence;
        const bool empty = next->empty;
        const protocol::ImageFrameHeader first = next->layers.empty() ? protocol::ImageFrameHeader{} : next->layers.front().header;
        {
            std::lock_guard lock(mutex_);
            latest_.swap(next);
        }
        updated_.notify_all();
        const auto delivered = delivered_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (delivered % 300 == 0) {
            const auto nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            std::fprintf(stderr, "AXRB Delivered: total=%llu steady_ns=%lld sequence=%llu width=%u height=%u layers=%u%s\n",
                static_cast<unsigned long long>(delivered), static_cast<long long>(nowNs),
                static_cast<unsigned long long>(sequence), first.width, first.height, first.layers,
                empty ? " empty" : "");
        }
        // The previous composition is released outside the lock.
    }

    std::shared_ptr<const Composition> snapshot()
    {
        std::lock_guard lock(mutex_);
        return latest_;
    }

    bool needs_newer(uint64_t sequence)
    {
        std::lock_guard lock(mutex_);
        return latest_ && !latest_->empty && latest_->sequence <= sequence;
    }

    void wait_for_newer(uint64_t sequence, std::chrono::nanoseconds timeout)
    {
        std::unique_lock lock(mutex_);
        updated_.wait_for(lock, timeout, [&] {
            return latest_ && (latest_->sequence > sequence || latest_->empty);
        });
    }

    uint64_t delivered() const { return delivered_.load(std::memory_order_relaxed); }

    // A new guest connection restarts frame sequences (a relaunched game).
    void new_stream() { stream_.fetch_add(1, std::memory_order_relaxed); }
    uint64_t stream() const { return stream_.load(std::memory_order_relaxed); }

private:
    std::mutex mutex_;
    std::condition_variable updated_;
    std::shared_ptr<const Composition> latest_;
    std::atomic<uint64_t> delivered_{0};
    std::atomic<uint64_t> stream_{0};
};

} // namespace axrb::linux_host
