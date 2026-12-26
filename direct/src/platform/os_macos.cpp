// os.h where macOS has its own way: the clock of mach_absolute_time, dispatch
// semaphores, quality of service, Mach's thread and memory figures, MAP_JIT.

#include "os_posix.h"

#include "../log.h"
#include "text.h"
#include "host_fs.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
extern "C" {  // which the header leaves to C++
#include <mach/thread_state.h>
}
#include <pthread/qos.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace axrb::os {

// --- time ---------------------------------------------------------------------

// The clock of mach_absolute_time, in nanoseconds: the bridge to RinCast and
// Metal's presentation times count it too.
int64_t ticks_now() { return static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); }

void sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    static const mach_timebase_info_data_t base = [] {
        mach_timebase_info_data_t b{};
        mach_timebase_info(&b);
        return b;
    }();
    // Apple Silicon counts at 24 MHz: 125/3 ns a tick. The product stays in
    // range for sleeps of months.
    const uint64_t ticks = static_cast<uint64_t>(ns) * base.denom / base.numer;
    const uint64_t until = mach_absolute_time() + ticks;
    while (mach_wait_until(until) == KERN_ABORTED) {
    }
}

Semaphore::Semaphore() : handle_(dispatch_semaphore_create(0)) {}
Semaphore::~Semaphore() { dispatch_release(static_cast<dispatch_semaphore_t>(handle_)); }
void Semaphore::post() { dispatch_semaphore_signal(static_cast<dispatch_semaphore_t>(handle_)); }
bool Semaphore::wait(int64_t timeout_ns) {
    return dispatch_semaphore_wait(static_cast<dispatch_semaphore_t>(handle_),
                                   timeout_ns < 0 ? DISPATCH_TIME_FOREVER : dispatch_time(DISPATCH_TIME_NOW, timeout_ns)) == 0;
}

// --- threads ------------------------------------------------------------------

ThreadId thread_id() {
    static thread_local ThreadId id = [] {
        uint64_t value = 0;
        pthread_threadid_np(nullptr, &value);
        return static_cast<ThreadId>(value);
    }();
    return id;
}

SystemTimes system_cpu_times() {
    host_cpu_load_info_data_t load{};
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    const mach_port_t host = mach_host_self();
    const kern_return_t result = host_statistics(host, HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&load), &count);
    mach_port_deallocate(mach_task_self(), host);
    if (result != KERN_SUCCESS) return {};
    constexpr uint64_t kTick = 10000000;
    return {load.cpu_ticks[CPU_STATE_IDLE] * kTick, load.cpu_ticks[CPU_STATE_SYSTEM] * kTick,
            (static_cast<uint64_t>(load.cpu_ticks[CPU_STATE_USER]) + load.cpu_ticks[CPU_STATE_NICE]) * kTick};
}

CpuTimes times_of(pthread_t thread) {
    thread_basic_info_data_t info{};
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    const mach_port_t port = pthread_mach_thread_np(thread);
    if (port == MACH_PORT_NULL || thread_info(port, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &count) != KERN_SUCCESS)
        return {};
    auto ns = [](const time_value_t& t) { return static_cast<int64_t>(t.seconds) * 1000000000 + t.microseconds * 1000; };
    return {ns(info.user_time), ns(info.system_time)};
}

// The scheduler goes by quality of service: it decides about performance and
// efficiency cores and how far timers may be put off. A thread can only set
// its own; for another one, its priority within its class is all there is.
void apply_nice(ThreadState& state, int nice, bool calling_thread) {
    if (calling_thread) {
        const qos_class_t qos = nice < 5 ? QOS_CLASS_USER_INTERACTIVE : nice < 15 ? QOS_CLASS_USER_INITIATED : QOS_CLASS_UTILITY;
        // Within the class, 0 is the highest: threads that asked for more than
        // others keep that order.
        const int relative = nice <= -16 ? 0 : nice <= -8 ? -2 : nice < 5 ? -4 : 0;
        pthread_set_qos_class_self_np(qos, relative);
        return;
    }
    // This takes a thread out of the QoS system for good, so only for those
    // that should fall behind.
    if (nice < 5) return;
    sched_param param{};
    int policy = 0;
    if (pthread_getschedparam(state.thread, &policy, &param) != 0) return;
    param.sched_priority = nice < 15 ? 25 : 15;
    pthread_setschedparam(state.thread, SCHED_OTHER, &param);
}

