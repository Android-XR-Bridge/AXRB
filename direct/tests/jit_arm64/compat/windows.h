// The few Win32 calls direct/tests/jitfuzz/jitfuzz.cpp makes, for Linux and
// macOS: the same source runs there as it does on Windows.
#pragma once

#include <sched.h>
#include <sys/mman.h>
#include <time.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <thread>

using DWORD = unsigned;
using DWORD_PTR = uintptr_t;
using HANDLE = void*;
union LARGE_INTEGER {
    long long QuadPart;
};

constexpr DWORD MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000;
constexpr DWORD PAGE_READWRITE = 4;

// At the given address or not at all.
inline void* VirtualAlloc(void* address, size_t size, DWORD, DWORD) {
#ifdef MAP_FIXED_NOREPLACE
    void* p = mmap(address, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
#else
    void* p = mmap(address, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    if (p == MAP_FAILED) return nullptr;
    if (address && p != address) {
        munmap(p, size);
        return nullptr;
    }
    return p;
}

inline void Sleep(DWORD ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

inline int QueryPerformanceCounter(LARGE_INTEGER* value) {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    value->QuadPart = now.tv_sec * 1000000000ll + now.tv_nsec;
    return 1;
}
inline int QueryPerformanceFrequency(LARGE_INTEGER* value) {
    value->QuadPart = 1000000000ll;
    return 1;
}
inline uint64_t GetTickCount64() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<uint64_t>(now.QuadPart / 1000000);
}

// Pinning only steadies the benchmarks.
inline HANDLE GetCurrentThread() { return nullptr; }
inline DWORD GetCurrentProcessorNumber() { return 0; }
inline DWORD_PTR SetThreadAffinityMask(HANDLE, DWORD_PTR) { return 1; }
