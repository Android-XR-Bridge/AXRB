#include "clock.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <time.h>
#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif
#endif

namespace axrb::hle::rincast {

#if defined(_WIN32)

int64_t now_ns() {
    static const int64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    // In two parts: the counter times 1e9 does not fit 64 bits for long.
    return c.QuadPart / frequency * 1000000000 + c.QuadPart % frequency * 1000000000 / frequency;
}

namespace {
// One timer per thread that paces something, closed when the thread ends.
struct Timer {
    HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    Timer() {
        if (!handle) handle = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);  // before Windows 10 1803
    }
    ~Timer() {
        if (handle) CloseHandle(handle);
    }
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;
};
}  // namespace

void sleep_until_ns(int64_t time) {
    const int64_t left = time - now_ns();
    if (left < 100) return;
    thread_local Timer timer;
    LARGE_INTEGER relative;
    relative.QuadPart = -(left / 100);
    if (timer.handle && SetWaitableTimer(timer.handle, &relative, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer.handle, INFINITE);
    else Sleep(static_cast<DWORD>(left / 1000000));
}

#elif defined(__APPLE__)

int64_t now_ns() { return static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); }

void sleep_until_ns(int64_t time) {
    const int64_t left = time - now_ns();
    if (left <= 0) return;
    // CLOCK_UPTIME_RAW is mach_absolute_time in nanoseconds.
    static const mach_timebase_info_data_t base = [] {
        mach_timebase_info_data_t b;
        mach_timebase_info(&b);
        return b;
    }();
    mach_wait_until(mach_absolute_time() + static_cast<uint64_t>(left) * base.denom / base.numer);
}

#else

int64_t now_ns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t{t.tv_sec} * 1000000000 + t.tv_nsec;
}

void sleep_until_ns(int64_t time) {
    if (time <= now_ns()) return;
    const timespec t{static_cast<time_t>(time / 1000000000), static_cast<long>(time % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
}

#endif

}  // namespace axrb::hle::rincast
