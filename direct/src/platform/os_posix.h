#pragma once
// Shared by os_posix.cpp, os_macos.cpp and os_linux.cpp.

#include "os.h"

#include <pthread.h>

#include <atomic>

namespace axrb::os {

// What one thread sleeps on: a count that posts add to. Waits may end early.
class Semaphore {
public:
    Semaphore();
    ~Semaphore();
    Semaphore(const Semaphore&) = delete;
    Semaphore& operator=(const Semaphore&) = delete;
    void post();
    // False after `timeout_ns` (kForever: never).
    bool wait(int64_t timeout_ns);

private:
#ifdef __APPLE__
    void* handle_;  // dispatch_semaphore_t
#else
    std::atomic<uint32_t> count_{0};
#endif
};

struct ThreadState {
    std::atomic<int> references{1};
    pthread_t thread{};
    ThreadEntry entry = nullptr;
    void* param = nullptr;
    ThreadId id = 0;
    std::atomic<int> nice{0};
    Event go = nullptr;    // thread_resume
    Event done = nullptr;  // manual reset: the thread has ended
    bool started_here = false;
};

// Per system.
CpuTimes times_of(pthread_t thread);
void apply_nice(ThreadState& state, int nice, bool calling_thread);

}  // namespace axrb::os
