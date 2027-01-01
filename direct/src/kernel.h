#pragma once

#include "linux.h"
#include "platform/os.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Dynarmic {
class ExclusiveMonitor;
namespace A64 {
class Jit;
}
}  // namespace Dynarmic

namespace axrb {

class GuestCpu;  // cpu.cpp: Dynarmic callbacks + Jit for one thread
class OpenFile;

using Vec128 = std::array<uint64_t, 2>;

// A complete arm64 user register state, as saved around host calls, signal
// frames and thread creation.
struct CpuContext {
    uint64_t x[31] = {};
    uint64_t sp = 0;
    uint64_t pc = 0;
    uint32_t pstate = 0;
    uint32_t fpcr = 0;
    uint32_t fpsr = 0;
    Vec128 v[32] = {};
};

struct GuestCpuDeleter {
    void operator()(GuestCpu* cpu) const;  // cpu.cpp
};

// One guest thread = one host thread = one Dynarmic Jit.
struct GuestThread {
    int tid = 0;
    std::string name = "main";
    std::unique_ptr<GuestCpu, GuestCpuDeleter> cpu;
    uint64_t tpidr = 0;
    uint64_t clear_child_tid = 0;
    uint64_t robust_list = 0;
    uint64_t robust_list_len = 0;

    // Signals.
    std::mutex signal_lock;
    uint64_t sigmask = 0;
    std::atomic<uint64_t> pending{0};
    std::deque<linux_abi::ksiginfo> pending_info;
    linux_abi::kstack_t altstack{0, linux_abi::SS_DISABLE_, 0, 0};
    std::atomic<bool> in_handler{false};
    // sigsuspend/ppoll/epoll_pwait run with a temporary mask; the handler's
    // frame must record (and sigreturn restore) the original.
    bool restore_sigmask = false;
    uint64_t saved_sigmask = 0;

    // Blocking: every interruptible wait sleeps on `event`; anything that can
    // end the wait (a futex wake, data on a pipe, a signal) sets it.
    os::Event event = nullptr;
    std::atomic<bool> interrupt{false};
    // Set while the thread is blocked in a host call, for diagnostics.
    std::atomic<const char*> blocked_in{nullptr};

    // Translation ahead of execution (jit_warm.cpp). The group of threads that
    // share this thread's name, -1 until it compiled code.
    std::atomic<int> jit_group{-1};
    std::string jit_group_name;  // the owner's copy, to notice a rename
    // Blocks the thread compiled or first ran since the translator thread took them.
    struct JitEvent {
        uint64_t pc;
        uint32_t fpcr;
        int16_t group;
        bool ran_ahead_block;  // compiled ahead, not by the thread
    };
    std::mutex jit_events_lock;
    std::vector<JitEvent> jit_events;
    // The translator thread's progress through the group's blocks.
    int jit_warm_group = -1;
    size_t jit_warm_shared = 0, jit_warm_ready = 0;
    // How many blocks of its group's profile the thread executed: as the profile
    // is in the order they were first needed, about how far it got through it.
    std::atomic<size_t> jit_profile_frontier{0};

    // Host side.
    os::Thread host_thread = nullptr;
    os::ThreadId host_tid = 0;
    int processor_id = -1;  // none yet
    int call_depth = 0;  // nested host -> guest calls in progress
    uint64_t host_calls = 0;  // statistics: host functions called (owner thread only)
    // Statistics (owner thread only): futex waits, those that slept, the time
    // slept (performance-counter ticks), wakes sent and wakes that found a waiter.
    uint64_t futex_waits = 0, futex_sleeps = 0, futex_sleep_ticks = 0, futex_wakes = 0, futex_wake_hits = 0;
    bool force_run_loop = false;  // the next host call runs from the run loop (RetryInRunLoop)
    bool in_jit_call = false;     // a host function runs inside translated code (host_call_in_jit)
    bool exited = false;
    int exit_code = 0;

    // Thread-local scratch for host code acting for this thread.
    void* jni_env = nullptr;   // guest JNIEnv*, when attached to the VM
    void* java_thread = nullptr;

