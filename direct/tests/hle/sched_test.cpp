// Host-side test of guest scheduling: the futex table (threads.cpp), the
// pthread primitives built on it (hle/libc_pthread.cpp) and the sending of
// signals to threads (signals.cpp). The real sources run on plain host
// threads, one GuestThread each, with no translator and no guest: "guest
// code" is a host function, guest memory is host memory.
//   cl /std:c++20 /O2 /EHa /MD /DWIN32_LEAN_AND_MEAN /DNOMINMAX /I direct/src
//      direct/tests/hle/sched_test.cpp direct/src/threads.cpp
//      direct/src/signals.cpp bcrypt.lib
// (libc_pthread.cpp is included below: its functions are internal to it.)
// In the build: the target axrb-sched-test, the test "sched" (ctest -R sched).
// Prints SCHED_PASS, or one line per failed check and a nonzero exit code. A
// lost wakeup shows as a failed check (waits in the stress tests carry long
// timeouts) or, at worst, as the watchdog's SCHED_HANG.

#include "hle/libc_pthread.cpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>
#include <thread>

#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

// --- what the two sources need from the rest of the runtime -----------------------

namespace {
std::atomic<int> g_failures{0};
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++g_failures; \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            std::fflush(stdout); \
        } \
    } while (0)

std::mutex g_heap_lock;
std::set<void*> g_heap;       // live guest-heap blocks (pthread objects)
std::set<uint64_t> g_maps;    // live mappings (thread stacks, TLS areas)
std::atomic<int> g_double_frees{0};
std::atomic<int> g_signals_delivered{0};
// The guest threads that exist, and what was done to one that did not.
std::mutex g_live_lock;
std::set<axrb::GuestThread*> g_live;
std::atomic<int> g_kicks{0}, g_dead_kicks{0};
thread_local axrb::CpuContext t_context;
}  // namespace

namespace axrb {

static thread_local GuestThread* t_current = nullptr;
GuestThread* current_thread() { return t_current; }
void set_current_thread(GuestThread* thread) { t_current = thread; }
Process& process() {
    static Process p;
    return p;
}

bool guest_read(uint64_t addr, void* out, size_t len) {
    if (addr < 65536) return false;
    std::memcpy(out, reinterpret_cast<void*>(addr), len);
    return true;
}
bool guest_write(uint64_t addr, const void* data, size_t len) {
    if (addr < 65536) return false;
    std::memcpy(reinterpret_cast<void*>(addr), data, len);
    return true;
}

uint64_t cntpct() {
    const uint64_t t = static_cast<uint64_t>(os::ticks_now()), f = static_cast<uint64_t>(os::ticks_per_second());
    return (t / f) * 19200000u + (t % f) * 19200000u / f;
}

void log_write(LogLevel, const char* tag, const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::printf("log %s: ", tag);
    std::vprintf(format, args);
    std::printf("\n");
    va_end(args);
}
bool trace_enabled(const char*) { return false; }
void log_flush() {}
void crashing() {}
[[noreturn]] void fatal(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::printf("\nSCHED_FATAL\n");
    std::fflush(stdout);
    _exit(2);
}

void GuestCpuDeleter::operator()(GuestCpu*) const {}
void attach_cpu(GuestThread&) {}
void detach_cpu(GuestThread& thread) {
    if (t_current == &thread) t_current = nullptr;
}
GuestThread* new_guest_thread(uint64_t) { return new GuestThread(); }
void attach_guest_thread(GuestThread&) {}
void end_guest_thread(GuestThread& thread, uint64_t) {
    if (thread.host_thread) os::thread_close(thread.host_thread);
    delete &thread;
}
bool reserve_cpu(GuestThread&, bool) { return true; }
void unreserve_cpu(GuestThread&) {}
void load_context(GuestThread&, const CpuContext& context) { t_context = context; }
void save_context(GuestThread&, CpuContext& context) { context = t_context; }
void dump_thread_state(GuestThread&, const char*) {}
// Signal frames are not built here (no handler runs): the registers are the context's.
uint64_t get_reg(GuestThread&, int index) { return t_context.x[index]; }
void set_reg(GuestThread&, int index, uint64_t value) { t_context.x[index] = value; }
uint64_t get_pc(GuestThread&) { return t_context.pc; }
void set_pc(GuestThread&, uint64_t pc) { t_context.pc = pc; }
uint64_t get_sp(GuestThread&) { return t_context.sp; }
void set_sp(GuestThread&, uint64_t sp) { t_context.sp = sp; }
std::string describe_address(uint64_t) { return "?"; }
// The sender's last touch of its target: the thread must still exist (in the
// runtime this reaches into its translator and sets its event).
void kick_thread(GuestThread& thread) {
    ++g_kicks;
    std::lock_guard<std::mutex> held(g_live_lock);
    if (!g_live.count(&thread)) {
        ++g_dead_kicks;
        return;
    }
    os::event_set(thread.event);
}
// A thread's "guest code": the start routine, a host function.
void run_guest(GuestThread& thread, bool) {
    const uint64_t result = reinterpret_cast<uint64_t (*)(uint64_t)>(t_context.pc)(t_context.x[0]);
    if (hle::libc::ThreadInfo* info = hle::libc::thread_info(thread)) info->retval = result;
}
uint64_t call_guest(GuestThread&, uint64_t function, std::initializer_list<uint64_t> args) {
    return reinterpret_cast<uint64_t (*)(uint64_t)>(function)(args.size() ? *args.begin() : 0);
}
bool host_call_in_jit() { return false; }
// A "handler" runs: the signal is no longer pending.
bool deliver_signals_now(GuestThread& thread) {
    if (!thread.pending.exchange(0)) return false;
    ++g_signals_delivered;
    return true;
}
// The registration (register_libc_pthread) is linked but not run: the tests
// call the functions themselves.
void hle::HostLibrary::function(const std::string&, HostFunction, HostCallMode) {}
uint64_t hle::HostLibrary::data(const std::string&, size_t, size_t) { return 0; }
uint64_t host_trampoline(const std::string&, HostFunction, HostCallMode) { return 0; }
uint32_t register_host_function(const std::string&, HostFunction, HostCallMode) { return 0; }
uint64_t host_trampoline(uint32_t) { return 0; }

AddressSpace& address_space() {
    static AddressSpace space;
    return space;
}
int64_t AddressSpace::mmap(uint64_t, uint64_t length, uint32_t, uint32_t, std::shared_ptr<OpenFile>, uint64_t, const char*) {
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) return -linux_abi::ENOMEM_;
#else
    void* p = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) return -linux_abi::ENOMEM_;
#endif
    std::lock_guard<std::mutex> held(g_heap_lock);
    g_maps.insert(reinterpret_cast<uint64_t>(p));
    return reinterpret_cast<int64_t>(p);
}
int64_t AddressSpace::munmap(uint64_t addr, [[maybe_unused]] uint64_t length) {
    {
        std::lock_guard<std::mutex> held(g_heap_lock);
        if (!g_maps.erase(addr)) {
            ++g_double_frees;
            return -linux_abi::EINVAL_;
        }
    }
#ifdef _WIN32
    VirtualFree(reinterpret_cast<void*>(addr), 0, MEM_RELEASE);
#else
    ::munmap(reinterpret_cast<void*>(addr), length);
#endif
    return 0;
}
int64_t AddressSpace::mprotect(uint64_t, uint64_t, uint32_t) { return 0; }
bool AddressSpace::populate(uint64_t, uint64_t) { return true; }
bool AddressSpace::overlaps_guest(uint64_t, uint64_t) const { return false; }
void AddressSpace::for_each(const std::function<void(const Vma&)>&) const {}
uint64_t AddressSpace::place_in_file(uint64_t addr) const { return addr; }

// The system calls the pthread layer and the tests make: futex and the signal
// calls (the real ones), clock_gettime.
int64_t do_syscall(GuestThread& thread, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    const uint64_t a[6] = {a0, a1, a2, a3, a4, a5};
    if (nr == 113) {
        const int64_t ns = a0 == linux_abi::CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns();
        const linux_abi::ktimespec ts{ns / 1000000000, ns % 1000000000};
        std::memcpy(reinterpret_cast<void*>(a1), &ts, sizeof ts);
        return 0;
    }
    bool handled = false;
    int64_t r = sys_threads(thread, nr, a, handled);
    if (!handled) r = sys_signals(thread, nr, a, handled);
    return handled ? r : -linux_abi::ENOSYS_;
}