void set_this_thread_name(const char* utf8) { pthread_setname_np(utf8); }
void thread_set_name(Thread thread, const char* utf8) {
    if (pthread_equal(thread->thread, pthread_self())) pthread_setname_np(utf8);
}
void this_thread_is_interactive() { pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, -4); }
void this_thread_is_background() { pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0); }

uint32_t current_processor() {
    size_t cpu = 0;
    if (__builtin_available(macOS 11.0, *)) {
        if (pthread_cpu_number_np(&cpu) == 0) return static_cast<uint32_t>(cpu);
    }
    return 0;
}

void barrier_all_threads() {
    // No membarrier() here. Reading another thread's registers makes the
    // kernel stop it, or wait until it has left its processor, and either is a
    // full barrier on it: what .NET and HotSpot's port do too.
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return;
    const mach_port_t self = pthread_mach_thread_np(pthread_self());
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        if (threads[i] != self) {
            uintptr_t sp = 0, registers[128];
            size_t n = 128;
            thread_get_register_pointer_values(threads[i], &sp, &n, registers);
        }
        mach_port_deallocate(mach_task_self(), threads[i]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_act_t));
    __sync_synchronize();
}

// --- process ------------------------------------------------------------------

void random_bytes(void* out, size_t size) { arc4random_buf(out, size); }

MemoryStatus memory_status() {
    MemoryStatus status;
    size_t size = sizeof status.total;
    sysctlbyname("hw.memsize", &status.total, &size, nullptr, 0);
    vm_statistics64_data_t vm{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    vm_size_t page = 0;
    const mach_port_t host = mach_host_self();
    host_page_size(host, &page);
    // What the system can hand out without taking it from a program: free
    // pages and those that only cache files.
    if (host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS)
        status.available = (static_cast<uint64_t>(vm.free_count) + vm.inactive_count + vm.purgeable_count) * page;
    mach_port_deallocate(mach_task_self(), host);
    task_vm_info_data_t task{};
    count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&task), &count) == KERN_SUCCESS)
        status.process_private = task.phys_footprint, status.process_resident = task.resident_size, status.process_peak = task.resident_size_peak;
    return status;
}

std::string locales() {
    std::string list;
    CFArrayRef languages = CFLocaleCopyPreferredLanguages();
    for (CFIndex i = 0; languages && i < CFArrayGetCount(languages); ++i) {
        char tag[64];
        if (!CFStringGetCString(static_cast<CFStringRef>(CFArrayGetValueAtIndex(languages, i)), tag, sizeof tag, kCFStringEncodingUTF8)) continue;
        if (!list.empty()) list += ',';
        list += tag;
    }
    if (languages) CFRelease(languages);
    return list;
}

std::string user_languages() { return locales(); }

std::wstring library_file_name(const wchar_t* name) { return std::wstring(L"lib") + name + L".dylib"; }

std::wstring application_data_directory() {
    const std::wstring home = environment(L"HOME");
    return home.empty() ? home : home + L"/Library/Application Support";
}

std::wstring program_directory() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> path(size + 1);
    if (_NSGetExecutablePath(path.data(), &size) != 0) return L"./";
    char real[PATH_MAX];
    const std::string file = realpath(path.data(), real) ? real : path.data();
    return widen(file.substr(0, file.rfind('/') + 1));
}

// --- memory that is run ---------------------------------------------------------

int compare_text(const char16_t* a, size_t a_length, const char16_t* b, size_t b_length) {
    const auto text = [](const char16_t* units, size_t length) {
        return CFStringCreateWithCharacters(nullptr, reinterpret_cast<const UniChar*>(units), static_cast<CFIndex>(length));
    };
    CFStringRef first = text(a, a_length), second = text(b, b_length);
    const CFComparisonResult order = CFStringCompare(first, second, kCFCompareLocalized);
    CFRelease(first);
    CFRelease(second);
    return static_cast<int>(order);
}

void* code_allocate(size_t bytes) {
    void* at = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    return at == MAP_FAILED ? nullptr : at;
}

void write_code(void* to, const void* from, size_t bytes) {
#if defined(__aarch64__)
    // All of the thread's MAP_JIT pages turn writable and back: code of this
    // process that runs on this thread meanwhile (there is none) would fault.
    pthread_jit_write_protect_np(0);
    std::memcpy(to, from, bytes);
    pthread_jit_write_protect_np(1);
#else
    std::memcpy(to, from, bytes);
#endif
    sys_icache_invalidate(to, bytes);
}

}  // namespace axrb::os
