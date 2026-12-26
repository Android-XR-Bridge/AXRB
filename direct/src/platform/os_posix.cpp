// os.h on macOS and Linux: what POSIX has for both. os_macos.cpp and
// os_linux.cpp have the rest.

#include "os_posix.h"

#include "../log.h"
#include "text.h"
#include "host_fs.h"

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

extern char** environ;

namespace axrb::os {

// --- time ---------------------------------------------------------------------

int64_t ticks_per_second() { return 1000000000; }

int64_t realtime_ns() {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000 + now.tv_nsec;
}

namespace {
int64_t nanoseconds(const timeval& t) { return static_cast<int64_t>(t.tv_sec) * 1000000000 + t.tv_usec * 1000; }
}  // namespace

CpuTimes process_cpu_times() {
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return {};
    return {nanoseconds(usage.ru_utime), nanoseconds(usage.ru_stime)};
}

CpuTimes thread_cpu_times() { return times_of(pthread_self()); }

int64_t process_cpu_ns() {
    timespec now{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000 + now.tv_nsec;
}

int64_t thread_cpu_ns() {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000 + now.tv_nsec;
}

void sleep_ms(uint32_t ms) {
    if (ms) sleep_ns(static_cast<int64_t>(ms) * 1000000);
    else yield();
}

// --- events -------------------------------------------------------------------

namespace {

// One thread's wait, on one or several events.
struct Waiter {
    Semaphore* sleeping;
    std::atomic<bool> told{false};  // posted since it last looked
};

struct WaitNode {
    Waiter* waiter = nullptr;
    WaitNode* prev = nullptr;
    WaitNode* next = nullptr;
};

Semaphore& thread_semaphore() {
    static thread_local Semaphore semaphore;
    return semaphore;
}

}  // namespace

struct EventState {
    std::atomic<bool> set{false};
    const bool manual;
    std::atomic<int> references{1};
    // Waiters queued here, readable without the lock: setting an event nobody
    // waits for is one store.
    std::atomic<int> waiting{0};
    std::mutex lock;
    WaitNode* head = nullptr;

    explicit EventState(bool manual_reset, bool initially) : set(initially), manual(manual_reset) {}

    bool take() {
        if (manual) return set.load(std::memory_order_seq_cst);
        return set.load(std::memory_order_seq_cst) && set.exchange(false, std::memory_order_seq_cst);
    }
    void add(WaitNode* node) {
        std::lock_guard<std::mutex> held(lock);
        node->prev = nullptr;
        node->next = head;
        if (head) head->prev = node;
        head = node;
        waiting.fetch_add(1, std::memory_order_seq_cst);
    }
    void remove(WaitNode* node) {
        std::lock_guard<std::mutex> held(lock);
        (node->prev ? node->prev->next : head) = node->next;
        if (node->next) node->next->prev = node->prev;
        waiting.fetch_sub(1, std::memory_order_relaxed);
    }
};

Event event_create(bool manual_reset, bool set) { return new EventState(manual_reset, set); }

void event_close(Event event) {
    if (event && event->references.fetch_sub(1, std::memory_order_acq_rel) == 1) delete event;
}

Event event_duplicate(Event event) {
    event->references.fetch_add(1, std::memory_order_relaxed);
    return event;
}

void event_set(Event event) {
    // The store comes before the look at `waiting`, a waiter's announcement
    // before its look at `set`: one of the two sees the other.
    event->set.store(true, std::memory_order_seq_cst);
    if (!event->waiting.load(std::memory_order_seq_cst)) return;
    std::lock_guard<std::mutex> held(event->lock);
    // All of them: the first to look takes an auto-reset event, the others
    // sleep again. Nearly every event has a single waiter.
    for (WaitNode* node = event->head; node; node = node->next)
        if (!node->waiter->told.exchange(true, std::memory_order_acq_rel)) node->waiter->sleeping->post();
}

void event_reset(Event event) { event->set.store(false, std::memory_order_seq_cst); }

int wait_any(const Event* events, int count, int64_t timeout_ns) {
    auto look = [&] {
        for (int i = 0; i < count; ++i)
            if (events[i]->take()) return i;
        return -1;
    };
    if (const int got = look(); got >= 0 || timeout_ns == 0) return got;
    constexpr int kMost = 64;
    count = std::min(count, kMost);
    const int64_t deadline = timeout_ns < 0 ? 0 : ticks_now() + timeout_ns;
    Waiter waiter{&thread_semaphore()};
    WaitNode nodes[kMost];
    for (int i = 0; i < count; ++i) {
        nodes[i].waiter = &waiter;
        events[i]->add(&nodes[i]);
    }
    int got;
    for (;;) {
        got = look();
        if (got >= 0) break;
        int64_t left = kForever;
        if (timeout_ns >= 0 && (left = deadline - ticks_now()) <= 0) break;
        // An early end (a post left from an earlier wait) only looks again.
        waiter.sleeping->wait(left);
        waiter.told.store(false, std::memory_order_seq_cst);
    }
    for (int i = 0; i < count; ++i) events[i]->remove(&nodes[i]);
    return got;
}

// --- locks --------------------------------------------------------------------

void SharedLock::lock() {
    for (int spins = 0; !try_lock(); ++spins) spins < 64 ? cpu_relax() : yield();
}
bool SharedLock::try_lock() {
    int32_t free = 0;
    return __atomic_load_n(&state_, __ATOMIC_RELAXED) == 0 &&
           __atomic_compare_exchange_n(&state_, &free, -1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
void SharedLock::unlock() { __atomic_store_n(&state_, 0, __ATOMIC_RELEASE); }
void SharedLock::lock_shared() {
    for (int spins = 0;; ++spins) {
        int32_t held = __atomic_load_n(&state_, __ATOMIC_RELAXED);
        if (held >= 0 && __atomic_compare_exchange_n(&state_, &held, held + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        spins < 64 ? cpu_relax() : yield();
    }
}
void SharedLock::unlock_shared() { __atomic_fetch_sub(&state_, 1, __ATOMIC_RELEASE); }

// --- threads ------------------------------------------------------------------

namespace {

thread_local ThreadState* t_state = nullptr;

void* thread_main(void* param) {
    auto* state = static_cast<ThreadState*>(param);
    t_state = state;
    state->id = thread_id();
    if (state->go) event_wait(state->go);
    state->entry(state->param);
    event_set(state->done);
    thread_close(state);
    return nullptr;
}

}  // namespace

void yield() { sched_yield(); }

Thread thread_start(ThreadEntry entry, void* param, size_t stack_bytes, bool suspended, ThreadId* id) {
    auto* state = new ThreadState;
    state->entry = entry;
    state->param = param;
    state->go = event_create();
    state->done = event_create(true);
    state->started_here = true;
    state->references = 2;  // the caller's and the thread's own
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, stack_bytes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    const int error = pthread_create(&state->thread, &attributes, thread_main, state);
    pthread_attr_destroy(&attributes);
    if (error) {
        state->references = 1;
        thread_close(state);
        return nullptr;
    }
    if (id) *id = 0;  // known to the thread only; nothing here asks for it before it runs
    if (!suspended) thread_resume(state);
    return state;
}

void thread_resume(Thread thread) { event_set(thread->go); }

Thread thread_self() {
    if (!t_state) {
        // A thread of somebody else's (the JVM's): its end is not seen here.
        auto* state = new ThreadState;
        state->thread = pthread_self();
        state->id = thread_id();
        return state;
    }
    t_state->references.fetch_add(1, std::memory_order_relaxed);
    return t_state;
}

void thread_close(Thread thread) {
    if (!thread || thread->references.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    if (thread->go) event_close(thread->go);
    if (thread->done) event_close(thread->done);
    delete thread;
}

void thread_wait(Thread thread) {
    if (thread->done) event_wait(thread->done);
}

CpuTimes thread_times(Thread thread) {
    // A thread that has ended has no times to ask for any more, and its
    // pthread_t may be another's.
    if (!thread || (thread->done && event_wait(thread->done, 0))) return {};
    return times_of(thread->thread);
}

void thread_set_nice(Thread thread, int nice) {
    if (!thread) {
        ThreadState self;
        self.thread = pthread_self();
        apply_nice(self, nice, true);
        return;
    }
    if (thread->done && event_wait(thread->done, 0)) return;
    thread->nice = nice;
    apply_nice(*thread, nice, pthread_equal(thread->thread, pthread_self()));
}

int processor_count() {
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? static_cast<int>(n) : 1;
}

// --- process ------------------------------------------------------------------

bool keep_timer_resolution_when_hidden() { return true; }
void exit_process(int code) {
    before_exit();
    _exit(code & 0xff);
}

uint32_t process_id() { return static_cast<uint32_t>(getpid()); }

bool process_running(uint32_t id) { return kill(static_cast<pid_t>(id), 0) == 0 || errno != ESRCH; }

ZoneOffsets zone_offsets() {
    // The offsets in the middle of this year's winter and summer: `timezone`
    // and `daylight` say whether the zone ever had summer time, not whether it has.
    const time_t now = time(nullptr);
    tm date{};
    localtime_r(&now, &date);
    ZoneOffsets out;
    bool first = true;
    for (const int month : {0, 6}) {
        tm at{};
        at.tm_year = date.tm_year;
        at.tm_mon = month;
        at.tm_mday = 15;
        at.tm_hour = 12;
        at.tm_isdst = -1;
        mktime(&at);
        if (first || at.tm_isdst <= 0) out.standard = at.tm_gmtoff;
        if (first || at.tm_isdst > 0) out.summer = at.tm_gmtoff;
        first = false;
    }
    // January is summer in the south.
    if (out.summer < out.standard) std::swap(out.summer, out.standard);
    return out;
}

int run_program(const std::wstring& program, const std::vector<std::wstring>& arguments, std::string* error) {
    std::vector<std::string> texts{native_path(program)};
    for (const std::wstring& a : arguments) texts.push_back(narrow(a));
    std::vector<char*> argv;
    for (std::string& text : texts) argv.push_back(text.data());
    argv.push_back(nullptr);
    // The runtime's threads block or ignore signals that a program expects as they are by default.
    posix_spawnattr_t how;
    posix_spawnattr_init(&how);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&how, &none);
    posix_spawnattr_setsigdefault(&how, &all);
    posix_spawnattr_setflags(&how, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    pid_t child = 0;
    const int failed = posix_spawn(&child, texts[0].c_str(), nullptr, &how, argv.data(), environ);
    posix_spawnattr_destroy(&how);
    if (failed) {
        if (error) *error = std::strerror(failed);
        return -1;
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

std::string time_zone() {
    // /etc/localtime is a link into the zone database on both systems.
    char target[PATH_MAX];
    const ssize_t n = readlink("/etc/localtime", target, sizeof target - 1);
    if (n > 0) {
        const std::string path(target, static_cast<size_t>(n));
        const size_t at = path.find("zoneinfo/");
        if (at != std::string::npos) return path.substr(at + 9);
    }
    if (FILE* file = std::fopen("/etc/timezone", "r")) {
        char line[128]{};
        const bool ok = std::fgets(line, sizeof line, file) != nullptr;
        std::fclose(file);
        line[std::strcspn(line, "\r\n")] = 0;
        if (ok && line[0]) return line;
    }
    return "UTC";
}

std::wstring environment(const wchar_t* name) {
    const char* value = std::getenv(narrow(name).c_str());
    return value ? widen(value) : std::wstring();
}

void set_environment(const char* name, const char* value) {
    if (value) setenv(name, value, 1);
    else unsetenv(name);
}

// --- libraries ----------------------------------------------------------------

void* library_open(const std::wstring& path, std::string* error) {
    void* library = dlopen(native_path(path).c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library && error) {
        const char* why = dlerror();
        *error = why ? why : "unknown error";
    }
    return library;
}
void* library_symbol(void* library, const char* name) { return dlsym(library, name); }
void library_close(void* library) { dlclose(library); }

std::string describe_host_address(const void* address) {
    Dl_info info{};
    char text[1024];
    if (!dladdr(address, &info) || !info.dli_fname) {
        std::snprintf(text, sizeof text, "%p", address);
        return text;
    }
    const char* name = std::strrchr(info.dli_fname, '/');
    const auto offset = [&](const void* base) { return static_cast<size_t>(static_cast<const char*>(address) - static_cast<const char*>(base)); };
    if (info.dli_sname)
        std::snprintf(text, sizeof text, "%s+0x%zx (%s+0x%zx)", name ? name + 1 : info.dli_fname, offset(info.dli_fbase), info.dli_sname,
                      offset(info.dli_saddr));
    else
        std::snprintf(text, sizeof text, "%s+0x%zx", name ? name + 1 : info.dli_fname, offset(info.dli_fbase));
    return text;
}

}  // namespace axrb::os
