// Lock-free caches for the Vulkan dispatch path (vk_texture.cpp): commands run
// on every render thread of a game, thousands of times per frame, so a lookup
// must not take a lock, allocate or share a written cache line.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace axrb::vkcache {

// Values by the address of a string literal (a command name at a call site):
// the name is not hashed or compared, so two call sites naming the same
// command simply get an entry each. Entries are never removed. find() is
// wait-free; insert() is lock-free and may be called concurrently.
template <size_t Capacity>
class LiteralCache {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0, "capacity must be a power of two");

public:
    // nullptr if the key has no (complete) entry.
    void* find(const char* key) const {
        size_t i = slot(key);
        for (size_t probe = 0; probe < Capacity; ++probe, i = (i + 1) & (Capacity - 1)) {
            const char* k = slots_[i].key.load(std::memory_order_acquire);
            if (k == key) return slots_[i].value.load(std::memory_order_acquire);
            if (!k) return nullptr;
        }
        return nullptr;
    }

    // False if the table is full (the caller then looks the value up each time).
    // A null value is not stored.
    bool insert(const char* key, void* value) {
        if (!key || !value) return false;
        size_t i = slot(key);
        for (size_t probe = 0; probe < Capacity; ++probe, i = (i + 1) & (Capacity - 1)) {
            const char* k = slots_[i].key.load(std::memory_order_acquire);
            if (!k && slots_[i].key.compare_exchange_strong(k, key, std::memory_order_acq_rel)) k = key;
            if (k == key) {
                slots_[i].value.store(value, std::memory_order_release);
                return true;
            }
        }
        return false;
    }

    size_t size() const {
        size_t n = 0;
        for (const Slot& s : slots_) n += s.key.load(std::memory_order_relaxed) != nullptr;
        return n;
    }

private:
    struct Slot {
        std::atomic<const char*> key{nullptr};
        std::atomic<void*> value{nullptr};
    };
    static size_t slot(const char* key) {
        // Literals are a few bytes apart: mix the address (Fibonacci hashing).
        const uint64_t h = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(key)) * 0x9e3779b97f4a7c15ull;
        return static_cast<size_t>(h >> 32) & (Capacity - 1);
    }
    Slot slots_[Capacity];
};

// A thread's last lookup in a table that changes rarely (the devices): valid
// while the table's generation is the one the lookup was made at.
template <typename Key, typename Value>
struct GenerationCache {
    uint64_t generation = 0;  // 0: empty (table generations start at 1)
    Key key{};
    Value value{};

    bool hit(uint64_t current, const Key& k) const { return generation == current && key == k; }
    void set(uint64_t current, const Key& k, Value v) {
        generation = current;
        key = k;
        value = static_cast<Value&&>(v);
    }
};

}  // namespace axrb::vkcache