    GuestThread();
    ~GuestThread();
};

GuestThread* current_thread();
void set_current_thread(GuestThread* thread);

// Thrown (as a C++ exception) out of the run loop when a thread calls exit:
// unwinds any nested host frames back to the thread's entry.
struct ThreadExit {
    int code;
};

// Process-wide state.
struct Process {
    int pid = 0;
    uint32_t uid = 10123, gid = 10123;
    std::string cwd = "/";
    uint32_t umask = 022;
    std::string cmdline;  // argv joined with NULs
    std::string exe_path;
    // /proc/self/status tells of no more resident memory than an app on a
    // device can have (the HLE runtime). The process has more than that: the
    // translators, HotSpot and the graphics driver live in it.
    bool cap_resident = false;
    uint64_t start_stack = 0;  // Initial SP, Linux /proc/<pid>/stat field 28.
    std::vector<uint64_t> auxv;
    std::string package;
    // The most physical memory guest code is told of (engines pick quality
    // tiers by it); 0: all of it. A Quest 3's by default.
    uint64_t memory_cap = 8ull << 30;
    // What guest code is told about memory in use: what the process has in
    // physical memory (the HLE runtime). Otherwise a share of what is mapped,
    // which counts address space that was only reserved.
    bool measured_memory = false;

    // Signal dispositions (index = signal number).
    std::mutex sigaction_lock;
    std::array<linux_abi::ksigaction, 65> actions{};

    std::mutex threads_lock;
    std::map<int, GuestThread*> threads;
    std::atomic<int> next_tid{0};

    std::array<linux_abi::krlimit, 16> rlimits{};
    Dynarmic::ExclusiveMonitor* monitor = nullptr;
    std::atomic<bool> exiting{false};
};

Process& process();
// Physical memory as guest code sees it (Process.memory_cap).
uint64_t guest_total_memory();
uint64_t guest_free_memory();
// The numbers behind sysinfo, /proc, sysconf and ActivityManager with
// Process.measured_memory, in bytes, taken together so that they fit.
struct GuestMemory {
    uint64_t total;      // MemTotal
    uint64_t available;  // MemAvailable, ActivityManager's availMem
    uint64_t free;       // MemFree, sysinfo's freeram: the rest of the available caches files
    uint64_t resident;   // the process's own: VmRSS
};
GuestMemory guest_memory();

// Interruptible blocking. Returns 0 if `ready` became true, -EINTR when a
// signal must be handled, -ETIMEDOUT on timeout (deadline in QPC ticks, 0 =
// forever, -1 = poll once). What comes true by the clock alone wakes nobody:
// `next` says in how many nanoseconds to ask `ready` again (-1: no need to).
int64_t block_until(GuestThread& thread, const std::function<bool()>& ready, int64_t deadline_ticks,
                    const char* why, const std::function<int64_t()>& next = {});
using os::ticks_now;
using os::ticks_per_second;
int64_t ticks_from_timespec_relative(const linux_abi::ktimespec& ts);
// Linux's epoll, with EPOLLET, for the HLE runtime, which calls this before it
// makes a file or a socket. Without it (the ART-based mode) epoll ignores
// EPOLLET, and neither the wait queues nor the sockets count anything.
void use_linux_epoll();
bool linux_epoll();
// A list of threads to wake when some object changes. A copy is the same
// queue: it keeps the queue, but not the object, alive.
class WaitQueue {
public:
    void add(GuestThread* thread);
    void remove(GuestThread* thread);
    // Every thread wakes, whatever changed. `events` is for edges(): what may
    // have become ready (POLLIN, POLLOUT; POLLERR or POLLHUP for a change of
    // state, which concerns everybody), 0 for nothing.
    void wake_all(uint32_t events = ~0u);
    // Counts the wakes that concern `events`, for LinuxEpollFile. A caller that
    // reads it before it looks at the object misses nothing: what changes after
    // the look is counted later.
    uint64_t edges(uint32_t events) const;
    bool operator==(const WaitQueue& other) const { return state_ == other.state_; }

