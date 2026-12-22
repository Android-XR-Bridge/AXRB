// Plays haptic effects whose strength changes (meta_extensions.h) on a runtime
// that knows only vibrations of one strength: each stretch is sent when it is
// due, the first by the caller, the others by a thread of the player's.

#pragma once

#include "meta_extensions.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <vector>

namespace axrb::hle::xrmeta {

struct HapticTarget {
    uint64_t session, action, subaction_path;
    bool operator<(const HapticTarget& o) const {
        return std::tie(session, action, subaction_path) < std::tie(o.session, o.action, o.subaction_path);
    }
};

class HapticPlayer {
public:
    // Sends one vibration to the runtime. Called with the player's lock held:
    // after stop() or clear() returned, no call with that target is in progress
    // or will come, so its handles can be destroyed.
    using Apply = std::function<XrResult(const HapticTarget&, float amplitude, XrDuration duration)>;

    explicit HapticPlayer(Apply apply) : apply_(std::move(apply)) {}
    HapticPlayer(const HapticPlayer&) = delete;
    HapticPlayer& operator=(const HapticPlayer&) = delete;
    ~HapticPlayer() {
        {
            std::lock_guard<std::mutex> held(lock_);
            quit_ = true;
            effects_.clear();
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    // Replaces what plays on the target, or with `append` follows it. The
    // result is the runtime's for the first stretch, if that is sent now.
    XrResult play(const HapticTarget& target, std::vector<HapticSegment> segments, bool append) {
        if (segments.empty()) return XR_SUCCESS;
        std::lock_guard<std::mutex> held(lock_);
        const auto now = Clock::now();
        auto it = effects_.find(target);
        if (it != effects_.end() && append) {
            Effect& effect = it->second;
            // Joined to what waits, never to the stretch already sent.
            std::vector<HapticSegment> waiting(effect.segments.begin() + static_cast<ptrdiff_t>(effect.next), effect.segments.end());
            for (const HapticSegment& s : segments) add_segment(waiting, s);
            effect.segments = std::move(waiting);
            effect.next = 0;
            return XR_SUCCESS;
        }
        Effect effect{std::move(segments), 0, now};
        const XrResult r = send(target, effect);
        // XR_SESSION_NOT_FOCUSED and the like: nothing plays, now or later.
        if (r != XR_SUCCESS) {
            effects_.erase(target);
            return r;
        }
        effects_[target] = std::move(effect);
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        wake_.notify_all();
        return r;
    }

    // Nanoseconds still to play on the target.
    XrDuration pending(const HapticTarget& target) {
        std::lock_guard<std::mutex> held(lock_);
        auto it = effects_.find(target);
        if (it == effects_.end()) return 0;
        XrDuration sum = std::max<XrDuration>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(it->second.due - Clock::now()).count());
        for (size_t i = it->second.next; i < it->second.segments.size(); ++i) sum += std::max<XrDuration>(0, it->second.segments[i].duration);
        return sum;
    }

    void stop(const HapticTarget& target) {
        std::lock_guard<std::mutex> held(lock_);
        effects_.erase(target);
    }
    void stop_action(uint64_t action) {
        std::lock_guard<std::mutex> held(lock_);
        std::erase_if(effects_, [&](const auto& e) { return e.first.action == action; });
    }
    void clear() {
        std::lock_guard<std::mutex> held(lock_);
        effects_.clear();
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Effect {
        std::vector<HapticSegment> segments;
        size_t next;
        Clock::time_point due;  // when the stretch being played ends
    };

    XrResult send(const HapticTarget& target, Effect& effect) {  // lock_ held
        const HapticSegment s = effect.segments[effect.next++];
        effect.due += std::chrono::nanoseconds(std::max<XrDuration>(s.duration, 0));
        // A little longer when more follows: no gap if that is sent late.
        const bool more = effect.next < effect.segments.size();
        return apply_(target, s.amplitude, s.duration > 0 && more ? s.duration + kHapticStep / 2 : s.duration);
    }

    void run() {
        std::unique_lock<std::mutex> held(lock_);
        while (!quit_) {
            if (effects_.empty()) {
                wake_.wait(held);
                continue;
            }
            auto first = std::min_element(effects_.begin(), effects_.end(),
                                          [](const auto& a, const auto& b) { return a.second.due < b.second.due; });
            const auto due = first->second.due;
            if (Clock::now() < due) {
                wake_.wait_until(held, due);
                continue;  // the effects may be others now
            }
            Effect& effect = first->second;
            if (effect.next >= effect.segments.size() || send(first->first, effect) != XR_SUCCESS) effects_.erase(first);
        }
    }

    Apply apply_;
    std::mutex lock_;
    std::condition_variable wake_;
    std::map<HapticTarget, Effect> effects_;
    std::thread thread_;
    bool quit_ = false;
};

}  // namespace axrb::hle::xrmeta
