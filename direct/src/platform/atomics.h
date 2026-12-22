#pragma once
// Atomic instructions on guest memory, by address and width, as the guest's own
// atomics have them: sequentially consistent, on plain words that translated
// code also changes. They may fault; faults.h contains that.

#include <cstdint>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace axrb::atomics {

// The old value; `bytes` is 1, 2, 4 or 8. `desired` was stored if it equals `expected`.
inline uint64_t compare_exchange(uint64_t address, uint64_t expected, uint64_t desired, int bytes) {
#ifdef _MSC_VER
    switch (bytes) {
        case 1:
            return static_cast<uint8_t>(_InterlockedCompareExchange8(reinterpret_cast<volatile char*>(address), static_cast<char>(desired),
                                                                     static_cast<char>(expected)));
        case 2:
            return static_cast<uint16_t>(_InterlockedCompareExchange16(reinterpret_cast<volatile short*>(address),
                                                                       static_cast<short>(desired), static_cast<short>(expected)));
        case 4:
            return static_cast<uint32_t>(_InterlockedCompareExchange(reinterpret_cast<volatile long*>(address), static_cast<long>(desired),
                                                                     static_cast<long>(expected)));
        default:
            return static_cast<uint64_t>(_InterlockedCompareExchange64(reinterpret_cast<volatile long long*>(address),
                                                                       static_cast<long long>(desired), static_cast<long long>(expected)));
    }
#else
    switch (bytes) {
        case 1: return __sync_val_compare_and_swap(reinterpret_cast<uint8_t*>(address), static_cast<uint8_t>(expected), static_cast<uint8_t>(desired));
        case 2: return __sync_val_compare_and_swap(reinterpret_cast<uint16_t*>(address), static_cast<uint16_t>(expected), static_cast<uint16_t>(desired));
        case 4: return __sync_val_compare_and_swap(reinterpret_cast<uint32_t*>(address), static_cast<uint32_t>(expected), static_cast<uint32_t>(desired));
        default: return __sync_val_compare_and_swap(reinterpret_cast<uint64_t*>(address), expected, desired);
    }
#endif
}

// 16 bytes, 16-aligned: `expected` becomes the old value, true when it was exchanged.
inline bool compare_exchange_pair(uint64_t address, uint64_t expected[2], uint64_t low, uint64_t high) {
#ifdef _MSC_VER
    return _InterlockedCompareExchange128(reinterpret_cast<volatile long long*>(address), static_cast<long long>(high),
                                          static_cast<long long>(low), reinterpret_cast<long long*>(expected)) != 0;
#else
    using Pair = unsigned __int128;
    const Pair old = (static_cast<Pair>(expected[1]) << 64) | expected[0];
    const Pair seen = __sync_val_compare_and_swap(reinterpret_cast<Pair*>(address), old, (static_cast<Pair>(high) << 64) | low);
    expected[0] = static_cast<uint64_t>(seen);
    expected[1] = static_cast<uint64_t>(seen >> 64);
    return seen == old;
#endif
}

// The old value.
inline uint64_t exchange(uint64_t address, uint64_t value, int bytes) {
#ifdef _MSC_VER
    switch (bytes) {
        case 1: return static_cast<uint8_t>(_InterlockedExchange8(reinterpret_cast<volatile char*>(address), static_cast<char>(value)));
        case 2: return static_cast<uint16_t>(_InterlockedExchange16(reinterpret_cast<volatile short*>(address), static_cast<short>(value)));
        case 4: return static_cast<uint32_t>(_InterlockedExchange(reinterpret_cast<volatile long*>(address), static_cast<long>(value)));
        default: return static_cast<uint64_t>(_InterlockedExchange64(reinterpret_cast<volatile long long*>(address), static_cast<long long>(value)));
    }
#else
    switch (bytes) {
        case 1: return __atomic_exchange_n(reinterpret_cast<uint8_t*>(address), static_cast<uint8_t>(value), __ATOMIC_SEQ_CST);
        case 2: return __atomic_exchange_n(reinterpret_cast<uint16_t*>(address), static_cast<uint16_t>(value), __ATOMIC_SEQ_CST);
        case 4: return __atomic_exchange_n(reinterpret_cast<uint32_t*>(address), static_cast<uint32_t>(value), __ATOMIC_SEQ_CST);
        default: return __atomic_exchange_n(reinterpret_cast<uint64_t*>(address), value, __ATOMIC_SEQ_CST);
    }
#endif
}

// Acquires. The address need not be aligned where the processor allows that.
inline uint64_t load(uint64_t address, int bytes) {
    uint64_t value;
    switch (bytes) {
        case 1: value = *reinterpret_cast<volatile uint8_t*>(address); break;
        case 2: value = *reinterpret_cast<volatile uint16_t*>(address); break;
        case 4: value = *reinterpret_cast<volatile uint32_t*>(address); break;
        default: value = *reinterpret_cast<volatile uint64_t*>(address); break;
    }
#ifdef _MSC_VER
    _ReadWriteBarrier();  // x86 needs no more
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return value;
}

// Releases.
inline void store(uint64_t address, uint64_t value, int bytes) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    switch (bytes) {
        case 1: *reinterpret_cast<volatile uint8_t*>(address) = static_cast<uint8_t>(value); break;
        case 2: *reinterpret_cast<volatile uint16_t*>(address) = static_cast<uint16_t>(value); break;
        case 4: *reinterpret_cast<volatile uint32_t*>(address) = static_cast<uint32_t>(value); break;
        default: *reinterpret_cast<volatile uint64_t*>(address) = value; break;
    }
#ifdef _MSC_VER
    _ReadWriteBarrier();
#endif
}

inline void full_barrier() {
#ifdef _MSC_VER
    volatile long sink = 0;
    _InterlockedExchange(&sink, 1);  // a locked instruction: cheaper than mfence
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

}  // namespace axrb::atomics
