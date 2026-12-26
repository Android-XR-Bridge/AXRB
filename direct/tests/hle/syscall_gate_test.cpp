// HLE runtime test: syscall(2) from guest code, whose calls run either inside
// translated code or from the run loop (syscall_runs_in_jit, libc_sys.cpp) and
// are sent there before the host function starts (set_host_call_gate, cpu.h).
// An ARM64 shared library built with the NDK; run with
//   axrb-direct --hle libaxrb_syscall_gate_test.so --hle-entry axrb_syscall_gate_test
// under each translator (AXRB_DIRECT_TRANSLATOR=dynarmic, digitalis). In the
// build: the tests "syscall-gate" and "syscall-gate-digitalis".
// It prints one line per failed check and returns the number of failures; a
// lost wakeup or signal shows as a failed check (waits carry long timeouts).
// The last line gives the number of syscall() calls made: with
// AXRB_DIRECT_TRACE=hle AXRB_DIRECT_TRACE_ONLY=libc.so:syscall the log has
// that many lines from this library and one from the companion's first getpid
// (a call started twice would have two).

#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <initializer_list>

namespace {

int failures = 0;
std::atomic<long> calls{0};

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++failures; \
            printf("FAIL %s:%d: %s (errno %d)\n", __FILE__, __LINE__, #condition, errno); \
            fflush(stdout); \
        } \
    } while (0)

template <class... A>
long sc(long nr, A... a) {
    calls.fetch_add(1, std::memory_order_relaxed);
    return syscall(nr, a...);
}

long futex(void* word, int op, uint32_t value, const timespec* timeout = nullptr, void* word2 = nullptr,
           uint32_t value3 = 0) {
    return sc(SYS_futex, word, op, value, timeout, word2, value3);
}

int64_t now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

std::atomic<int> usr1{0}, usr2{0};
void on_usr1(int) { usr1.fetch_add(1); }
void on_usr2(int) { usr2.fetch_add(1); }

// Wakes with `op` until one waiter was woken (the waiter may not sleep yet).
bool wake_one(void* word, int op, uint32_t bitset = 0) {
    const int64_t deadline = now_ms() + 20000;
    while (now_ms() < deadline) {
        const long r = futex(word, op, 1, nullptr, nullptr, bitset);
        if (r == 1) return true;
        if (r != 0) return false;
        usleep(200);
    }
    return false;
}

struct Waiter {
    std::atomic<uint32_t> word{0};
    int op = FUTEX_WAIT;
    uint32_t bitset = 0;
    long result = 0;
    int error = 0;
    std::atomic<bool> started{false}, done{false};
};
void* wait_thread(void* arg) {
    auto* w = static_cast<Waiter*>(arg);
    w->started.store(true);
    errno = 0;
    w->result = futex(&w->word, w->op, 0, nullptr, nullptr, w->bitset);
    w->error = errno;
    w->done.store(true);
    return nullptr;
}

// --- the calls that stay in translated code ----------------------------------

void test_plain_calls() {
    CHECK(sc(SYS_getpid) == getpid());
    CHECK(sc(SYS_gettid) == gettid());
    CHECK(sc(SYS_getuid) == static_cast<long>(getuid()));
    timespec a{}, b{};
    clock_gettime(CLOCK_MONOTONIC, &a);
    CHECK(sc(SYS_clock_gettime, CLOCK_MONOTONIC, &b) == 0);
    const int64_t d = (b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec);
    CHECK(d >= 0 && d < 5000000000ll);
    CHECK(sc(SYS_sched_yield) == 0);
    // An error: -1 and errno, whichever side runs the call.
    errno = 0;
    CHECK(sc(SYS_clock_gettime, 12345, &b) == -1 && errno == EINVAL);
    errno = 0;
    CHECK(sc(9999) == -1 && errno == ENOSYS);
    // Seven arguments' worth of registers survive: x19.. and the results.
    long sum = 0;
    for (int i = 0; i < 1000; ++i) sum += sc(SYS_gettid) - gettid() + i;
    CHECK(sum == 499500);
}

// --- futex wakes (translated code) against waits (run loop) ---------------------

void test_wake_without_waiters() {
    uint32_t word = 0;
    CHECK(futex(&word, FUTEX_WAKE, 1) == 0);
    CHECK(futex(&word, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, INT32_MAX) == 0);
    CHECK(futex(&word, FUTEX_WAKE_BITSET | FUTEX_PRIVATE_FLAG, 1, nullptr, nullptr, FUTEX_BITSET_MATCH_ANY) == 0);
    errno = 0;
    CHECK(futex(&word, FUTEX_WAKE_BITSET, 1, nullptr, nullptr, 0) == -1 && errno == EINVAL);
    CHECK(futex(&word, FUTEX_WAKE, 0) == 0);
    // Not a wake: from the run loop, with its own semantics.
    uint32_t other = 0;
    CHECK(sc(SYS_futex, &word, FUTEX_WAKE_OP, 1, 1L, &other, FUTEX_OP(FUTEX_OP_SET, 7, FUTEX_OP_CMP_EQ, 0)) == 0);
    CHECK(other == 7);
    CHECK(sc(SYS_futex, &word, FUTEX_REQUEUE, 1, 1L, &other, 0) == 0);
    errno = 0;
    CHECK(futex(&word, 99, 0) == -1 && errno == ENOSYS);
}

