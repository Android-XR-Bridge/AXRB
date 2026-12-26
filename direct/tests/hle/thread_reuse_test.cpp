// HLE runtime test: threads that come and go. A thread that ends leaves its
// translator, with the code it translated, to a new one (end_guest_thread and
// new_guest_thread, cpu.h). The new thread must run the code that is in memory
// now, whatever became of the old code and however that happened, and must find
// nothing of the thread before it.
// An ARM64 shared library built with the NDK; run with
//   axrb-direct --hle libaxrb_thread_reuse_test.so --hle-entry axrb_thread_reuse_test
// In the build: the tests "thread-reuse", "thread-reuse-1" (one translator is
// kept, AXRB_DIRECT_KEEP_TRANSLATORS=1) and "thread-reuse-off" (=0).
// It prints one line per failed check and returns the number of failures. Its
// last threads still run when it returns: the process ends around them.

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::atomic<int> failures{0};
std::atomic<long> checks{0}, threads_run{0};

#define CHECK(condition, ...) \
    do { \
        checks.fetch_add(1, std::memory_order_relaxed); \
        if (!(condition) && failures.fetch_add(1) < 40) { \
            char text[160]; \
            snprintf(text, sizeof text, __VA_ARGS__); \
            printf("FAIL %s:%d: %s (%s)\n", __FILE_NAME__, __LINE__, #condition, text); \
            fflush(stdout); \
        } \
    } while (0)

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}
// The parts that repeat something stop early where a new thread is slow.
constexpr double kEnough = 8000;  // ms

// --- threads that all begin with the same function ------------------------------

struct Start {
    void (*run)(void*);
    void* argument;
};
// Jumps to `run`, with nothing but x0 and x1 changed.
extern "C" void* axrb_reuse_door(void* start);
asm(R"(
    .text
    .balign 16
    .type axrb_reuse_door, %function
axrb_reuse_door:
    ldp x1, x0, [x0]
    br x1
)");

pthread_t start_thread(Start& start) {
    pthread_t thread;
    const int error = pthread_create(&thread, nullptr, axrb_reuse_door, &start);
    if (error) {
        printf("FAIL pthread_create: %d\n", error);
        exit(1);
    }
    threads_run.fetch_add(1, std::memory_order_relaxed);
    return thread;
}
void run_thread(void (*run)(void*), void* argument) {
    Start start{run, argument};
    pthread_join(start_thread(start), nullptr);
}
template <class F>
void in_thread(F f) {
    run_thread([](void* p) { (*static_cast<F*>(p))(); }, &f);
}

// --- code that changes ----------------------------------------------------------

constexpr size_t kPage = 4096;
constexpr int kRwx = PROT_READ | PROT_WRITE | PROT_EXEC;
constexpr int kAnonymous = MAP_PRIVATE | MAP_ANONYMOUS;

// A function that returns `value`; the next one is 8 words on.
void put(uint32_t* at, uint32_t value) {
    __atomic_store_n(at + 1, 0xd65f03c0u, __ATOMIC_RELAXED);                              // ret
    __atomic_store_n(at, 0x52800000u | ((value & 0xffff) << 5), __ATOMIC_RELEASE);        // mov w0, #value
}
void flush(uint32_t* at, size_t words = 2) {
    __builtin___clear_cache(reinterpret_cast<char*>(at), reinterpret_cast<char*>(at + words));
}
uint32_t call(uint32_t* at) { return reinterpret_cast<uint32_t (*)()>(at)(); }
uint32_t* map_code(void* at = nullptr, int flags = 0, size_t size = kPage, int protection = kRwx) {
    void* p = mmap(at, size, protection, kAnonymous | flags, -1, 0);
    if (p == MAP_FAILED) {
        printf("FAIL mmap: %d\n", errno);
        exit(1);
    }
    return static_cast<uint32_t*>(p);
}
void expect(uint32_t* at, uint32_t value, const char* what) {
    in_thread([=] {
        const uint32_t got = call(at);
        CHECK(got == value, "%s: %u, not %u", what, got, value);
    });
}