    // Is told by wake_all, in the thread that calls it, that `key` changed. It
    // must take no lock that is held around a wake_all. For LinuxEpollFile, too.
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void changed(int key) = 0;
    };
    void listen(std::shared_ptr<Listener> who, int key, uint32_t events);
    void unlisten(const Listener* who, int key);

private:
    struct Listening {
        std::shared_ptr<Listener> who;
        int key;
        uint32_t events;
    };
    struct State {
        std::mutex lock;
        std::vector<GuestThread*> waiters;
        std::vector<Listening> listeners;
        std::atomic<uint64_t> readable{0}, writable{0}, changed{0};
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

// Syscall entry from the run loop (x8 = number, x0..x5 = arguments).
int64_t do_syscall(GuestThread& thread, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                   uint64_t a4, uint64_t a5);
const char* syscall_name(uint64_t nr);

// Subsystems (each in its own file).
int64_t sys_files(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled);
int64_t sys_threads(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled);
int64_t sys_signals(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled);
int64_t sys_net(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled);

int64_t sys_memory(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled);
int64_t sys_misc(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled);

// Wakes up to `count` guest threads waiting on the futex word at `address`.
int64_t wake_futex(uint64_t address, int count);
int64_t wake_futex_bitset(uint64_t address, int count, uint32_t bitset);
// What the waiters of futex operation `op` on `address` are found by.
uint64_t futex_key(uint64_t address, int op);
// Completes a non-blocking syscall (clock reads, futex wakes) for x[8] with
// arguments in x[0..5] directly from translated code. Returns false, without
// side effects, for anything that needs the regular syscall path.
bool fast_syscall(uint64_t* x);
void register_main_thread(GuestThread* thread);
void finish_thread(GuestThread& thread);
int guest_cpu_count();
// Commits pages of guest mappings on first touch (a vectored exception handler,
// signal handlers elsewhere). Called again once the Java VM runs, which puts
// handlers of its own in front.
void install_fault_handler();

// Host time sources.
using os::realtime_ns;
int64_t monotonic_ns();
// Calls per syscall number, for the profiler.
extern std::atomic<uint64_t> g_syscall_counts[512];
// Sampled guest stacks of syscalls ((nr, frames) -> samples), while enabled.
extern std::atomic<bool> g_syscall_stacks_enabled;
extern std::mutex g_syscall_stacks_lock;
extern std::map<std::pair<uint64_t, std::vector<uint64_t>>, uint64_t> g_syscall_stacks;
const char* syscall_name(uint64_t nr);

// Delivers pending, unblocked signals to `thread` (called between guest
// instructions, i.e. from the run loop). Returns true if a frame was pushed.
bool deliver_signals(GuestThread& thread);
// Whether a system call that a signal has just interrupted (-EINTR) is made
// again once the signal's handler has run. As on Linux (signal(7)): the handler
// has SA_RESTART, and the call waits for data, room, a connection or a futex,
// without a timeout of its own or of its socket. The ART-based mode does not
// ask: there such a call returns EINTR.
bool restarts_after_signal(GuestThread& thread, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a3);
// Queues a signal for one thread and wakes it.
int64_t send_signal(GuestThread& target, int signal, const linux_abi::ksiginfo& info);
// Sends the signal `info` tells of to the process, as the kernel does: to a
// thread that does not block it or waits for it in rt_sigtimedwait, the first
// thread before others. While there is none it belongs to the process, until
// a thread unblocks it or waits for it.
int64_t signal_process(const linux_abi::ksiginfo& info);
// After `thread`'s signal mask changed: what belongs to the process and the
// mask lets through now.
void take_process_signals(GuestThread& thread);
// Makes the system calls (kill, rt_sigqueueinfo) use signal_process: the HLE
// runtime only. Without it such a signal stays with the first thread.
void use_process_signals();
// A synchronous fault in guest code (bad memory, undefined instruction).
void raise_fault(GuestThread& thread, int signal, int code, uint64_t address);
// Gives the process `handler` for the signals of a crash, as Android's linker
// does before the app starts (debuggerd_handler.cpp): what an app's own crash
// handler finds as the old one, and passes the signal on to. The HLE runtime
// only; the ART-based mode runs Android's linker, which installs its own.
void set_crash_handler(uint64_t handler);
// What that handler does: ends the process with a report of the crash.
// `siginfo` and `ucontext` are the arguments it was called with.
[[noreturn]] void crash_handler(GuestThread& thread, int signal, uint64_t siginfo, uint64_t ucontext);

}  // namespace axrb