void test_wait_results() {
    uint32_t word = 5;
    errno = 0;
    CHECK(futex(&word, FUTEX_WAIT, 4) == -1 && errno == EAGAIN);
    timespec brief{0, 20000000};
    const int64_t before = now_ms();
    errno = 0;
    CHECK(futex(&word, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 5, &brief) == -1 && errno == ETIMEDOUT);
    CHECK(now_ms() - before >= 15);
    errno = 0;
    CHECK(futex(&word, FUTEX_WAIT_BITSET, 5, nullptr, nullptr, 0) == -1 && errno == EINVAL);
}

void test_wake_wakes() {
    for (int op : {FUTEX_WAKE, FUTEX_WAKE | FUTEX_PRIVATE_FLAG}) {
        Waiter w;
        pthread_t t;
        pthread_create(&t, nullptr, wait_thread, &w);
        CHECK(wake_one(&w.word, op));
        pthread_join(t, nullptr);
        CHECK(w.result == 0);
    }
    // A bit set that does not match wakes nobody.
    Waiter w;
    w.op = FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG;
    w.bitset = 2;
    pthread_t t;
    pthread_create(&t, nullptr, wait_thread, &w);
    for (int i = 0; i < 200; ++i) {
        CHECK(futex(&w.word, FUTEX_WAKE_BITSET | FUTEX_PRIVATE_FLAG, 1, nullptr, nullptr, 1) == 0);
        usleep(100);
    }
    CHECK(!w.done.load());
    CHECK(wake_one(&w.word, FUTEX_WAKE_BITSET | FUTEX_PRIVATE_FLAG, 2));
    pthread_join(t, nullptr);
    CHECK(w.result == 0);
}

// Two threads hand a token back and forth: every wake is a call in translated
// code, every wait one from the run loop. A lost wakeup ends in a timeout.
struct PingPong {
    std::atomic<uint32_t> turn{0};
    int rounds = 0;
    std::atomic<int> timeouts{0};
};
void pass_turn(PingPong& p, uint32_t mine, int rounds) {
    for (int i = 0; i < rounds; ++i) {
        for (;;) {
            const uint32_t seen = p.turn.load();
            if (seen == mine) break;
            timespec limit{20, 0};
            if (futex(&p.turn, FUTEX_WAIT_PRIVATE, seen, &limit) == -1 && errno == ETIMEDOUT) {
                p.timeouts.fetch_add(1);
                return;
            }
        }
        p.turn.store(mine ^ 1);
        futex(&p.turn, FUTEX_WAKE_PRIVATE, 1);
    }
}
void* pong_thread(void* arg) {
    auto* p = static_cast<PingPong*>(arg);
    pass_turn(*p, 1, p->rounds);
    return nullptr;
}
void test_ping_pong() {
    PingPong p;
    p.rounds = 3000;
    pthread_t t;
    pthread_create(&t, nullptr, pong_thread, &p);
    pass_turn(p, 0, p.rounds);
    pthread_join(t, nullptr);
    CHECK(p.timeouts.load() == 0);
}

// --- signals ------------------------------------------------------------------------