// Every way code can change while nobody has the translator that knows it.
void changes_between_threads() {
    uint32_t* code = map_code();
    uint32_t* const data = map_code(nullptr, 0, kPage, PROT_READ | PROT_WRITE);
    uint32_t value = 0;
    for (int round = 0; round < 20; ++round) {
        put(code, ++value);
        flush(code);
        expect(code, value, "written over, cache cleared");
        expect(code, value, "the same again");

        mprotect(code, kPage, PROT_READ | PROT_WRITE);
        put(code, ++value);
        mprotect(code, kPage, PROT_READ | PROT_EXEC);
        expect(code, value, "mprotect, written over, mprotect");
        mprotect(code, kPage, kRwx);

        // The pages are new: nothing but the unmapping tells of the old code.
        munmap(code, kPage);
        uint32_t* again = map_code(code);
        CHECK(again == code, "mmap gave another address");
        code = again;
        put(code, ++value);
        expect(code, value, "munmap and mmap");

        map_code(code, MAP_FIXED);
        put(code, ++value);
        expect(code, value, "mmap over it");

        uint32_t* other = map_code();
        put(other, ++value);
        CHECK(mremap(other, kPage, kPage, MREMAP_MAYMOVE | MREMAP_FIXED, code) == code, "mremap: %d", errno);
        expect(code, value, "mremap over it");

        // Flushed where nothing can run, as with a second, writable view of
        // the code (below, if two views share their contents here).
        put(code, ++value);
        flush(data);
        expect(code, value, "another address flushed");
    }
    // Two views of the same memory: written and flushed in one, run in the other.
    const int fd = static_cast<int>(syscall(SYS_memfd_create, "code", 0));
    CHECK(fd >= 0 && !ftruncate(fd, kPage), "memfd_create: %d", errno);
    void* write_view = mmap(nullptr, kPage, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    void* run_view = mmap(nullptr, kPage, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    CHECK(write_view != MAP_FAILED && run_view != MAP_FAILED, "two views: %d", errno);
    if (write_view != MAP_FAILED && run_view != MAP_FAILED) {
        put(static_cast<uint32_t*>(write_view), ++value);
        const bool shared = !memcmp(write_view, run_view, 8);
        if (!shared) printf("(the runtime's mappings of one file do not share their contents: that part is left out)\n");
        for (int round = 0; shared && round < 10; ++round) {
            put(static_cast<uint32_t*>(write_view), ++value);
            flush(static_cast<uint32_t*>(write_view));
            expect(static_cast<uint32_t*>(run_view), value, "flushed in another view");
        }
    }
    // More changes than one by one are remembered for a kept translator, not
    // in the order of their addresses.
    constexpr int kMany = 500;
    uint32_t* many = map_code(nullptr, 0, 16 * kPage);
    for (int round = 0; round < 3; ++round) {
        for (int n = 0; n < kMany; ++n) {
            const int i = (n * 263 + round * 77) % kMany;
            put(many + 8 * i, static_cast<uint32_t>(i + round * 1000));
            flush(many + 8 * i);
        }
        in_thread([=] {
            for (int i = 0; i < kMany; ++i) {
                const uint32_t got = call(many + 8 * i);
                CHECK(got == static_cast<uint32_t>(i + round * 1000), "%d of many: %u, round %d", i, got, round);
            }
        });
    }
    munmap(many, 16 * kPage);
    munmap(data, kPage);
    munmap(code, kPage);
}

// The code changes at about the moment the thread that runs it ends: the
// translator may have heard of it and never have come to act on it.
void changes_at_the_end(int rounds) {
    uint32_t* code = map_code();
    put(code, 0);
    flush(code);
    uint32_t random = 12345;
    const double begin = now_ms();
    for (int round = 1; round <= rounds && now_ms() - begin < kEnough; ++round) {
        std::atomic<int> stop{0}, calls{0};
        auto spin = [&] {
            while (!stop.load(std::memory_order_acquire)) {
                call(code);
                calls.store(1, std::memory_order_release);
            }
        };
        Start start{[](void* p) { (*static_cast<decltype(spin)*>(p))(); }, &spin};
        const pthread_t thread = start_thread(start);
        while (!calls.load(std::memory_order_acquire)) sched_yield();
        const uint32_t value = static_cast<uint32_t>(round) & 0xffff;
        put(code, value);
        random = random * 1103515245 + 12345;
        stop.store(1, std::memory_order_release);
        for (uint32_t wait = (random >> 16) & 511; wait; --wait) asm volatile("");
        flush(code);
        pthread_join(thread, nullptr);
        expect(code, value, "changed while the thread before ended");
    }
    munmap(code, kPage);
}

// --- what a thread leaves behind ------------------------------------------------

struct Probe {
    uint64_t x[30];  // 0
    uint64_t lr, sp, nzcv, fpcr, fpsr, tpidr;  // 240
    uint64_t v[64];  // 288
    uint64_t exclusive, stored;  // 800
};
static_assert(offsetof(Probe, v) == 288 && offsetof(Probe, exclusive) == 800);
extern "C" void axrb_reuse_probe(void* probe);
extern "C" void axrb_reuse_spoil(void* probe);
asm(R"(
    .text
    .balign 16
    .type axrb_reuse_probe, %function
axrb_reuse_probe:
    stp x0, x1, [x0]
    stp x2, x3, [x0, #16]
    stp x4, x5, [x0, #32]
    stp x6, x7, [x0, #48]
    stp x8, x9, [x0, #64]
    stp x10, x11, [x0, #80]
    stp x12, x13, [x0, #96]
    stp x14, x15, [x0, #112]
    stp x16, x17, [x0, #128]
    stp x18, x19, [x0, #144]
    stp x20, x21, [x0, #160]
    stp x22, x23, [x0, #176]
    stp x24, x25, [x0, #192]
    stp x26, x27, [x0, #208]
    stp x28, x29, [x0, #224]
    mov x9, sp
    stp x30, x9, [x0, #240]
    mrs x9, nzcv
    mrs x10, fpcr
    stp x9, x10, [x0, #256]
    mrs x9, fpsr
    mrs x10, tpidr_el0
    stp x9, x10, [x0, #272]
    stp q0, q1, [x0, #288]
    stp q2, q3, [x0, #320]
    stp q4, q5, [x0, #352]
    stp q6, q7, [x0, #384]
    stp q8, q9, [x0, #416]
    stp q10, q11, [x0, #448]
    stp q12, q13, [x0, #480]
    stp q14, q15, [x0, #512]
    stp q16, q17, [x0, #544]
    stp q18, q19, [x0, #576]
    stp q20, q21, [x0, #608]
    stp q22, q23, [x0, #640]
    stp q24, q25, [x0, #672]
    stp q26, q27, [x0, #704]
    stp q28, q29, [x0, #736]
    stp q30, q31, [x0, #768]
    // A store for which this thread made no load.
    add x9, x0, #800
    mov x10, #77
    stxr w11, x10, [x9]
    str x11, [x0, #808]
    ret

    .balign 16
    .type axrb_reuse_spoil, %function
axrb_reuse_spoil:
    add x9, x0, #800
    mov x10, #0x3c00000      // round to zero, flush to zero, default NaN
    msr fpcr, x10
    mov x10, #0x9f
    movk x10, #0x800, lsl #16
    msr fpsr, x10
    mov x10, #0xf0000000
    msr nzcv, x10
    mov x1, #-1
    .irp r, 2,3,4,5,6,7,8,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29
    mov x\r, x1
    .endr
    .irp r, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    dup v\r\().2d, x1
    .endr
    ldxr x0, [x9]            // and no store
    ret
)");

thread_local int t_number = 7;
pthread_key_t g_key;
std::atomic<int> g_handled{0};

void nothing_left() {
    pthread_key_create(&g_key, nullptr);
    struct sigaction action{};
    action.sa_handler = [](int) { g_handled.fetch_add(1); };
    sigaction(SIGUSR1, &action, nullptr);
    char main_name[16] = "";
    pthread_getname_np(pthread_self(), main_name, sizeof main_name);
    for (int round = 0; round < 50; ++round) {
        Probe probe{};
        run_thread(axrb_reuse_spoil, &probe);
        run_thread(axrb_reuse_probe, &probe);
        for (int i = 2; i < 30; ++i) CHECK(probe.x[i] == 0, "x%d is %llx, round %d", i, static_cast<unsigned long long>(probe.x[i]), round);
        for (int i = 0; i < 64; ++i) CHECK(probe.v[i] == 0, "v%d is %llx, round %d", i / 2, static_cast<unsigned long long>(probe.v[i]), round);
        CHECK(probe.nzcv == 0 && probe.fpcr == 0 && probe.fpsr == 0, "nzcv %llx fpcr %llx fpsr %llx", static_cast<unsigned long long>(probe.nzcv),
              static_cast<unsigned long long>(probe.fpcr), static_cast<unsigned long long>(probe.fpsr));
        CHECK(probe.stored == 1 && probe.exclusive == 0, "an exclusive store without a load: %llu", static_cast<unsigned long long>(probe.stored));

        static char stack[32768];
        in_thread([] {
            t_number = 9;
            errno = 99;
            pthread_setspecific(g_key, stack);
            pthread_setname_np(pthread_self(), "spoiled");
            sigset_t set;
            sigemptyset(&set);
            sigaddset(&set, SIGUSR1);
            pthread_sigmask(SIG_BLOCK, &set, nullptr);
            pthread_kill(pthread_self(), SIGUSR1);  // stays pending
            stack_t alternative{};
            alternative.ss_sp = stack;
            alternative.ss_size = sizeof stack;
            sigaltstack(&alternative, nullptr);
        });
        const int handled = g_handled.load();
        in_thread([&] {
            CHECK(t_number == 7, "a thread_local is %d", t_number);
            CHECK(errno == 0, "errno is %d", errno);
            CHECK(pthread_getspecific(g_key) == nullptr, "a key has a value");
            char name[16] = "";
            pthread_getname_np(pthread_self(), name, sizeof name);
            CHECK(!strcmp(name, main_name), "the name is %s", name);
            sigset_t set;
            sigemptyset(&set);
            pthread_sigmask(SIG_BLOCK, nullptr, &set);
            CHECK(!sigismember(&set, SIGUSR1), "SIGUSR1 is blocked");
            sigpending(&set);
            CHECK(!sigismember(&set, SIGUSR1), "SIGUSR1 is pending");
            stack_t alternative{};
            sigaltstack(nullptr, &alternative);
            CHECK(alternative.ss_flags & SS_DISABLE, "there is a signal stack");
        });
        CHECK(g_handled.load() == handled, "the signal of an ended thread arrived");
    }
}

// --- work with a result that is known -------------------------------------------

uint64_t work(uint32_t kind, uint32_t seed) {
    uint64_t sum = seed;
    switch (kind % 5) {
        case 0: {
            std::map<std::string, int> m;
            for (int i = 0; i < 12; ++i) m["key" + std::to_string((seed * 31 + i * 7) % 50)] = i;
            for (auto& [k, v] : m) sum = sum * 31 + k.size() + static_cast<uint64_t>(v);
            break;
        }
        case 1: {
            std::vector<uint32_t> v(100);
            for (uint32_t i = 0; i < 100; ++i) v[i] = (i * 7919 + seed) % 1009;
            std::sort(v.begin(), v.end());
            for (uint32_t x : v) sum = sum * 33 + x;
            break;
        }
        case 2: {
            std::ostringstream o;
            o << seed << ' ' << 1.5 * seed << ' ' << std::hex << seed * 77;
            for (char c : o.str()) sum = sum * 37 + static_cast<unsigned char>(c);
            break;
        }
        case 3: {
            double d = seed + 1;
            for (int i = 0; i < 40; ++i) d = d * 1.25 - static_cast<double>(static_cast<int>(d) / 3) + 0.125 * i;
            memcpy(&sum, &d, 8);
            break;
        }
        default: {
            std::atomic<uint64_t> a{seed};
            for (int i = 0; i < 50; ++i) a.fetch_add(static_cast<uint64_t>(i) * a.load() + 1);
            sum = a.load();
            break;
        }
    }
    return sum;
}
void check_work(const char* what) {
    uint64_t expected[5], got[5] = {};
    for (uint32_t k = 0; k < 5; ++k) expected[k] = work(k, 1234 + k);
    in_thread([&] { for (uint32_t k = 0; k < 5; ++k) got[k] = work(k, 1234 + k); });
    for (uint32_t k = 0; k < 5; ++k) CHECK(got[k] == expected[k], "work %u after a thread that %s", k, what);
}

// --- threads that end badly -----------------------------------------------------

thread_local sigjmp_buf t_jump;
void jump_out(int) {
    static std::atomic<int> times{0};
    if (times.fetch_add(1) > 1000) {
        printf("FAIL signals without end\n");
        _exit(3);
    }
    siglongjmp(t_jump, 1);
}
void bad_ends() {
    struct sigaction leave{}, jump{};
    leave.sa_handler = [](int) { pthread_exit(nullptr); };
    jump.sa_handler = jump_out;
    struct sigaction old_segv{};
    sigaction(SIGUSR2, &leave, nullptr);
    sigaction(SIGURG, &jump, nullptr);
    sigaction(SIGSEGV, &jump, &old_segv);
    for (int round = 0; round < 10; ++round) {
        in_thread([] { work(1, 5); pthread_kill(pthread_self(), SIGUSR2); work(2, 5); CHECK(false, "pthread_exit in a handler returned"); });
        for (int i = 0; i < 3; ++i) check_work("ended in a signal handler");
        in_thread([] { if (!sigsetjmp(t_jump, 1)) { work(1, 5); pthread_kill(pthread_self(), SIGURG); work(2, 5); CHECK(false, "siglongjmp did not"); } });
        for (int i = 0; i < 3; ++i) check_work("jumped out of a signal handler");
        // (The rest of the translated block runs before the handler does, so
        // the frame must not be left in it: a call ends it.)
        in_thread([] { if (!sigsetjmp(t_jump, 1)) { *reinterpret_cast<volatile int*>(16) = 1; CHECK(false, "a store to 16 went on"); } });
        for (int i = 0; i < 3; ++i) check_work("caught a fault");
        // Code is mapped where a thread ended up in none (in the middle of a
        // hole that no thread's stack fills).
        constexpr size_t kHole = 64 << 20;
        uint32_t* hole = map_code(nullptr, MAP_NORESERVE, kHole, PROT_NONE);
        uint32_t* code = hole + kHole / 8;
        munmap(hole, kHole);
        in_thread([=] { if (!sigsetjmp(t_jump, 1)) { call(code); CHECK(false, "a call to no code returned"); } });
        CHECK(map_code(code) == code, "mmap gave another address");
        put(code, static_cast<uint32_t>(round + 100));
        expect(code, static_cast<uint32_t>(round + 100), "code where there was none");
        munmap(code, kPage);
    }
    sigaction(SIGSEGV, &old_segv, nullptr);
}

// --- many threads by chance -----------------------------------------------------

uint32_t next(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s >> 3;
}

constexpr int kFunctions = 96;
struct Crowd {
    uint32_t* code;
    uint32_t versions[kFunctions];
    std::atomic<int> half{0}, go{0};
    bool two_halves = false;
};
struct Member {
    Crowd* crowd;
    uint32_t seed;
    Start start;
    pthread_t thread;
};
void member(void* p) {
    Member& me = *static_cast<Member*>(p);
    Crowd& crowd = *me.crowd;
    uint32_t seed = me.seed;
    for (int half = 0; half < 1 + crowd.two_halves; ++half) {
        for (int i = 0; i < 40; ++i) {
            const uint32_t f = next(seed) % kFunctions, got = call(crowd.code + 8 * f);
            CHECK(got == crowd.versions[f], "function %u: %u, not %u", f, got, crowd.versions[f]);
        }
        if (!(next(seed) % 4)) {
            const uint32_t kind = next(seed), with = next(seed) % 1000;
            const uint64_t first = work(kind, with);
            CHECK(first == work(kind, with), "work %u with %u", kind % 5, with);
        }
        if (half || !crowd.two_halves) return;
        crowd.half.fetch_add(1);
        while (!crowd.go.load(std::memory_order_acquire)) usleep(50);
    }
}
void by_chance(int rounds, uint32_t seed) {
    Crowd crowd;
    crowd.code = map_code();
    uint32_t version = 0;
    const auto change = [&](int count) {
        const bool protect = !(next(seed) % 3);
        if (protect) mprotect(crowd.code, kPage, PROT_READ | PROT_WRITE);
        for (int i = 0; i < count; ++i) {
            const uint32_t f = next(seed) % kFunctions;
            put(crowd.code + 8 * f, crowd.versions[f] = ++version & 0xffff);
            if (!protect) flush(crowd.code + 8 * f);
        }
        if (protect) mprotect(crowd.code, kPage, kRwx);
    };
    for (int f = 0; f < kFunctions; ++f) put(crowd.code + 8 * f, crowd.versions[f] = ++version);
    flush(crowd.code, 8 * kFunctions);
    const double begin = now_ms();
    for (int round = 0; round < rounds && now_ms() - begin < kEnough; ++round) {
        change(static_cast<int>(next(seed) % 8));
        // Mostly a few, at times more than translators are kept.
        std::vector<Member> members(1 + next(seed) % (next(seed) % 4 ? 6 : 24));
        crowd.two_halves = !(next(seed) % 3);
        crowd.half = crowd.go = 0;
        for (Member& m : members) {
            m.crowd = &crowd;
            m.seed = next(seed) | 1;
            m.start = {member, &m};
            m.thread = start_thread(m.start);
        }
        if (crowd.two_halves) {
            while (crowd.half.load() != static_cast<int>(members.size())) usleep(50);
            change(static_cast<int>(1 + next(seed) % 8));  // with all of them alive, and some translators kept
            crowd.go.store(1, std::memory_order_release);
        }
        for (Member& m : members) pthread_join(m.thread, nullptr);
    }
    munmap(crowd.code, kPage);
}

// They never end: the process does, with threads and translators changing hands.
void* restless(void*) {
    for (;;) {
        pthread_t t;
        if (!pthread_create(&t, nullptr, [](void*) -> void* { work(0, 3); return nullptr; }, nullptr)) pthread_join(t, nullptr);
    }
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_thread_reuse_test(int, char**, char**) {
    const char* chosen = getenv("THREAD_REUSE_ROUNDS");
    const int times = chosen && atoi(chosen) > 0 ? atoi(chosen) : 1;
    const auto part = [](const char* name, auto run) {
        const double begin = now_ms();
        const int before = failures.load();
        run();
        printf("%-34s %6.0f ms, %d failure(s)\n", name, now_ms() - begin, failures.load() - before);
        fflush(stdout);
    };
    for (int i = 0; i < times && !failures.load(); ++i) {
        part("changes between threads", [] { changes_between_threads(); });
        part("changes at the end of a thread", [] { changes_at_the_end(1500); });
        part("nothing left", [] { nothing_left(); });
        part("threads that end badly", [] { bad_ends(); });
        part("by chance", [&] { by_chance(300, 0x9e3779b9u + static_cast<uint32_t>(i) * 7919); });
    }
    for (int i = 0; i < 4; ++i) {
        pthread_t t;
        pthread_create(&t, nullptr, restless, nullptr);
        pthread_detach(t);
    }
    usleep(20000);
    printf("thread reuse test: %d failure(s), %ld threads, %ld checks\n", failures.load(), threads_run.load(), checks.load());
    fflush(stdout);
    return failures.load() != 0;
}
