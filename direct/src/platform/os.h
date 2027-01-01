#pragma once
// What the HLE runtime needs of the host's operating system: time, blocking,
// threads, memory figures, libraries. On Windows these are the Win32 calls
// themselves, inline; os_posix.cpp has them for macOS (os_macos.cpp) and for
// Linux (os_linux.cpp), where the port is tested. Files are in host_fs.h, the
// pages of the guest's memory in pages.h, faults in faults.h.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace axrb::os {

// --- time ---------------------------------------------------------------------

// The host's monotonic counter: the performance counter on Windows,
// mach_absolute_time's clock in nanoseconds on macOS.
#ifdef _WIN32
inline int64_t ticks_now() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<int64_t>(now.QuadPart);
}
#else
int64_t ticks_now();
#endif
int64_t ticks_per_second();
int64_t realtime_ns();        // since 1970
int64_t process_cpu_ns();     // kernel and user time of all threads
int64_t thread_cpu_ns();      // of the calling thread
struct CpuTimes {
    int64_t user_ns = 0, kernel_ns = 0;
};
CpuTimes process_cpu_times();
struct SystemTimes {
    uint64_t idle_ns = 0, kernel_ns = 0, user_ns = 0;  // of all processors since the start
};
SystemTimes system_cpu_times();
CpuTimes thread_cpu_times();
void sleep_ms(uint32_t milliseconds);
// Sleeps to the resolution of the host's best timer.
void sleep_ns(int64_t nanoseconds);

// --- events -------------------------------------------------------------------

// Win32's events, which the runtime's blocking is written in: setting one that
// nobody waits for is remembered. An auto-reset event lets one waiter through.
#ifdef _WIN32
using Event = HANDLE;
inline Event event_create(bool manual_reset = false, bool set = false) { return CreateEventW(nullptr, manual_reset, set, nullptr); }
inline void event_close(Event event) { CloseHandle(event); }
inline void event_set(Event event) { SetEvent(event); }
inline void event_reset(Event event) { ResetEvent(event); }
// Another reference to the event, closed on its own.
inline Event event_duplicate(Event event) {
    HANDLE copy = nullptr;
    DuplicateHandle(GetCurrentProcess(), event, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS);
    return copy;
}
#else
struct EventState;
using Event = EventState*;
Event event_create(bool manual_reset = false, bool set = false);
void event_close(Event event);
void event_set(Event event);
void event_reset(Event event);
Event event_duplicate(Event event);
#endif
constexpr int64_t kForever = -1;
// Waits until one of the events is set: its index, or -1 after `timeout_ns`.
int wait_any(const Event* events, int count, int64_t timeout_ns = kForever);
inline bool event_wait(Event event, int64_t timeout_ns = kForever) { return wait_any(&event, 1, timeout_ns) == 0; }

// --- locks --------------------------------------------------------------------

// A small lock held shared or exclusively, never by one thread twice. No
// owner, so another thread may unlock it.
#ifdef _WIN32
class SharedLock {
public:
    void lock() { AcquireSRWLockExclusive(&lock_); }
    bool try_lock() { return TryAcquireSRWLockExclusive(&lock_) != 0; }
    void unlock() { ReleaseSRWLockExclusive(&lock_); }
    void lock_shared() { AcquireSRWLockShared(&lock_); }
    void unlock_shared() { ReleaseSRWLockShared(&lock_); }

private:
    SRWLOCK lock_ = SRWLOCK_INIT;
};
#else
class SharedLock {
public:
    void lock();
    bool try_lock();
    void unlock();
    void lock_shared();
    void unlock_shared();

private:
    // Holders: -1 exclusive, else the number of shared ones.
    int32_t state_ = 0;
};
#endif

// --- threads ------------------------------------------------------------------

