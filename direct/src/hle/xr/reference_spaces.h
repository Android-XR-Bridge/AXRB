#pragma once

#include <openxr/openxr.h>
#include <deque>
#include <map>
#include <mutex>

namespace axrb::hle::xrframe {

// Unity can replace its app space on the main thread while the previous
// projection is still queued on the render thread. SteamVR rejects that
// entire frame if its space was already destroyed. Keep the host handle
// through the current submission and one pipelined frame. Session teardown
// implicitly destroys all child handles, including any still pending.
class ReferenceSpaces {
    struct Pending { XrSpace space; unsigned frames; };
    std::mutex mutex_;
    std::map<XrSpace, XrSession> live_;
    std::map<XrSession, std::deque<Pending>> pending_;
public:
    void add(XrSession session, XrSpace space) {
        std::lock_guard lock(mutex_);
        live_[space] = session;
    }
    template<class Destroy>
    XrResult retire(XrSpace space, Destroy destroy) {
        XrSpace release = space;
        {
            std::lock_guard lock(mutex_);
            auto it = live_.find(space);
            if (it != live_.end()) {
                auto& queue = pending_[it->second];
                live_.erase(it);
                queue.push_back({space, 2});
                if (queue.size() <= 64) return XR_SUCCESS; // bounded even without submissions
                release = queue.front().space;
                queue.pop_front();
            } else {
                for (const auto& entry : pending_)
                    for (const auto& p : entry.second)
                        if (p.space == space) return XR_ERROR_HANDLE_INVALID;
            }
        }
        // Other kinds of space pass through synchronously.
        return destroy(release);
    }
    template<class Destroy>
    void submitted(XrSession session, Destroy destroy) {
        XrSpace due[64];
        unsigned count = 0;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_.find(session);
            if (it == pending_.end()) return;
            auto& queue = it->second;
            for (auto& p : queue) --p.frames;
            while (!queue.empty() && !queue.front().frames) {
                due[count++] = queue.front().space;
                queue.pop_front();
            }
            if (queue.empty()) pending_.erase(it);
        }
        for (unsigned i = 0; i < count; ++i) destroy(due[i]);
    }
    void forget(XrSession session) {
        std::lock_guard lock(mutex_);
        pending_.erase(session);
        for (auto it = live_.begin(); it != live_.end(); )
            if (it->second == session) it = live_.erase(it);
            else ++it;
    }
    void clear() {
        std::lock_guard lock(mutex_);
        live_.clear();
        pending_.clear();
    }
};

}  // namespace axrb::hle::xrframe
