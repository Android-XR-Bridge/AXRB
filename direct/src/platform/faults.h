#pragma once
// Accesses to guest memory that may fault. The runtime reads and writes where
// the guest's pointers point; a bad one is an error for the guest, not the end
// of the process. Windows contains such a fault with structured exceptions.
// Elsewhere a signal handler does (faults_posix.cpp): it knows the copy
// routine by its address and the other places by a record of where to go back.

#include <cstddef>
#include <cstdint>

#ifdef _WIN32
#include <intrin.h>
#include <windows.h>
#else
#include <setjmp.h>
#endif

namespace axrb::faults {

// All false when an address was bad; what was done until then stays done.
bool copy(void* to, const void* from, size_t bytes);
// Reads a byte every `step` bytes: a first touch makes the pages present.
bool touch(uint64_t start, uint64_t end, uint64_t step);
// The length of a string of at most `max` bytes.
bool string_length(const char* text, size_t max, size_t* length);

#ifdef _WIN32

namespace detail {
inline int filter(const EXCEPTION_POINTERS* info, uint64_t* address) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    if (address) *address = info->ExceptionRecord->ExceptionInformation[1];
    return EXCEPTION_EXECUTE_HANDLER;
}
}  // namespace detail

// Runs `body`, which must not own anything with a destructor. False, and the
// address, when it touched memory it may not.
template <class F>
bool guarded(F&& body, uint64_t* address = nullptr) {
    __try {
        body();
        return true;
    } __except (detail::filter(GetExceptionInformation(), address)) {
        return false;
    }
}

#else

namespace detail {
struct Guard {
    jmp_buf back;
    Guard* outer;
    uint64_t address;
};
Guard*& current();  // of the calling thread
}  // namespace detail

template <class F>
bool guarded(F&& body, uint64_t* address = nullptr) {
    detail::Guard*& current = detail::current();
    detail::Guard guard;
    guard.outer = current;
    if (_setjmp(guard.back) != 0) {
        detail::current() = guard.outer;
        if (address) *address = guard.address;
        return false;
    }
    current = &guard;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    body();
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    current = guard.outer;
    return true;
}

// Takes SIGSEGV and SIGBUS. `first_touch` is asked first and may make the page
// accessible; what is neither that nor guarded goes to the handler installed
// before. Called again after somebody else took the signals (the JVM does), it
// puts this one in front of theirs.
using FirstTouch = bool (*)(uint64_t address, bool write);
void install(FirstTouch first_touch);

#endif

}  // namespace axrb::faults
