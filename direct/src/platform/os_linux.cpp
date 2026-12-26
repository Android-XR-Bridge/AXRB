// os.h where Linux has its own way. The macOS port is developed and tested on
// Linux as well: everything outside this file and os_macos.cpp is shared.

#include "os_posix.h"

#include "../log.h"
#include "text.h"

#include <linux/futex.h>
#include <linux/membarrier.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace axrb::os {

int64_t ticks_now() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000 + now.tv_nsec;
}

void sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    timespec left{ns / 1000000000, ns % 1000000000};
    while (clock_nanosleep(CLOCK_MONOTONIC, 0, &left, &left) == EINTR) {
    }
}

Semaphore::Semaphore() = default;
Semaphore::~Semaphore() = default;

void Semaphore::post() {
    count_.fetch_add(1, std::memory_order_release);
    syscall(SYS_futex, reinterpret_cast<uint32_t*>(&count_), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

bool Semaphore::wait(int64_t timeout_ns) {
    for (bool timed_out = false;;) {
        uint32_t count = count_.load(std::memory_order_acquire);
        while (count)
            if (count_.compare_exchange_weak(count, count - 1, std::memory_order_acquire)) return true;
        if (timed_out) return false;
        timespec timeout{timeout_ns / 1000000000, timeout_ns % 1000000000};
        const long r = syscall(SYS_futex, reinterpret_cast<uint32_t*>(&count_), FUTEX_WAIT_PRIVATE, 0, timeout_ns < 0 ? nullptr : &timeout,
                               nullptr, 0);
        // A signal ends the wait early, as wait_any allows.
        if (r != 0 && errno != EAGAIN) timed_out = true;
    }
}

ThreadId thread_id() {
    static thread_local const ThreadId id = static_cast<ThreadId>(syscall(SYS_gettid));
    return id;
}

SystemTimes system_cpu_times() {
    unsigned long long user = 0, nice = 0, system = 0, idle = 0;
    if (FILE* file = std::fopen("/proc/stat", "r")) {
        if (std::fscanf(file, "cpu %llu %llu %llu %llu", &user, &nice, &system, &idle) != 4) user = nice = system = idle = 0;
        std::fclose(file);
    }
    constexpr uint64_t kTick = 10000000;
    return {idle * kTick, system * kTick, (user + nice) * kTick};
}

CpuTimes times_of(pthread_t thread) {
    clockid_t clock;
    timespec now{};
    if (pthread_getcpuclockid(thread, &clock) != 0 || clock_gettime(clock, &now) != 0) return {};
    return {static_cast<int64_t>(now.tv_sec) * 1000000000 + now.tv_nsec, 0};
}

void apply_nice(ThreadState& state, int nice, bool) {
    // Raising it needs a privilege; then the thread stays as it is.
    if (state.id) setpriority(PRIO_PROCESS, state.id, nice);
}

void set_this_thread_name(const char* utf8) {
    char name[16]{};
    std::strncpy(name, utf8, sizeof name - 1);
    pthread_setname_np(pthread_self(), name);
}
void thread_set_name(Thread thread, const char* utf8) {
    char name[16]{};
    std::strncpy(name, utf8, sizeof name - 1);
    pthread_setname_np(thread->thread, name);
}
void this_thread_is_interactive() {}
void this_thread_is_background() { setpriority(PRIO_PROCESS, thread_id(), 5); }

uint32_t current_processor() {
    const int cpu = sched_getcpu();
    return cpu < 0 ? 0 : static_cast<uint32_t>(cpu);
}

void barrier_all_threads() {
    static const bool registered = syscall(SYS_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED, 0, 0) == 0;
    if (!registered || syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0, 0) != 0) __sync_synchronize();
}

void random_bytes(void* out, size_t size) {
    auto* at = static_cast<uint8_t*>(out);
    while (size) {
        const ssize_t got = getrandom(at, size, 0);
        if (got <= 0) continue;
        at += got;
        size -= static_cast<size_t>(got);
    }
}

MemoryStatus memory_status() {
    MemoryStatus status;
    if (FILE* file = std::fopen("/proc/meminfo", "r")) {
        char line[160];
        unsigned long long kb;
        while (std::fgets(line, sizeof line, file)) {
            if (std::sscanf(line, "MemTotal: %llu", &kb) == 1) status.total = kb << 10;
            if (std::sscanf(line, "MemAvailable: %llu", &kb) == 1) status.available = kb << 10;
        }
        std::fclose(file);
    }
    if (FILE* file = std::fopen("/proc/self/statm", "r")) {
        unsigned long long size = 0, resident = 0;
        if (std::fscanf(file, "%llu %llu", &size, &resident) == 2) 
            status.process_private = status.process_resident = resident * static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
        std::fclose(file);
    }
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) status.process_peak = static_cast<uint64_t>(usage.ru_maxrss) << 10;
    return status;
}

std::string locales() {
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* value = getenv(name);
        if (!value || !*value) continue;
        std::string tag(value, std::strcspn(value, ".@"));
        for (char& c : tag)
            if (c == '_') c = '-';
        return tag == "C" || tag == "POSIX" ? "" : tag;
    }
    return "";
}

std::string user_languages() {
    // gettext's list, "ca:es:en_US"
    const char* value = getenv("LANGUAGE");
    std::string list = value ? value : "";
    for (char& c : list) c = c == ':' ? ',' : c == '_' ? '-' : c;
    return list.empty() ? locales() : list;
}

std::wstring library_file_name(const wchar_t* name) { return std::wstring(L"lib") + name + L".so"; }

std::wstring application_data_directory() {
    if (std::wstring named = environment(L"XDG_DATA_HOME"); !named.empty()) return named;
    const std::wstring home = environment(L"HOME");
    return home.empty() ? home : home + L"/.local/share";
}

std::wstring program_directory() {
    char path[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof path);
    if (n <= 0) return L"./";
    const std::string file(path, static_cast<size_t>(n));
    return widen(file.substr(0, file.rfind('/') + 1));
}

int compare_text(const char16_t* a, size_t a_length, const char16_t* b, size_t b_length) {
    return wcscoll(from_utf16(a, a_length).c_str(), from_utf16(b, b_length).c_str());
}

void* code_allocate(size_t bytes) {
    void* at = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return at == MAP_FAILED ? nullptr : at;
}

void write_code(void* to, const void* from, size_t bytes) {
    std::memcpy(to, from, bytes);
    __builtin___clear_cache(static_cast<char*>(to), static_cast<char*>(to) + bytes);
}

}  // namespace axrb::os
