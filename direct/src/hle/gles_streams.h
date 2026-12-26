#pragma once
// Buffers of OpenGL ES apps that are written anew for every batch, although
// the app calls them GL_STATIC_DRAW: glBufferData(null), glMapBuffer, drawing,
// and again (cocos2d-x 3.11 to 3.17 does this).
//
// ANGLE keeps static buffers in the graphics card's memory, where the
// processor cannot write: every map makes it submit what was drawn so far,
// copy the buffer and wait for the card. For such buffers, libgles.cpp passes
// on GL_DYNAMIC_DRAW, which means memory that both reach.
//
// That memory has its price, so only buffers of this kind get it. The card
// draws a large mesh from it several times slower: a buffer must have been
// filled and mapped several times in a row, quickly, and be small. The
// processor reads from it very slowly: a buffer the app ever mapped to read,
// or to change a part and keep the rest, is left alone from then on.
//
// No OpenGL in here. Safe from any thread.

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <utility>

namespace axrb::hle {

class StreamBuffers {
public:
    static constexpr int kFills = 8;                       // in a row, before a buffer counts as one
    static constexpr int64_t kSoon = 250'000'000;          // ns between two of them
    static constexpr int64_t kMaxSize = int64_t{2} << 20;  // cocos2d-x's largest has 1.5 MiB
    enum Access : unsigned { kRead = 1, kWrite = 2, kInvalidateRange = 4, kInvalidateBuffer = 8, kUnsynchronized = 32 };

    // Contexts that share objects have the same names for them.
    void context_created(uint64_t context, uint64_t shared) {
        std::lock_guard<std::mutex> held(lock_);
        const auto it = groups_.find(shared);
        // One that shares with an unknown context is unknown. Never removed: a destroyed context may still be current.
        groups_[context] = !shared ? ++last_group_ : it != groups_.end() ? it->second : 0;
    }

    // Whether a buffer was filled again so quickly that it may be one. Until then only filled()
    // and context_created() need calling: most apps fill each static buffer once.
    bool any() const { return any_.load(std::memory_order_relaxed); }

    // glBufferData(size, null, GL_STATIC_DRAW): whether the host gets GL_DYNAMIC_DRAW.
    bool filled(uint64_t context, int name, int64_t size, int64_t now) {
        std::lock_guard<std::mutex> held(lock_);
        Buffer* b = find(context, name);
        if (!b) {
            const auto group = groups_.find(context);
            if (group == groups_.end() || !group->second || !name || size > kMaxSize) return false;
            b = &buffers_[{group->second, name}];
        }
        const bool soon = size <= kMaxSize && now - b->time < kSoon, again = soon && b->mapped && !b->unfit;
        if (soon) any_.store(true, std::memory_order_relaxed);
        b->fills = again ? b->fills + 1 : 0;
        b->changed = b->fills >= kFills;
        b->size = size, b->time = now, b->mapped = false;
        return b->changed;
    }
    // Any other glBufferData, or glBufferStorageEXT.
    void replaced(uint64_t context, int name) {
        std::lock_guard<std::mutex> held(lock_);
        if (Buffer* b = find(context, name)) *b = {.unfit = b->unfit};
    }
    // A negative length means all of it.
    void mapped(uint64_t context, int name, int64_t offset, int64_t length, unsigned access) {
        std::lock_guard<std::mutex> held(lock_);
        Buffer* b = find(context, name);
        if (!b) return;
        const bool whole = length < 0 || (offset == 0 && length == b->size);
        const bool fresh = access & (kInvalidateBuffer | kUnsynchronized) || (!b->mapped && (whole || access & kInvalidateRange));
        if (access & kRead || (b->size && !fresh)) b->unfit = true;
        b->mapped = true;
    }
    void deleted(uint64_t context, int name) {
        std::lock_guard<std::mutex> held(lock_);
        if (const auto group = groups_.find(context); group != groups_.end()) buffers_.erase({group->second, name});
    }
    // Whether the host has another usage than the app gave.
    bool changed(uint64_t context, int name) {
        std::lock_guard<std::mutex> held(lock_);
        const Buffer* b = find(context, name);
        return b && b->changed;
    }

private:
    struct Buffer {
        int64_t size = 0, time = 0;  // of the last glBufferData(null, GL_STATIC_DRAW), 0 after another one
        int fills = 0;
        bool mapped = false;  // since then
        bool unfit = false, changed = false;
    };
    Buffer* find(uint64_t context, int name) {
        const auto group = groups_.find(context);
        if (group == groups_.end()) return nullptr;
        const auto it = buffers_.find({group->second, name});
        return it == buffers_.end() ? nullptr : &it->second;
    }

    std::mutex lock_;
    std::map<uint64_t, uint64_t> groups_;  // by context
    uint64_t last_group_ = 0;
    std::map<std::pair<uint64_t, int>, Buffer> buffers_;  // by group and name
    std::atomic<bool> any_{false};
};

}  // namespace axrb::hle
