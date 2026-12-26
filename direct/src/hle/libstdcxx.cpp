// Android's system libstdc++.so: the minimal C++ runtime (operator new and
// delete, thread-safe static initialisation guards, pure virtual calls) that
// libraries built against the old "system" STL link.

#include "hle.h"
#include "libc.h"

#include "loader.h"

#include "../cpu.h"
#include "../log.h"

#include <atomic>

namespace axrb::hle {

namespace {
using namespace libc;

// Android's library does not throw: a failed allocation ends in abort().
void* new_(CallArg call, size_t n) {
    void* p = gmalloc(n ? n : 1);
    if (!p) {
        if (host_call_in_jit()) throw RetryInRunLoop{};  // where abort_app can be called
        LOGE("libstdc++", "operator new(%zu): out of memory", n);
        abort_app(call->thread(), "operator new");
    }
    return p;
}
void* new_nothrow_(size_t n, const void*) { return gmalloc(n ? n : 1); }
void delete_(void* p) { gfree(p); }
void delete_sized_(void* p, size_t) { gfree(p); }
void delete_nothrow_(void* p, const void*) { gfree(p); }

// Bionic's guard protocol on the first 32-bit word (the compiler's inline
// check reads its low byte): 0 not started, 1 complete, 0x100 under way,
// 0x200 under way with waiters.
constexpr uint32_t kNotStarted = 0, kComplete = 1, kUnderway = 0x100, kWaiters = 0x200;
constexpr u64 kFutexWaitPrivate = 0 | 128, kFutexWakePrivate = 1 | 128;

std::atomic<uint32_t>& word(uint64_t* guard) { return *reinterpret_cast<std::atomic<uint32_t>*>(guard); }

int cxa_guard_acquire_(uint64_t* guard) {
    auto& w = word(guard);
    uint32_t v = w.load(std::memory_order_acquire);
    for (;;) {
        if (v == kComplete) return 0;
        if (v == kNotStarted) {
            if (w.compare_exchange_weak(v, kUnderway, std::memory_order_acquire)) return 1;
            continue;
        }
        if (v == kUnderway && !w.compare_exchange_weak(v, kWaiters, std::memory_order_acquire)) continue;
        sys_raw(98, reinterpret_cast<u64>(guard), kFutexWaitPrivate, kWaiters, 0);
        v = w.load(std::memory_order_acquire);
    }
}
void cxa_guard_release_(uint64_t* guard) {
    if (word(guard).exchange(kComplete, std::memory_order_release) == kWaiters)
        sys_raw(98, reinterpret_cast<u64>(guard), kFutexWakePrivate, INT32_MAX);
}
void cxa_guard_abort_(uint64_t* guard) {
    if (word(guard).exchange(kNotStarted, std::memory_order_release) == kWaiters)
        sys_raw(98, reinterpret_cast<u64>(guard), kFutexWakePrivate, INT32_MAX);
}

void cxa_pure_virtual_(CallArg call) {
    LOGE("libstdc++", "pure virtual function called from %s", describe_guest_address(call->lr()).c_str());
    abort_app(call->thread(), "pure virtual call");
}

}  // namespace

void register_libstdcxx() {
    HostLibrary& lib = host_library("libstdc++.so");
    lib.data("_ZSt7nothrow", 1, 8);  // std::nothrow
    lib.fn<&new_>("_Znwm");
    lib.fn<&new_>("_Znam");
    lib.fn<&new_nothrow_>("_ZnwmRKSt9nothrow_t");
    lib.fn<&new_nothrow_>("_ZnamRKSt9nothrow_t");
    lib.fn<&delete_>("_ZdlPv");
    lib.fn<&delete_>("_ZdaPv");
    lib.fn<&delete_sized_>("_ZdlPvm");
    lib.fn<&delete_sized_>("_ZdaPvm");
    lib.fn<&delete_nothrow_>("_ZdlPvRKSt9nothrow_t");
    lib.fn<&delete_nothrow_>("_ZdaPvRKSt9nothrow_t");
    lib.fn<&cxa_guard_acquire_>("__cxa_guard_acquire", HostCallMode::RunLoop);
    lib.fn<&cxa_guard_release_>("__cxa_guard_release");
    lib.fn<&cxa_guard_abort_>("__cxa_guard_abort");
    lib.fn<&cxa_pure_virtual_>("__cxa_pure_virtual", HostCallMode::RunLoop);
    lib.fn<&cxa_pure_virtual_>("__cxa_deleted_virtual", HostCallMode::RunLoop);
}

}  // namespace axrb::hle