#ifdef _WIN32
using Thread = HANDLE;
using ThreadId = DWORD;
inline ThreadId thread_id() { return GetCurrentThreadId(); }
inline void yield() { SwitchToThread(); }
inline void cpu_relax() { YieldProcessor(); }
#else
struct ThreadState;
using Thread = ThreadState*;
using ThreadId = uint32_t;
ThreadId thread_id();
void yield();
inline void cpu_relax() {
#if defined(__aarch64__)
    __asm__ volatile("yield");
#else
    __asm__ volatile("pause");
#endif
}
#endif
using ThreadEntry = void (*)(void* param);
// Starts a thread with a stack of its own. `suspended`: it waits for
// thread_resume before it runs `entry`. `id` may be null; it becomes 0 where
// only the thread itself can ask for its id (not Windows). Null on failure.
Thread thread_start(ThreadEntry entry, void* param, size_t stack_bytes, bool suspended, ThreadId* id);
void thread_resume(Thread thread);
// A handle on the calling thread, however it was started.
Thread thread_self();
void thread_close(Thread thread);
void thread_wait(Thread thread);  // until it has ended
CpuTimes thread_times(Thread thread);
// Linux's nice value as the host's priority.
void thread_set_nice(Thread thread, int nice);
void set_this_thread_name(const char* utf8);
// macOS names only the calling thread; another one's name is left as it was.
void thread_set_name(Thread thread, const char* utf8);
// The calling thread's work is on a frame's deadline: guest threads.
void this_thread_is_interactive();
void this_thread_is_background();
int processor_count();        // that this process may use
uint32_t current_processor();
// Every other thread of the process passes a full memory barrier.
void barrier_all_threads();

// --- process ------------------------------------------------------------------

uint32_t process_id();
// Timed waits stay exact when nobody sees the process's windows. Windows 11 ignores
// timeBeginPeriod from the time they are minimised, covered or closed: a wait of
// 1 ms then takes up to 15.6. False where the system does not know the setting
// (Windows 10, which does not do that either). Nothing to do on macOS, where
// display_macos.mm keeps App Nap away, and on Linux.
bool keep_timer_resolution_when_hidden();
bool process_running(uint32_t id);  // or it cannot be told
// Ends the process at once: no destructors, no atexit.
[[noreturn]] void exit_process(int code);
// What exit_process does first: set by a runtime that can have something left to
// save. It runs on any thread in any state, a signal handler included, so it may
// only look, sleep and log, for a limited time.
inline std::atomic<void (*)()> g_before_exit{nullptr};
inline void before_exit() {
    if (void (*const save)() = g_before_exit.load()) save();
}
void random_bytes(void* out, size_t size);
struct MemoryStatus {
    uint64_t total = 0, available = 0;
    uint64_t process_private = 0;  // memory this process has for itself
    uint64_t process_resident = 0;  // in physical memory
    uint64_t process_peak = 0;     // the most it had in physical memory
};
MemoryStatus memory_status();
// IANA name of the time zone ("Europe/Berlin"); UTC when unknown.
std::string time_zone();
struct ZoneOffsets {
    int64_t standard = 0, summer = 0;  // seconds east of UTC; equal without summer time
};
ZoneOffsets zone_offsets();
// The user's display languages in preference order ("de-DE,en-US").
std::string locales();
// The languages the user can read, in preference order: also those that the PC itself is not shown in.
std::string user_languages();
// The order of two UTF-16 texts for the user's language: negative, 0, positive.
int compare_text(const char16_t* a, size_t a_length, const char16_t* b, size_t b_length);
std::wstring environment(const wchar_t* name);  // empty when it is not set
void set_environment(const char* name, const char* value);  // null: removes it

// Runs a program without a window and waits for it: its exit code, or -1 with
// `error` set when it cannot be started.
int run_program(const std::wstring& program, const std::vector<std::wstring>& arguments, std::string* error = nullptr);

// --- libraries ----------------------------------------------------------------

// Null when there is none; `error` then says why.
void* library_open(const std::wstring& path, std::string* error = nullptr);
void* library_symbol(void* library, const char* name);
void library_close(void* library);
// The file name of a shared library on this host: name.dll, libname.dylib, libname.so.
std::wstring library_file_name(const wchar_t* name);
// Where programs keep their data for the user (%LOCALAPPDATA%, ~/Library/Application Support).
std::wstring application_data_directory();
// Where the program's file is, with a separator at the end.
std::wstring program_directory();
// "module+0x123 (symbol)" for a host address, in reports.
std::string describe_host_address(const void* address);

// --- memory that is run ---------------------------------------------------------

// Pages for code the runtime writes itself (JNI stubs). They are written
// through write_code only: Apple Silicon maps them writable or executable,
// per thread, never both.
void* code_allocate(size_t bytes);
void write_code(void* to, const void* from, size_t bytes);

}  // namespace axrb::os