namespace hle {
void tls_thread_created(uint64_t) {}
void tls_thread_exited(uint64_t) {}
uint64_t guest_code(const uint32_t*, size_t) { return 0; }
namespace libc {
void* gcalloc(size_t count, size_t size) {
    void* p = std::calloc(count, size);
    std::lock_guard<std::mutex> held(g_heap_lock);
    g_heap.insert(p);
    return p;
}
void gfree(void* p) {
    {
        std::lock_guard<std::mutex> held(g_heap_lock);
        if (!g_heap.erase(p)) {
            ++g_double_frees;
            return;
        }
    }
    std::free(p);
}
}  // namespace libc
}  // namespace hle
}  // namespace axrb

// --- the tests ---------------------------------------------------------------------

namespace axrb::hle::libc {
namespace {

// A guest thread on the calling host thread: a GuestThread with the TLS words
// the pthread layer reads (the pthread object in slot 1, errno below TP).
struct Guest {
    GuestThread thread;
    uint64_t tls[16] = {};
    PthreadObject object{};
    ThreadInfo info;
    Guest() {
        thread.tid = process().next_tid.fetch_add(1);
        thread.tpidr = reinterpret_cast<uint64_t>(tls + 4);
        tls[5] = reinterpret_cast<uint64_t>(&object);
        object.self = reinterpret_cast<uint64_t>(&object);
        object.tid = thread.tid;
        object.info = reinterpret_cast<uint64_t>(&info);
        info.thread = &thread;
        info.object = &object;
        {
            std::lock_guard<std::mutex> held(g_live_lock);
            g_live.insert(&thread);
        }
        register_main_thread(&thread);
        set_current_thread(&thread);
    }
    ~Guest() {
        finish_thread(thread);
        // As in the runtime, where the translator and the record go next.
        {
            std::lock_guard<std::mutex> held(g_live_lock);
            g_live.erase(&thread);
        }
        set_current_thread(nullptr);
    }
};

// A host thread that is a guest thread while `body` runs.
struct Worker {
    std::atomic<GuestThread*> guest{nullptr};
    std::atomic<os::Thread> handle{nullptr};
    std::thread host;
    template <class Body>
    explicit Worker(Body body) {
        host = std::thread([this, body] {
            handle.store(os::thread_self());
            Guest g;
            guest.store(&g.thread);
            body();
            guest.store(nullptr);
        });
    }
    // Until the thread sleeps in a host wait (so that it is queued on its futex).
    void wait_blocked() {
        for (;;) {
            GuestThread* t = guest.load();
            if (t && t->blocked_in.load()) return;
            os::yield();
        }
    }
    void join() {
        host.join();
        os::thread_close(handle.exchange(nullptr));
    }
};

int64_t fx(void* word, int op, uint32_t value, const void* timeout = nullptr, void* word2 = nullptr, uint32_t value3 = 0) {
    return do_syscall(self(), 98, reinterpret_cast<u64>(word), static_cast<u64>(op), value, reinterpret_cast<u64>(timeout),
                      reinterpret_cast<u64>(word2), value3);
}
// As FUTEX_REQUEUE and friends pass a count where the timeout goes.
int64_t fx_count(void* word, int op, uint32_t value, uint64_t count2, void* word2, uint32_t value3) {
    return do_syscall(self(), 98, reinterpret_cast<u64>(word), static_cast<u64>(op), value, count2, reinterpret_cast<u64>(word2), value3);
}
struct Deadline {
    int64_t ts[2];
    Deadline(int clock, int64_t ms) {
        const int64_t ns = (clock == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns()) + ms * 1000000;
        ts[0] = ns / 1000000000;
        ts[1] = ns % 1000000000;
    }
};
double ms_since(int64_t ticks) { return static_cast<double>(ticks_now() - ticks) * 1000.0 / static_cast<double>(ticks_per_second()); }
uint64_t wakes_sent() { return self().futex_wakes; }

void test_futex_basics() {
    uint32_t word = 1;
    CHECK(fx(&word, FUTEX_WAIT_, 0) == -EAGAIN_);
    CHECK(fx(reinterpret_cast<char*>(&word) + 1, FUTEX_WAIT_, 1) == -EINVAL_);
    CHECK(fx(&word, FUTEX_WAKE_, 1) == 0);
    CHECK(fx(&word, FUTEX_WAKE_, static_cast<uint32_t>(INT32_MAX)) == 0);

    int64_t relative[2] = {0, 30 * 1000000};
    int64_t start = ticks_now();
    CHECK(fx(&word, FUTEX_WAIT_, 1, relative) == -ETIMEDOUT_);
    CHECK(ms_since(start) >= 29 && ms_since(start) < 1000);
    int64_t bad[2] = {0, 1000000000};
    CHECK(fx(&word, FUTEX_WAIT_, 1, bad) == -EINVAL_);

    // An absolute deadline in the past: the comparison first, then the timeout, no sleep.
    Deadline past(CLOCK_MONOTONIC_, -1000);
    start = ticks_now();
    CHECK(fx(&word, FUTEX_WAIT_BITSET_, 1, past.ts, nullptr, ~0u) == -ETIMEDOUT_);
    CHECK(fx(&word, FUTEX_WAIT_BITSET_, 0, past.ts, nullptr, ~0u) == -EAGAIN_);
    CHECK(ms_since(start) < 20);
    Deadline soon(CLOCK_REALTIME_, 30);
    start = ticks_now();
    CHECK(fx(&word, FUTEX_WAIT_BITSET_ | FUTEX_CLOCK_REALTIME_, 1, soon.ts, nullptr, ~0u) == -ETIMEDOUT_);
    CHECK(ms_since(start) >= 25 && ms_since(start) < 1000);
    CHECK(fx(&word, FUTEX_WAIT_BITSET_, 1, nullptr, nullptr, 0) == -EINVAL_);

    // Wake counts.
    {
        std::atomic<int> returned{0};
        auto body = [&] {
            CHECK(fx(&word, FUTEX_WAIT_, 1) == 0);
            ++returned;
        };
        Worker a(body), b(body), c(body);
        a.wait_blocked(), b.wait_blocked(), c.wait_blocked();
        CHECK(fx(&word, FUTEX_WAKE_, 0) == 0);
        CHECK(fx(&word + 1024, FUTEX_WAKE_, 8) == 0);  // the same bucket, another word (not read)
        CHECK(fx(&word, FUTEX_WAKE_, 2) == 2);
        CHECK(fx(&word, FUTEX_WAKE_, 8) == 1);
        CHECK(fx(&word, FUTEX_WAKE_, 8) == 0);
        a.join(), b.join(), c.join();
        CHECK(returned == 3);
    }
    // Bitsets.
    {
        Worker a([&] { CHECK(fx(&word, FUTEX_WAIT_BITSET_, 1, nullptr, nullptr, 1) == 0); });
        a.wait_blocked();
        CHECK(fx(&word, FUTEX_WAKE_BITSET_, 8, nullptr, nullptr, 2) == 0);
        CHECK(fx(&word, FUTEX_WAKE_BITSET_, 8, nullptr, nullptr, 3) == 1);
        a.join();
    }
    // A signal interrupts the wait.
    {
        Worker a([&] {
            CHECK(fx(&word, FUTEX_WAIT_, 1) == -EINTR_);
            self().pending.store(0);
        });
        a.wait_blocked();
        GuestThread* t = a.guest.load();
        t->pending.fetch_or(1ull << 9);
        os::event_set(t->event);
        a.join();
        CHECK(fx(&word, FUTEX_WAKE_, 8) == 0);  // it left the queue
    }
}

void test_futex_requeue() {
    uint32_t from = 7, to = 0;
    // Two sleepers move to `to`; one is woken there, the other times out there
    // (it must leave the queue it was moved to).
    std::atomic<int> woken{0}, timed_out{0};
    auto body = [&] {
        Deadline d(CLOCK_MONOTONIC_, 400);
        const int64_t r = fx(&from, FUTEX_WAIT_BITSET_, 7, d.ts, nullptr, ~0u);
        if (r == 0) ++woken;
        else if (r == -ETIMEDOUT_) ++timed_out;
    };
    Worker a(body), b(body);
    a.wait_blocked(), b.wait_blocked();
    CHECK(fx_count(&from, FUTEX_CMP_REQUEUE_, 0, 8, &to, 6) == -EAGAIN_);
    CHECK(fx_count(&from, FUTEX_CMP_REQUEUE_, 0, 8, &from, 7) == 2);  // to itself: counted, not moved
    CHECK(fx_count(&from, FUTEX_CMP_REQUEUE_, 0, 8, &to, 7) == 2);
    CHECK(fx(&from, FUTEX_WAKE_, 8) == 0);
    CHECK(fx(&to, FUTEX_WAKE_, 1) == 1);
    a.join(), b.join();
    CHECK(woken == 1 && timed_out == 1);
    CHECK(fx(&to, FUTEX_WAKE_, 8) == 0);
    CHECK(fx_count(&from, FUTEX_REQUEUE_, 1, 1, &to, 0) == 0);
    CHECK(fx_count(&from, FUTEX_REQUEUE_, static_cast<uint32_t>(-1), 1, &to, 0) == -EINVAL_);

    // FUTEX_WAKE_OP: set `to` to 1, wake on `from`, and on `to` if it was 0.
    Worker c([&] { CHECK(fx(&from, FUTEX_WAIT_, 7) == 0); });
    Worker d([&] { CHECK(fx(&to, FUTEX_WAIT_, 0) == 0); });
    c.wait_blocked(), d.wait_blocked();
    const uint32_t op = (0u << 28) | (0u << 24) | (1u << 12) | 0u;  // FUTEX_OP(SET, 1, CMP_EQ, 0)
    CHECK(fx_count(&from, FUTEX_WAKE_OP_, 1, 1, &to, op) == 2);
    CHECK(to == 1);
    c.join(), d.join();
}

// PI futexes as user space uses them: the system calls only when the word says
// that somebody sleeps. Three contenders must all get through.
void test_futex_pi() {
    std::atomic<uint32_t> word{0};
    std::atomic<int> inside{0}, passes{0}, slept{0};
    std::atomic<bool> go{false};
    constexpr int kEach = 20000;
    auto body = [&] {
        const uint32_t tid = static_cast<uint32_t>(self().tid);
        while (!go.load()) os::yield();
        for (int i = 0; i < kEach; ++i) {
            uint32_t free_word = 0;
            if (!word.compare_exchange_strong(free_word, tid)) {
                ++slept;
                CHECK(fx(&word, FUTEX_LOCK_PI_, 0) == 0);
            }
            CHECK((word.load() & FUTEX_TID_MASK_) == tid);
            CHECK(inside.fetch_add(1) == 0);
            for (int spin = 0; spin < 30; ++spin) os::cpu_relax();
            ++passes;
            inside.fetch_sub(1);
            uint32_t mine = tid;
            if (!word.compare_exchange_strong(mine, 0)) CHECK(fx(&word, FUTEX_UNLOCK_PI_, 0) == 0);
        }
    };
    Worker a(body), b(body), c(body);
    go = true;
    a.join(), b.join(), c.join();
    CHECK(passes == 3 * kEach);
    CHECK(slept > 0);  // otherwise nothing was tested
    CHECK(fx(&word, FUTEX_UNLOCK_PI_, 0) == -EPERM_);
    CHECK(fx(&word, FUTEX_TRYLOCK_PI_, 0) == 0);
    CHECK(fx(&word, FUTEX_LOCK_PI_, 0) == -EDEADLK_);
    CHECK(fx(&word, FUTEX_UNLOCK_PI_, 0) == 0);
}

// Wakers that change the word with a plain store and wake at once, against
// waiters that are just going to sleep: no wake may be lost (the wake's check
// for waiters runs without the bucket's lock).
void test_wake_races() {
    constexpr int kRounds = 200000;
    volatile uint32_t turn = 0;
    std::atomic<int> lost{0};
    auto player = [&](uint32_t me) {
        for (int i = 0; i < kRounds; ++i) {
            for (;;) {
                const uint32_t seen = turn;
                if (seen == me) break;
                int64_t relative[2] = {5, 0};
                if (fx(const_cast<uint32_t*>(&turn), FUTEX_WAIT_, seen, relative) == -ETIMEDOUT_) ++lost;
            }
            turn = me ^ 1;  // a plain store, and the wake right behind it
            wake_futex(reinterpret_cast<u64>(&turn), 1);
        }
    };
    Worker a([&] { player(0); }), b([&] { player(1); });
    a.join(), b.join();
    CHECK(lost == 0);

    // Broadcasts: every sleeper of a generation is woken.
    constexpr int kSleepers = 8, kGenerations = 4000;
    volatile uint32_t generation = 0;
    std::atomic<uint32_t> acknowledged{0};
    std::vector<std::unique_ptr<Worker>> sleepers;
    for (int i = 0; i < kSleepers; ++i)
        sleepers.push_back(std::make_unique<Worker>([&] {
            for (uint32_t seen = 0; seen < kGenerations;) {
                int64_t relative[2] = {5, 0};
                if (generation == seen && fx(const_cast<uint32_t*>(&generation), FUTEX_WAIT_, seen, relative) == -ETIMEDOUT_) ++lost;
                if (generation == seen) continue;
                ++seen;
                acknowledged.fetch_add(1);
                fx(&acknowledged, FUTEX_WAKE_, 1);
            }
        }));
    for (uint32_t g = 1; g <= kGenerations; ++g) {
        generation = g;
        fx(const_cast<uint32_t*>(&generation), FUTEX_WAKE_, static_cast<uint32_t>(INT32_MAX));
        for (;;) {
            const uint32_t have = acknowledged.load();
            if (have == g * kSleepers) break;
            int64_t relative[2] = {5, 0};
            if (fx(&acknowledged, FUTEX_WAIT_, have, relative) == -ETIMEDOUT_) ++lost;
        }
    }
    for (auto& s : sleepers) s->join();
    CHECK(lost == 0);
}

// Threads that end right after a wait that a wake and a timeout race for: the
// waker must never touch a thread (its event) that is gone.
void test_thread_churn() {
    uint32_t word = 0;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> hits{0};
    Worker waker([&] {
        // In bursts, so that some waits are woken and some time out.
        for (unsigned n = 0; !stop.load(); ++n) {
            hits += static_cast<uint64_t>(fx(&word, FUTEX_WAKE_, 4));
            for (unsigned i = 0; i < (n % 64) * 400; ++i) os::cpu_relax();
        }
    });
    for (int round = 0; round < 400; ++round) {
        std::vector<std::unique_ptr<Worker>> threads;
        for (int i = 0; i < 6; ++i)
            threads.push_back(std::make_unique<Worker>([&, i] {
                int64_t relative[2] = {0, (i + 1) * 20000};
                const int64_t r = fx(&word, FUTEX_WAIT_, 0, relative);
                CHECK(r == 0 || r == -ETIMEDOUT_);
            }));
        for (auto& t : threads) t->join();
    }
    stop = true;
    waker.join();
    CHECK(fx(&word, FUTEX_WAKE_, 8) == 0);
    std::printf("     churn: %llu of 2400 short waits were woken\n", static_cast<unsigned long long>(hits.load()));
}

void test_mutex() {
    Mutex m;
    pthread_mutex_init_(&m, nullptr);
    uint64_t before = wakes_sent();
    for (int i = 0; i < 1000; ++i) {
        CHECK(pthread_mutex_lock_(&m) == 0);
        CHECK(pthread_mutex_trylock_(&m) == EBUSY_);
        CHECK(pthread_mutex_unlock_(&m) == 0);
    }
    CHECK(wakes_sent() == before);  // nobody waited: no wake

    // Timed locks against a held mutex.
    CHECK(pthread_mutex_lock_(&m) == 0);
    {
        Worker other([&] {
            Deadline d(CLOCK_REALTIME_, 40);
            int64_t start = ticks_now();
            CHECK(pthread_mutex_timedlock_(&m, d.ts) == ETIMEDOUT_);
            CHECK(ms_since(start) >= 35 && ms_since(start) < 2000);
            Deadline mono(CLOCK_MONOTONIC_, 40);
            start = ticks_now();
            CHECK(pthread_mutex_timedlock_monotonic_np_(&m, mono.ts) == ETIMEDOUT_);
            CHECK(ms_since(start) >= 35 && ms_since(start) < 2000);
            // Deadlines the futex call rejects must end the call, not spin in it.
            int64_t bad[2] = {d.ts[0] + 100, 1000000000};
            CHECK(pthread_mutex_timedlock_(&m, bad) == EINVAL_);
            int64_t negative[2] = {-1, 0};
            CHECK(pthread_mutex_timedlock_(&m, negative) == ETIMEDOUT_);
            CHECK(pthread_mutex_lock_timeout_np_(&m, 20) == EBUSY_);
        });
        other.join();
    }
    // A waiter that a signal interrupts keeps waiting, and gets the lock.
    {
        const int delivered = g_signals_delivered.load();
        std::atomic<bool> locked{false};
        Worker other([&] {
            CHECK(pthread_mutex_lock_(&m) == 0);
            locked = true;
            CHECK(pthread_mutex_unlock_(&m) == 0);
        });
        other.wait_blocked();
        GuestThread* t = other.guest.load();
        t->pending.fetch_or(1ull << 9);
        os::event_set(t->event);
        while (g_signals_delivered.load() == delivered) os::yield();
        other.wait_blocked();
        CHECK(!locked.load());
        CHECK(pthread_mutex_unlock_(&m) == 0);
        other.join();
        CHECK(locked.load());
    }
    // An invalid deadline does not matter when the lock is free.
    int64_t bad[2] = {0, -5};
    CHECK(pthread_mutex_timedlock_(&m, bad) == 0);
    CHECK(pthread_mutex_unlock_(&m) == 0);

    // Mutual exclusion under contention, all three types.
    for (int type = 0; type < 3; ++type) {
        int64_t attr = 0;
        pthread_mutexattr_settype_(&attr, type);
        pthread_mutex_init_(&m, &attr);
        uint64_t counter = 0;
        std::atomic<int> inside{0};
        constexpr int kThreads = 8, kEach = 30000;
        std::vector<std::unique_ptr<Worker>> threads;
        for (int i = 0; i < kThreads; ++i)
            threads.push_back(std::make_unique<Worker>([&] {
                for (int n = 0; n < kEach; ++n) {
                    CHECK(pthread_mutex_lock_(&m) == 0);
                    if (inside.fetch_add(1) != 0) ++g_failures;
                    ++counter;
                    inside.fetch_sub(1);
                    CHECK(pthread_mutex_unlock_(&m) == 0);
                }
            }));
        for (auto& t : threads) t->join();
        CHECK(counter == static_cast<uint64_t>(kThreads) * kEach);
        CHECK((m.state.load() & kStateMask) == 0);
    }
    int64_t attr = 0;
    pthread_mutexattr_settype_(&attr, kRecursive);
    pthread_mutex_init_(&m, &attr);
    CHECK(pthread_mutex_lock_(&m) == 0 && pthread_mutex_lock_(&m) == 0 && pthread_mutex_trylock_(&m) == 0);
    CHECK(pthread_mutex_unlock_(&m) == 0 && pthread_mutex_unlock_(&m) == 0);
    {
        Worker other([&] {
            CHECK(pthread_mutex_trylock_(&m) == EBUSY_);
            CHECK(pthread_mutex_unlock_(&m) == EPERM_);
        });
        other.join();
    }
    CHECK(pthread_mutex_unlock_(&m) == 0);
    pthread_mutexattr_settype_(&attr, kErrorCheck);
    pthread_mutex_init_(&m, &attr);
    CHECK(pthread_mutex_lock_(&m) == 0 && pthread_mutex_lock_(&m) == EDEADLK_);
    CHECK(pthread_mutex_unlock_(&m) == 0 && pthread_mutex_unlock_(&m) == EPERM_);
}

void test_cond() {
    Mutex m;
    Cond c;
    pthread_mutex_init_(&m, nullptr);
    pthread_cond_init_(&c, nullptr);
    const uint64_t before = wakes_sent();
    for (int i = 0; i < 1000; ++i) {
        CHECK(pthread_cond_signal_(&c) == 0);
        CHECK(pthread_cond_broadcast_(&c) == 0);
    }
    CHECK(wakes_sent() == before);  // nobody waits: nothing reaches the futex table
    CHECK(c.sequence.load() == 2000);

    CHECK(pthread_mutex_lock_(&m) == 0);
    Deadline d(CLOCK_REALTIME_, 40);
    int64_t start = ticks_now();
    CHECK(pthread_cond_timedwait_(&c, &m, d.ts) == ETIMEDOUT_);
    CHECK(ms_since(start) >= 35 && ms_since(start) < 2000);
    CHECK(pthread_mutex_trylock_(&m) == EBUSY_);  // held again
    int64_t relative[2] = {0, 40 * 1000000};
    start = ticks_now();
    CHECK(pthread_cond_timedwait_relative_np_(&c, &m, relative) == ETIMEDOUT_);
    CHECK(ms_since(start) >= 35 && ms_since(start) < 2000);
    int64_t bad[2] = {d.ts[0], 2000000000};
    CHECK(pthread_cond_timedwait_(&c, &m, bad) == EINVAL_);
    int64_t negative[2] = {-3, 0};
    CHECK(pthread_cond_timedwait_(&c, &m, negative) == ETIMEDOUT_);
    CHECK(c.waiters.load() == 0);
    CHECK(pthread_mutex_unlock_(&m) == 0);

    // Not the caller's mutex (error-checking): refused, and nobody is counted as waiting.
    {
        Mutex checked;
        int64_t attr = 0;
        pthread_mutexattr_settype_(&attr, kErrorCheck);
        pthread_mutex_init_(&checked, &attr);
        CHECK(pthread_cond_wait_(&c, &checked) == EPERM_);
        CHECK(c.waiters.load() == 0);
    }

    // A queue: signals are skipped only when really nobody waits.
    constexpr int kProducers = 3, kConsumers = 4, kItems = 40000;
    std::vector<int> queue;
    uint64_t produced_sum = 0, consumed_sum = 0, consumed = 0;
    bool done = false;
    std::atomic<int> timeouts{0};
    std::vector<std::unique_ptr<Worker>> threads;
    for (int i = 0; i < kConsumers; ++i)
        threads.push_back(std::make_unique<Worker>([&] {
            pthread_mutex_lock_(&m);
            for (;;) {
                while (queue.empty() && !done) {
                    Deadline limit(CLOCK_REALTIME_, 10000);
                    if (pthread_cond_timedwait_(&c, &m, limit.ts) == ETIMEDOUT_) ++timeouts;
                }
                if (queue.empty()) break;
                consumed_sum += static_cast<uint64_t>(queue.back());
                queue.pop_back();
                ++consumed;
            }
            pthread_mutex_unlock_(&m);
        }));
    std::vector<std::unique_ptr<Worker>> producers;
    for (int i = 0; i < kProducers; ++i)
        producers.push_back(std::make_unique<Worker>([&, i] {
            for (int n = 1; n <= kItems; ++n) {
                pthread_mutex_lock_(&m);
                queue.push_back(n + i);
                produced_sum += static_cast<uint64_t>(n + i);
                pthread_mutex_unlock_(&m);
                pthread_cond_signal_(&c);
            }
        }));
    for (auto& t : producers) t->join();
    pthread_mutex_lock_(&m);
    done = true;
    pthread_mutex_unlock_(&m);
    pthread_cond_broadcast_(&c);
    for (auto& t : threads) t->join();
    CHECK(timeouts == 0);
    CHECK(consumed == static_cast<uint64_t>(kProducers) * kItems && consumed_sum == produced_sum);
    CHECK(c.waiters.load() == 0);
}

void test_rwlock() {
    RwLock l;
    pthread_rwlock_init_(&l, nullptr);
    const uint64_t before = wakes_sent();
    for (int i = 0; i < 1000; ++i) {
        CHECK(pthread_rwlock_rdlock_(&l) == 0 && pthread_rwlock_rdlock_(&l) == 0);
        CHECK(pthread_rwlock_trywrlock_(&l) == EBUSY_);
        CHECK(pthread_rwlock_unlock_(&l) == 0 && pthread_rwlock_unlock_(&l) == 0);  // the last reader too
        CHECK(pthread_rwlock_wrlock_(&l) == 0);
        CHECK(pthread_rwlock_tryrdlock_(&l) == EBUSY_);
        CHECK(pthread_rwlock_unlock_(&l) == 0);
    }
    CHECK(wakes_sent() == before);  // nobody waited: no wake
    CHECK(pthread_rwlock_unlock_(&l) == EPERM_);

    CHECK(pthread_rwlock_wrlock_(&l) == 0);
    CHECK(pthread_rwlock_wrlock_(&l) == EDEADLK_);
    CHECK(pthread_rwlock_rdlock_(&l) == EDEADLK_);  // was: slept for ever
    {
        Worker other([&] {
            Deadline d(CLOCK_REALTIME_, 40);
            int64_t start = ticks_now();
            CHECK(pthread_rwlock_timedrdlock_(&l, d.ts) == ETIMEDOUT_);
            CHECK(ms_since(start) >= 35 && ms_since(start) < 2000);
            Deadline w(CLOCK_MONOTONIC_, 40);
            CHECK(pthread_rwlock_timedwrlock_monotonic_np_(&l, w.ts) == ETIMEDOUT_);
            int64_t bad[2] = {d.ts[0] + 100, -1};
            CHECK(pthread_rwlock_timedrdlock_(&l, bad) == EINVAL_);
            CHECK(pthread_rwlock_timedwrlock_(&l, bad) == EINVAL_);
        });
        other.join();
    }
    CHECK(l.waiters.load() == 0);
    CHECK(pthread_rwlock_unlock_(&l) == 0);

    // Sleeping writers behind readers, sleeping readers and writers behind a
    // writer: exclusion holds and everybody gets through.
    std::atomic<int> inside{0};
    std::atomic<int> timeouts{0};
    uint64_t value = 0;
    constexpr int kReaders = 5, kWriters = 3, kEach = 20000;
    std::vector<std::unique_ptr<Worker>> threads;
    for (int i = 0; i < kWriters; ++i)
        threads.push_back(std::make_unique<Worker>([&] {
            for (int n = 0; n < kEach; ++n) {
                Deadline limit(CLOCK_REALTIME_, 10000);
                if (pthread_rwlock_timedwrlock_(&l, limit.ts) != 0) {
                    ++timeouts;
                    continue;
                }
                if (inside.exchange(-1) != 0) ++g_failures;
                ++value;
                inside.store(0);
                pthread_rwlock_unlock_(&l);
            }
        }));
    for (int i = 0; i < kReaders; ++i)
        threads.push_back(std::make_unique<Worker>([&] {
            for (int n = 0; n < kEach; ++n) {
                Deadline limit(CLOCK_REALTIME_, 10000);
                if (pthread_rwlock_timedrdlock_(&l, limit.ts) != 0) {
                    ++timeouts;
                    continue;
                }
                if (inside.fetch_add(1) < 0) ++g_failures;
                for (int spin = 0; spin < 20; ++spin) os::cpu_relax();
                inside.fetch_sub(1);
                pthread_rwlock_unlock_(&l);
            }
        }));
    for (auto& t : threads) t->join();
    CHECK(timeouts == 0);
    CHECK(value == static_cast<uint64_t>(kWriters) * kEach);
    CHECK(l.state.load() == 0 && l.waiters.load() == 0);
}

void test_semaphore() {
    Semaphore s;
    CHECK(sem_init_(&s, 0, 0x40000000u) == -1 && get_errno() == EINVAL_);
    CHECK(sem_init_(&s, 0, kSemValueMax) == 0);
    CHECK(sem_post_(&s) == -1 && get_errno() == EOVERFLOW_);
    int value = 0;
    CHECK(sem_getvalue_(&s, &value) == 0 && value == static_cast<int>(kSemValueMax));
    CHECK(sem_wait_(&s) == 0 && sem_post_(&s) == 0);
    CHECK(sem_post_(&s) == -1 && get_errno() == EOVERFLOW_);

    CHECK(sem_init_(&s, 0, 0) == 0);
    const uint64_t before = wakes_sent();
    for (int i = 0; i < 1000; ++i) CHECK(sem_post_(&s) == 0 && sem_trywait_(&s) == 0);
    CHECK(wakes_sent() == before);
    CHECK(sem_trywait_(&s) == -1 && get_errno() == EAGAIN_);
    Deadline d(CLOCK_REALTIME_, 40);
    int64_t start = ticks_now();
    CHECK(sem_timedwait_(&s, d.ts) == -1 && get_errno() == ETIMEDOUT_);
    CHECK(ms_since(start) >= 35 && ms_since(start) < 2000);
    int64_t bad[2] = {d.ts[0] + 100, 1000000000};
    CHECK(sem_timedwait_(&s, bad) == -1 && get_errno() == EINVAL_);  // was: an endless loop
    int64_t negative[2] = {-1, 0};
    CHECK(sem_timedwait_(&s, negative) == -1 && get_errno() == ETIMEDOUT_);
    CHECK(sem_post_(&s) == 0);
    CHECK(sem_timedwait_(&s, bad) == 0);  // available: the deadline is not looked at
    CHECK(s.waiters.load() == 0);

    // Ping-pong, and several sleepers on one semaphore.
    Semaphore ping, pong;
    sem_init_(&ping, 0, 0);
    sem_init_(&pong, 0, 0);
    constexpr int kRounds = 30000;
    std::atomic<int> failures{0};
    Worker other([&] {
        for (int i = 0; i < kRounds; ++i) {
            Deadline limit(CLOCK_REALTIME_, 10000);
            if (sem_timedwait_(&ping, limit.ts) != 0) ++failures;
            sem_post_(&pong);
        }
    });
    for (int i = 0; i < kRounds; ++i) {
        sem_post_(&ping);
        Deadline limit(CLOCK_REALTIME_, 10000);
        if (sem_timedwait_(&pong, limit.ts) != 0) ++failures;
    }
    other.join();
    CHECK(failures == 0);

    constexpr int kTakers = 6, kEach = 10000;
    std::atomic<int> taken{0};
    std::vector<std::unique_ptr<Worker>> takers;
    for (int i = 0; i < kTakers; ++i)
        takers.push_back(std::make_unique<Worker>([&] {
            for (int n = 0; n < kEach; ++n) {
                Deadline limit(CLOCK_REALTIME_, 10000);
                if (sem_timedwait_(&s, limit.ts) != 0) ++failures;
                else ++taken;
            }
        }));
    for (int i = 0; i < kTakers * kEach; ++i) CHECK(sem_post_(&s) == 0);
    for (auto& t : takers) t->join();
    CHECK(failures == 0 && taken == kTakers * kEach);
    CHECK(s.count.load() == 0 && s.waiters.load() == 0);
}

void test_barrier() {
    Barrier solo;
    CHECK(pthread_barrier_init_(&solo, nullptr, 0) == EINVAL_);
    CHECK(pthread_barrier_init_(&solo, nullptr, 1) == 0);
    const uint64_t before = wakes_sent();
    CHECK(pthread_barrier_wait_(&solo) == -1 && pthread_barrier_wait_(&solo) == -1);
    CHECK(wakes_sent() == before);

    constexpr int kThreads = 4, kRounds = 4000;
    Barrier b;
    pthread_barrier_init_(&b, nullptr, kThreads);
    std::vector<std::atomic<int>> arrived(kRounds);
    std::atomic<int> serial{0}, early{0};
    std::vector<std::unique_ptr<Worker>> threads;
    for (int i = 0; i < kThreads; ++i)
        threads.push_back(std::make_unique<Worker>([&] {
            for (int round = 0; round < kRounds; ++round) {
                ++arrived[round];
                if (pthread_barrier_wait_(&b) == -1) ++serial;
                if (arrived[round].load() != kThreads) ++early;  // released before all had arrived
            }
        }));
    for (auto& t : threads) t->join();
    CHECK(serial == kRounds);
    CHECK(early == 0);
}

std::atomic<int> g_once_calls{0};
const HostCall::Registers kNoRegisters{};  // pthread_once_ reads none
uint64_t once_routine(uint64_t) {
    os::sleep_ms(20);
    ++g_once_calls;
    return 0;
}

void test_once() {
    std::atomic<int32_t> once{0};
    std::atomic<int> late{0};
    auto body = [&] {
        HostCall call(self(), kNoRegisters, 0);
        CHECK(pthread_once_(CallArg{&call}, &once, reinterpret_cast<uint64_t>(&once_routine)) == 0);
        if (g_once_calls.load() != 1) ++late;  // returned before the routine had finished
    };
    std::vector<std::unique_ptr<Worker>> threads;
    for (int i = 0; i < 8; ++i) threads.push_back(std::make_unique<Worker>(body));
    for (auto& t : threads) t->join();
    CHECK(g_once_calls == 1 && late == 0 && once.load() == 2);
    const uint64_t before = wakes_sent();
    std::atomic<int32_t> alone{0};
    HostCall call(self(), kNoRegisters, 0);
    CHECK(pthread_once_(CallArg{&call}, &alone, reinterpret_cast<uint64_t>(&once_routine)) == 0);
    CHECK(g_once_calls == 2 && wakes_sent() == before);
}

// --- signals ------------------------------------------------------------------------

int64_t sc(uint64_t nr, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0) {
    return do_syscall(self(), nr, a0, a1, a2, a3, 0, 0);
}
constexpr uint64_t sigbit(int signal) { return 1ull << (signal - 1); }
// rt_sigtimedwait for one signal, for at most `ms` (0: only what is pending).
int64_t take_signal(int signal, ksiginfo& info, int64_t ms = 0) {
    const uint64_t set = sigbit(signal);
    const int64_t timeout[2] = {ms / 1000, (ms % 1000) * 1000000};
    info = {};
    return sc(137, reinterpret_cast<u64>(&set), reinterpret_cast<u64>(&info), reinterpret_cast<u64>(timeout), 8);
}

void test_signals() {
    const u64 pid = static_cast<u64>(process().pid), me = static_cast<u64>(self().tid);
    const u64 nobody = 999999;
    ksiginfo info;

    // Who can be signalled, and with what.
    CHECK(sc(131, pid + 1, me, SIGUSR1_) == -ESRCH_);
    CHECK(sc(131, pid, nobody, SIGUSR1_) == -ESRCH_);
    CHECK(sc(131, pid, nobody, 0) == -ESRCH_);
    CHECK(sc(130, nobody, SIGUSR1_) == -ESRCH_);
    CHECK(sc(130, me, 0) == 0);
    CHECK(sc(131, pid, me, NSIG_ + 1) == -EINVAL_);
    CHECK(sc(129, pid + 1, SIGUSR1_) == -ESRCH_);
    CHECK(sc(129, pid, 0) == 0);
    CHECK(sc(129, pid, NSIG_ + 1) == -EINVAL_);
    info = {};
    CHECK(sc(240, pid, nobody, SIGUSR1_, reinterpret_cast<u64>(&info)) == -ESRCH_);
    CHECK(sc(240, pid, me, SIGUSR1_, 0) == -EFAULT_);
    CHECK(self().pending.load() == 0);
    CHECK(take_signal(SIGUSR1_, info) == -EAGAIN_);

    // To the caller itself: pending with its origin; a standard signal is queued once.
    CHECK(sc(131, pid, me, SIGUSR1_) == 0 && sc(130, me, SIGUSR1_) == 0);
    CHECK(self().pending.load() == sigbit(SIGUSR1_));
    CHECK(take_signal(SIGUSR1_, info) == SIGUSR1_);
    CHECK(info.si_signo == SIGUSR1_ && info.si_code == SI_TKILL_ && info.fields.kill.pid == process().pid);
    CHECK(take_signal(SIGUSR1_, info) == -EAGAIN_);
    CHECK(self().pending.load() == 0);

    // To another thread: a sleeper in a futex wait is interrupted, a signal
    // with 0 only looks for the thread, and a thread that has ended is gone.
    {
        uint32_t word = 0;
        std::atomic<int> tid{0};
        std::atomic<bool> leave{false};
        Worker sleeper([&] {
            tid = self().tid;
            CHECK(fx(&word, FUTEX_WAIT_, 0) == -EINTR_);
            CHECK(self().pending.load() == sigbit(SIGUSR2_));
            ksiginfo got;
            CHECK(take_signal(SIGUSR2_, got) == SIGUSR2_ && got.si_code == SI_TKILL_);
            while (!leave.load()) os::yield();
        });
        sleeper.wait_blocked();
        const u64 target = static_cast<u64>(tid.load());
        const int kicks = g_kicks.load();
        CHECK(sc(131, pid, target, 0) == 0);
        CHECK(g_kicks.load() == kicks);  // nothing was sent
        CHECK(sc(131, pid, target, SIGUSR2_) == 0);
        CHECK(g_kicks.load() == kicks + 1);
        leave = true;
        sleeper.join();
        CHECK(sc(131, pid, target, SIGUSR2_) == -ESRCH_);
        CHECK(sc(130, target, 0) == -ESRCH_);
        CHECK(fx(&word, FUTEX_WAKE_, 8) == 0);
    }

    // rt_tgsigqueueinfo: the caller's siginfo arrives, realtime signals queue in order.
    {
        const int rt = SIGRTMIN_ + 3;
        std::atomic<int> tid{0};
        Semaphore ready;
        sem_init_(&ready, 0, 0);
        Worker receiver([&] {
            tid = self().tid;
            const uint64_t block = sigbit(rt);
            CHECK(sc(135, SIG_BLOCK_, reinterpret_cast<u64>(&block), 0, 8) == 0);
            sem_post_(&ready);
            for (uint64_t expected = 1; expected <= 3; ++expected) {
                ksiginfo got;
                CHECK(take_signal(rt, got, 10000) == rt);
                CHECK(got.si_signo == rt && got.si_code == SI_QUEUE_ && got.fields.rt.value == expected);
            }
            ksiginfo got;
            CHECK(take_signal(rt, got) == -EAGAIN_);
            CHECK(self().pending.load() == 0);
        });
        while (sem_wait_(&ready) != 0) {
        }
        for (uint64_t value = 1; value <= 3; ++value) {
            info = {};
            info.si_code = SI_QUEUE_;
            info.fields.rt.value = value;
            CHECK(sc(240, pid, static_cast<u64>(tid.load()), static_cast<u64>(rt), reinterpret_cast<u64>(&info)) == 0);
        }
        receiver.join();
    }

    // kill: to the first thread that does not block the signal (this thread,
    // the first in the table, blocks it).
    {
        const uint64_t block = sigbit(SIGUSR1_);
        uint64_t old = 0;
        CHECK(sc(135, SIG_BLOCK_, reinterpret_cast<u64>(&block), reinterpret_cast<u64>(&old), 8) == 0);
        std::atomic<bool> got_it{false};
        Worker other([&] {
            ksiginfo got;
            // Not blocked here: it interrupts the wait (for another signal).
            CHECK(take_signal(SIGUSR2_, got, 10000) == -EINTR_);
            got_it = (self().pending.load() & sigbit(SIGUSR1_)) != 0;
            self().pending.store(0);
        });
        other.wait_blocked();
        CHECK(sc(129, pid, SIGUSR1_) == 0);
        other.join();
        CHECK(got_it.load());
        CHECK(self().pending.load() == 0);
        // Everybody blocks it: it stays pending for the first thread.
        CHECK(sc(129, pid, SIGUSR1_) == 0);
        CHECK(take_signal(SIGUSR1_, info) == SIGUSR1_ && info.si_code == SI_USER_ && info.fields.kill.pid == process().pid);
        CHECK(sc(135, SIG_SETMASK_, reinterpret_cast<u64>(&old), 0, 8) == 0);
    }

    // rt_sigsuspend: an ignored signal (by default, or by SIG_IGN) is consumed
    // and the wait goes on, asleep, under the temporary mask; a signal with a
    // handler ends it, the handler runs under the temporary mask and its
    // sigreturn brings the caller's mask back.
    {
        const uint64_t handler_address = 0x7654321000, restorer_address = 0x7654322000;
        const ksigaction handle{handler_address, SA_RESTORER_, restorer_address, sigbit(SIGTERM_)};
        const ksigaction ignore{SIG_IGN_, 0, 0, 0};
        ksigaction old_usr1{}, old_usr2{};
        CHECK(sc(134, SIGUSR1_, reinterpret_cast<u64>(&handle), reinterpret_cast<u64>(&old_usr1), 8) == 0);
        CHECK(sc(134, SIGUSR2_, reinterpret_cast<u64>(&ignore), reinterpret_cast<u64>(&old_usr2), 8) == 0);
        const uint64_t original = sigbit(SIGUSR1_) | sigbit(SIGUSR2_) | sigbit(SIGCHLD_) | sigbit(SIGHUP_);
        const uint64_t temporary = sigbit(SIGHUP_) | sigbit(SIGPIPE_);
        std::atomic<int> tid{0};
        std::atomic<bool> returned{false};
        Worker waiter([&] {
            GuestThread& t = self();
            CHECK(sc(135, SIG_SETMASK_, reinterpret_cast<u64>(&original), 0, 8) == 0);
            tid = t.tid;
            CHECK(sc(133, reinterpret_cast<u64>(&temporary), 8) == -EINTR_);
            returned = true;
            // Only the handled signal is left, and the handler is still to
            // run: the temporary mask stays, the caller's is kept for the frame.
            CHECK(t.pending.load() == sigbit(SIGUSR1_));
            CHECK(t.sigmask == temporary && t.restore_sigmask && t.saved_sigmask == original);
            // The real delivery, onto a stack of host memory.
            std::vector<uint8_t> stack(65536);
            const uint64_t top = (reinterpret_cast<uint64_t>(stack.data()) + stack.size()) & ~15ull;
            t_context = {};
            t_context.sp = top;
            t_context.pc = 0x1234;
            CHECK(deliver_signals(t));
            CHECK(t.pending.load() == 0 && !t.restore_sigmask);
            CHECK(t.sigmask == (temporary | sigbit(SIGTERM_) | sigbit(SIGUSR1_)));
            CHECK(t_context.pc == handler_address && t_context.x[0] == SIGUSR1_ && t_context.x[30] == restorer_address);
            CHECK(t_context.sp < top && t_context.sp >= reinterpret_cast<uint64_t>(stack.data()));
            sc(139);  // rt_sigreturn
            CHECK(t.sigmask == original);
            CHECK(t_context.sp == top && t_context.pc == 0x1234);
            // A wait that ended for a signal nobody handles any more: with no
            // frame to restore the caller's mask, the delivery does.
            t.sigmask = temporary;
            t.saved_sigmask = original;
            t.restore_sigmask = true;
            CHECK(!deliver_signals(t));
            CHECK(t.sigmask == original && !t.restore_sigmask);
        });
        waiter.wait_blocked();
        const u64 target = static_cast<u64>(tid.load());
        auto cpu_time = [&] {
            const os::CpuTimes times = os::thread_times(waiter.handle.load());
            return times.kernel_ns + times.user_ns;
        };
        // Consumed: no longer pending, and the thread sleeps again.
        auto settles = [&] {
            for (int i = 0; i < 10000; ++i) {
                GuestThread* t = waiter.guest.load();
                if (returned.load() || !t) return false;
                if (t->pending.load() == 0 && t->blocked_in.load()) return true;
                os::sleep_ms(1);
            }
            return false;
        };
        CHECK(sc(130, target, SIGCHLD_) == 0);  // ignored by default
        CHECK(settles());
        CHECK(sc(130, target, SIGUSR2_) == 0);  // ignored by SIG_IGN
        CHECK(sc(130, target, SIGWINCH_) == 0);
        CHECK(settles());
        if (GuestThread* t = waiter.guest.load()) {
            std::lock_guard<std::mutex> held(t->signal_lock);
            CHECK(t->pending_info.empty());
        }
        // Blocked by the temporary mask: stays pending, wakes nothing for good.
        CHECK(sc(130, target, SIGHUP_) == 0);
        const int64_t before = cpu_time();
        os::sleep_ms(200);
        const int64_t spent = cpu_time() - before;
        CHECK(spent < 50'000'000);  // asleep, not polling (a spinning thread: 200 ms)
        CHECK(!returned.load());
        if (GuestThread* t = waiter.guest.load()) {
            CHECK(t->sigmask == temporary && !t->restore_sigmask);
            CHECK(t->pending.load() == sigbit(SIGHUP_));
            std::lock_guard<std::mutex> held(t->signal_lock);
            t->pending.store(0);
            t->pending_info.clear();
        }
        CHECK(sc(130, target, SIGUSR1_) == 0);
        waiter.join();
        CHECK(returned.load());
        CHECK(sc(134, SIGUSR1_, reinterpret_cast<u64>(&old_usr1), 0, 8) == 0);
        CHECK(sc(134, SIGUSR2_, reinterpret_cast<u64>(&old_usr2), 0, 8) == 0);
    }

    // Signals at threads that are just ending: each send finds its thread and
    // reaches it while it exists, or finds none; never one that is gone.
    {
        std::atomic<bool> stop{false};
        std::atomic<uint64_t> sent{0}, missed{0}, wrong{0};
        auto sender = [&] {
            const int own = self().tid;
            while (!stop.load()) {
                const int newest = process().next_tid.load();
                for (int tid = newest - 12; tid < newest; ++tid) {
                    if (tid == own || tid == static_cast<int>(me)) continue;
                    const int64_t r = (tid & 1) ? sc(131, pid, static_cast<u64>(tid), SIGUSR2_) : sc(130, static_cast<u64>(tid), SIGUSR2_);
                    if (r == 0) ++sent;
                    else if (r == -ESRCH_) ++missed;
                    else ++wrong;
                }
            }
        };
        Worker first(sender), second(sender);
        uint32_t word = 0;
        for (int round = 0; round < 1500; ++round) {
            std::vector<std::unique_ptr<Worker>> threads;
            for (int i = 0; i < 4; ++i)
                threads.push_back(std::make_unique<Worker>([&, i] {
                    int64_t relative[2] = {0, (i + 1) * 15000};
                    const int64_t r = fx(&word, FUTEX_WAIT_, 0, relative);
                    CHECK(r == -ETIMEDOUT_ || r == -EINTR_);
                }));
            for (auto& t : threads) t->join();
        }
        stop = true;
        first.join(), second.join();
        CHECK(wrong == 0);
        CHECK(sent > 0 && missed > 0);  // otherwise nothing was tested
        CHECK(g_dead_kicks == 0);
        CHECK(fx(&word, FUTEX_WAKE_, 8) == 0);
        std::printf("     signals: %llu reached a thread that was ending or waiting, %llu found none\n",
                    static_cast<unsigned long long>(sent.load()), static_cast<unsigned long long>(missed.load()));
    }
    CHECK(self().pending.load() == 0);
}

// --- thread lifetime ----------------------------------------------------------------

Semaphore g_gate;
uint64_t routine_value(uint64_t arg) { return arg * 2 + 1; }
uint64_t routine_gated(uint64_t arg) {
    while (sem_wait_(&g_gate) != 0) {
    }
    return arg;
}

size_t live_records() {
    std::lock_guard<std::mutex> held(g_heap_lock);
    return g_heap.size() + g_maps.size();
}
// Detached threads release themselves some time after their routine returns.
bool settles(size_t records) {
    for (int i = 0; i < 5000; ++i) {
        if (live_records() == records) return true;
        os::sleep_ms(1);
    }
    return false;
}

void test_thread_lifetime() {
    const size_t baseline = live_records();
    Attr attr;
    pthread_attr_init_(&attr);
    pthread_attr_setstacksize_(&attr, 65536);
    sem_init_(&g_gate, 0, 0);

    // Join: the value, then the record is gone.
    uint64_t thread = 0, value = 0;
    CHECK(pthread_create_(&thread, &attr, reinterpret_cast<uint64_t>(&routine_value), 20) == 0);
    CHECK(pthread_join_(thread, &value) == 0 && value == 41);
    CHECK(live_records() == baseline);

    // The joiner sleeps (no polling) and still takes signals.
    {
        CHECK(pthread_create_(&thread, &attr, reinterpret_cast<uint64_t>(&routine_gated), 5) == 0);
        char name[16];
        CHECK(pthread_setname_np_(thread, "gated") == 0);
        CHECK(pthread_getname_np_(thread, name, sizeof name) == 0 && std::strcmp(name, "gated") == 0);
        CHECK(pthread_getname_np_(thread, name, 3) == ERANGE_);
        CHECK(pthread_kill_(thread, 0) == 0);
        const int delivered = g_signals_delivered.load();
        const uint64_t target = thread;
        std::atomic<bool> joined{false};
        Worker joiner([&] {
            uint64_t result = 0;
            CHECK(pthread_join_(target, &result) == 0 && result == 5);
            joined = true;
        });
        joiner.wait_blocked();
        GuestThread* t = joiner.guest.load();
        for (int i = 0; i < 3; ++i) {
            const int had = g_signals_delivered.load();
            t->pending.fetch_or(1ull << 9);
            os::event_set(t->event);
            while (g_signals_delivered.load() == had) os::yield();
        }
        os::sleep_ms(50);
        CHECK(g_signals_delivered.load() == delivered + 3);  // one handler run per signal, none besides
        CHECK(!joined.load());
        CHECK(pthread_join_(target, nullptr) == EINVAL_);    // somebody joins it already
        CHECK(pthread_detach_(target) == EINVAL_);
        sem_post_(&g_gate);
        joiner.join();
        CHECK(joined.load());
        CHECK(live_records() == baseline);
    }

    // Detached while running; detached after it finished; created detached.
    CHECK(pthread_create_(&thread, &attr, reinterpret_cast<uint64_t>(&routine_gated), 0) == 0);
    CHECK(pthread_detach_(thread) == 0);
    CHECK(pthread_detach_(thread) == EINVAL_);
    CHECK(pthread_join_(thread, nullptr) == EINVAL_);
    sem_post_(&g_gate);
    CHECK(settles(baseline));

    CHECK(pthread_create_(&thread, &attr, reinterpret_cast<uint64_t>(&routine_value), 1) == 0);
    {
        ThreadInfo* info = info_of(thread);
        while (!(info->lifecycle.load() & kFinished)) os::yield();
        CHECK(pthread_getname_np_(thread, nullptr, 0) == ESRCH_);  // finished, not yet joined
        CHECK(pthread_kill_(thread, 0) == ESRCH_);
    }
    CHECK(pthread_detach_(thread) == 0);
    CHECK(live_records() == baseline);

    Attr detached = attr;
    pthread_attr_setdetachstate_(&detached, 1);
    CHECK(pthread_create_(&thread, &detached, reinterpret_cast<uint64_t>(&routine_value), 1) == 0);
    CHECK(settles(baseline));

    // Detach and join racing with the thread's end: the record is released
    // exactly once (a second release is a double free of its blocks).
    for (int i = 0; i < 1500; ++i) {
        CHECK(pthread_create_(&thread, &attr, reinterpret_cast<uint64_t>(&routine_value), 1) == 0);
        for (int spin = (i * 37) % 4000; spin > 0; --spin) os::cpu_relax();
        if (i & 1) CHECK(pthread_detach_(thread) == 0);
        else CHECK(pthread_join_(thread, &value) == 0 && value == 3);
    }
    CHECK(settles(baseline));
    CHECK(g_double_frees == 0);
    {
        std::lock_guard<std::mutex> held(process().threads_lock);
        CHECK(process().threads.size() == 1);  // only this thread is left in the table
    }
}

// --- host threads that become guest threads (Java's) ---------------------------------

std::atomic<int> g_ended{0};
uint64_t count_ended(uint64_t value) {
    g_ended += static_cast<int>(value);
    if (value == 100) throw ThreadExit{0};  // pthread_exit in a destructor
    return 0;
}
std::atomic<bool> g_gate_open{false};
std::atomic<uint64_t> g_exit_self{0};
std::atomic<int> g_exit_tid{0};
uint64_t wait_for_gate(uint64_t) {
    while (!g_gate_open) os::sleep_ms(1);
    g_exit_self = pthread_self_();
    g_exit_tid = self().tid;
    return 0;
}
uint64_t routine_release(uint64_t arg) {
    release_adopted_thread();  // of no concern to a thread of pthread_create
    return current_thread() ? arg : 0;
}

void test_adopted_threads() {
    const size_t baseline = live_records();
    int32_t key = 0;
    CHECK(pthread_key_create_(&key, reinterpret_cast<uint64_t>(&count_ended)) == 0);
    for (int i = 0; i < 600; ++i) {
        std::atomic<uint64_t> thread{0};
        std::atomic<int> tid{0};
        std::atomic<bool> go{false};
        std::thread host([&] {
            release_adopted_thread();  // nothing to release yet
            GuestThread* t = adopt_current_thread();
            CHECK(current_thread() == t);
            CHECK(pthread_setspecific_(key, i == 7 ? 100 : 1) == 0);
            cxa_thread_atexit_impl_(reinterpret_cast<uint64_t>(&count_ended), 2, 0);
            tid = t->tid;
            thread = pthread_self_();
            while (!go) os::yield();
            ++t->call_depth;
            release_adopted_thread();  // guest code still runs on it
            CHECK(current_thread() == t);
            --t->call_depth;
            release_adopted_thread();
            CHECK(!current_thread());
            release_adopted_thread();
        });
        while (!thread) os::yield();
        // As Java's threads on Android: alive for signals, but not to be joined.
        CHECK(pthread_kill_(thread, 0) == 0);
        CHECK(pthread_join_(thread, nullptr) == EINVAL_);
        CHECK(pthread_detach_(thread) == EINVAL_);
        go = true;
        host.join();
        // On a busy machine the destructors may end later than the host thread.
        CHECK(settles(baseline));
        CHECK(do_syscall(self(), 131, static_cast<u64>(process().pid), static_cast<u64>(tid.load()), 0, 0, 0, 0) == -ESRCH_);
        // Its pthread_t points to nothing now, and is not followed.
        CHECK(pthread_kill_(thread, 0) == ESRCH_);
        CHECK(pthread_gettid_np_(thread) == -1);
    }
    CHECK(g_ended.load() == 599 * 3 + 102);

    // The host thread does not wait for a destructor that waits for others. The
    // thread is there until then, for signals too, and is the same to the destructor.
    {
        int32_t waits = 0;
        CHECK(pthread_key_create_(&waits, reinterpret_cast<uint64_t>(&wait_for_gate)) == 0);
        g_gate_open = false;
        g_exit_self = 0;
        uint64_t thread = 0;
        int tid = 0;
        std::thread([&] {
            GuestThread* t = adopt_current_thread();
            CHECK(pthread_setspecific_(waits, 1) == 0);
            thread = pthread_self_();
            tid = t->tid;
            release_adopted_thread();
            CHECK(!current_thread());
        }).join();
        CHECK(pthread_kill_(thread, 0) == 0);
        CHECK(pthread_gettid_np_(thread) == tid);
        CHECK(live_records() > baseline);
        g_gate_open = true;
        CHECK(settles(baseline));
        CHECK(g_exit_self == thread && g_exit_tid == tid);
        CHECK(pthread_kill_(thread, 0) == ESRCH_);
        CHECK(pthread_key_delete_(waits) == 0);
    }
    CHECK(pthread_key_delete_(key) == 0);
    CHECK(g_double_frees == 0);

    uint64_t made = 0, value = 0;
    CHECK(pthread_create_(&made, nullptr, reinterpret_cast<uint64_t>(&routine_release), 9) == 0);
    CHECK(pthread_join_(made, &value) == 0 && value == 9);
    CHECK(live_records() == baseline);
    std::lock_guard<std::mutex> held(process().threads_lock);
    CHECK(process().threads.size() == 1);
}

// What the fast paths cost now (informational).
void report_costs() {
    constexpr int kCalls = 2000000;
    static uint32_t words[1025];
    uint32_t& word = words[0];
    Cond c;
    pthread_cond_init_(&c, nullptr);
    int64_t start = ticks_now();
    for (int i = 0; i < kCalls; ++i) wake_futex(reinterpret_cast<u64>(&word), 1);
    const double direct = ms_since(start) * 1e6 / kCalls;
    start = ticks_now();
    for (int i = 0; i < kCalls; ++i) fx(&word, FUTEX_WAKE_ | FUTEX_PRIVATE_FLAG_, 1);
    const double dispatched = ms_since(start) * 1e6 / kCalls;
    start = ticks_now();
    for (int i = 0; i < kCalls; ++i) pthread_cond_signal_(&c);
    const double signal = ms_since(start) * 1e6 / kCalls;
    // With a sleeper on another word of the bucket a wake takes the bucket's
    // lock and walks its queue, as every wake did before.
    Worker sleeper([&] { fx(&word + 1024, FUTEX_WAIT_, 0); });
    sleeper.wait_blocked();
    start = ticks_now();
    for (int i = 0; i < kCalls; ++i) wake_futex(reinterpret_cast<u64>(&word), 1);
    const double locked = ms_since(start) * 1e6 / kCalls;
    wake_futex(reinterpret_cast<u64>(&word + 1024), 1);
    sleeper.join();
    std::printf("     wake with no waiter: %.1f ns direct, %.1f ns through the test's syscall stub, %.1f ns with the bucket in use\n",
                direct, dispatched, locked);
    std::printf("     pthread_cond_signal with no waiter: %.1f ns\n", signal);
}

void watchdog(void* done) {
    if (!os::event_wait(static_cast<os::Event>(done), int64_t{300} * 1000000000)) {
        std::printf("SCHED_HANG\n");
        std::fflush(stdout);
        _exit(3);
    }
}

int run() {
    process().pid = 1000;
    process().next_tid = 1000;
    const os::Event done = os::event_create(true);
    os::ThreadId watchdog_id = 0;
    os::thread_close(os::thread_start(watchdog, done, 256 << 10, false, &watchdog_id));
    Guest main_thread;
    const struct {
        const char* name;
        void (*test)();
    } tests[] = {
        {"futex basics", test_futex_basics}, {"futex requeue", test_futex_requeue}, {"futex pi", test_futex_pi},
        {"wake races", test_wake_races},     {"thread churn", test_thread_churn},   {"mutex", test_mutex},
        {"cond", test_cond},                 {"rwlock", test_rwlock},               {"semaphore", test_semaphore},
        {"barrier", test_barrier},           {"once", test_once},                   {"signals", test_signals},
        {"thread lifetime", test_thread_lifetime}, {"adopted threads", test_adopted_threads},
    };
    for (const auto& t : tests) {
        const int failures = g_failures.load();
        const int64_t start = ticks_now();
        t.test();
        std::printf("%s %s (%.0f ms)\n", g_failures.load() == failures ? "ok  " : "FAIL", t.name, ms_since(start));
        std::fflush(stdout);
    }
    report_costs();
    os::event_set(done);
    return g_failures.load();
}

}  // namespace
}  // namespace axrb::hle::libc

int main() {
    const int failures = axrb::hle::libc::run();
    if (failures) {
        std::printf("%d checks failed\n", failures);
        return 1;
    }
    std::puts("SCHED_PASS");
    return 0;
}