void test_signals() {
    struct sigaction sa {};
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, nullptr);  // no SA_RESTART
    sa.sa_handler = on_usr2;
    sigaction(SIGUSR2, &sa, nullptr);

    // A signal the call itself raises is handled before the call returns.
    usr2.store(0);
    CHECK(sc(SYS_tgkill, getpid(), gettid(), SIGUSR2) == 0);
    CHECK(usr2.load() == 1);

    // A wait from syscall() is interrupted: the handler runs, the wait ends.
    {
        usr1.store(0);
        Waiter w;
        pthread_t t;
        pthread_create(&t, nullptr, wait_thread, &w);
        const int64_t deadline = now_ms() + 20000;
        while (!w.done.load() && now_ms() < deadline) {
            if (w.started.load()) pthread_kill(t, SIGUSR1);
            usleep(1000);
        }
        CHECK(w.done.load());
        if (!w.done.load()) wake_one(&w.word, FUTEX_WAKE);
        pthread_join(t, nullptr);
        CHECK(w.result == -1 && w.error == EINTR);
        CHECK(usr1.load() >= 1);
    }

    // Signals sent to a thread that only makes calls in translated code
    // (wakes, ids) are handled there, with no call from the run loop needed.
    {
        usr1.store(0);
        std::atomic<bool> stop{false};
        struct Context {
            pthread_t target;
            std::atomic<bool>* stop;
            int sent = 0;
        } context{pthread_self(), &stop};
        pthread_t t;
        pthread_create(&t, nullptr, [](void* arg) -> void* {
            auto* c = static_cast<Context*>(arg);
            while (!c->stop->load()) {
                pthread_kill(c->target, SIGUSR1);
                ++c->sent;
                usleep(500);
            }
            return nullptr;
        }, &context);
        uint32_t word = 0;
        long bad = 0;
        const int64_t deadline = now_ms() + 20000;
        while (usr1.load() < 20 && now_ms() < deadline) {
            bad += futex(&word, FUTEX_WAKE_PRIVATE, 1) != 0;
            bad += sc(SYS_gettid) != gettid();
        }
        stop.store(true);
        pthread_join(t, nullptr);
        CHECK(usr1.load() >= 20);
        CHECK(bad == 0);
    }

    // The pthread functions' own way out of translated code (a contended
    // mutex with a signal pending) still works: the handler runs while the
    // thread keeps waiting for the mutex, which it then gets.
    {
        usr1.store(0);
        static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
        static std::atomic<int> stage{0};
        stage.store(0);
        pthread_mutex_lock(&mutex);
        pthread_t t;
        pthread_create(&t, nullptr, [](void*) -> void* {
            stage.store(1);
            pthread_mutex_lock(&mutex);
            stage.store(2);
            pthread_mutex_unlock(&mutex);
            return nullptr;
        }, nullptr);
        const int64_t deadline = now_ms() + 20000;
        while (usr1.load() < 5 && now_ms() < deadline) {
            if (stage.load() == 1) pthread_kill(t, SIGUSR1);
            usleep(1000);
        }
        CHECK(usr1.load() >= 5);
        CHECK(stage.load() == 1);
        pthread_mutex_unlock(&mutex);
        pthread_join(t, nullptr);
        CHECK(stage.load() == 2);
    }
    signal(SIGUSR1, SIG_DFL);
    signal(SIGUSR2, SIG_DFL);
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_syscall_gate_test(int, char**, char**) {
    test_plain_calls();
    test_wake_without_waiters();
    test_wait_results();
    test_wake_wakes();
    test_ping_pong();
    test_signals();
    printf("syscall gate test: %d failure(s), %ld syscall() calls\n", failures, calls.load());
    fflush(stdout);
    return failures;
}

// --- a crash (axrb_crash_handler_test) ----------------------------------------------

#include <setjmp.h>

namespace {

struct sigaction before_ours[NSIG];
sigjmp_buf repaired;
volatile int repairs = 0;
int crashes = 0;

// The page is not there, so each read of it is a fault (one whose value nobody
// uses may be left out by the translator).
int read_nowhere(uintptr_t offset) { return *reinterpret_cast<volatile int*>(0x10000 + offset); }

// What a garbage collector does: it knows the fault, repairs it and goes on.
void repair(int, siginfo_t*, void*) {
    repairs = repairs + 1;
    siglongjmp(repaired, 1);
}

// What Unity's crash handler does: it passes the signal on to the handler that
// was there before, and returns if there was none.
void pass_on(int signal, siginfo_t* info, void* context) {
    if (++crashes > 100) {
        printf("FAIL the crash handler ran %d times and the app goes on\n", crashes - 1);
        fflush(stdout);
        _exit(1);
    }
    const struct sigaction& before = before_ours[signal];
    if (before.sa_handler == SIG_DFL) return;
    before.sa_sigaction(signal, info, context);
}

}  // namespace

// An app that crashes while it has a crash handler of its own: it must end, as
// on Android, with one report. The tests "crash-handler" and
// "crash-handler-digitalis" look for that in the log ("fatal signal 11"), and that
// the 3,001st of the faults repaired before (address 12ee0) is not in it.
extern "C" __attribute__((visibility("default"))) int axrb_crash_handler_test(int, char**, char**) {
    struct sigaction sa {};
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sa.sa_sigaction = repair;
    for (int signal : {SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGSEGV, SIGSTKFLT, SIGSYS, SIGTRAP}) {
        sigaction(signal, &sa, &before_ours[signal]);
        CHECK(before_ours[signal].sa_handler != SIG_DFL && before_ours[signal].sa_handler != SIG_IGN);
        CHECK(before_ours[signal].sa_flags & SA_SIGINFO);
    }
    // The translated code may be past the next few reads when the handler runs.
    volatile int sum = 0;
    for (volatile int i = 0; i < 100000 && repairs < 5000; i = i + 1)
        if (!sigsetjmp(repaired, 1)) sum = sum + read_nowhere(repairs * 4);
    CHECK(repairs == 5000);
    printf("crash handler test: %d failure(s), %d faults repaired, now a crash\n", failures, repairs);
    fflush(stdout);
    sa.sa_sigaction = pass_on;
    sigaction(SIGSEGV, &sa, nullptr);
    for (;;) sum = sum + read_nowhere(0xbad0);
}
