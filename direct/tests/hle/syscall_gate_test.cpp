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

// --- abort() (axrb_abort_test) ------------------------------------------------------

#include <assert.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <sys/select.h>

#include <exception>

#ifdef __BIONIC__
extern "C" void android_set_abort_message(const char*);
extern "C" int __android_log_assert(const char*, const char*, const char*, ...) __attribute__((weak));
extern "C" void __android_log_set_aborter(void (*)(const char*)) __attribute__((weak));
extern "C" void __android_log_call_aborter(const char*) __attribute__((weak));
extern "C" void __android_log_default_aborter(const char*) __attribute__((weak));
extern "C" void __stack_chk_fail();
extern "C" char* __getcwd_chk(char*, size_t, size_t);
constexpr int kAbortCode = SI_QUEUE;  // Android 16 and versions before it
#else
constexpr int kAbortCode = SI_TKILL;
#endif

namespace {

sigjmp_buf escape;
volatile int aborts = 0;       // how often the handler ran
volatile int abort_errors = 0;  // checks that failed in it
volatile pid_t aborting = 0;

bool abort_blocked() {
    sigset_t mask;
    sigprocmask(SIG_SETMASK, nullptr, &mask);
    return sigismember(&mask, SIGABRT);
}

void block_abort(int how) {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGABRT);
    sigprocmask(how, &mask, nullptr);
}

void check_abort(int signal, siginfo_t* info) {
    aborts = aborts + 1;
    if (signal != SIGABRT || info->si_signo != SIGABRT || info->si_code != kAbortCode || info->si_pid != getpid() ||
        gettid() != aborting || !abort_blocked()) {
        abort_errors = abort_errors + 1;
        printf("FAIL signal %d, code %d, sent by %d to thread %d, blocked %d\n", signal, info->si_code, info->si_pid, gettid(),
               abort_blocked());
    }
}

void on_abort_escape(int signal, siginfo_t* info, void*) {
    check_abort(signal, info);
    siglongjmp(escape, 1);
}

void on_abort_return(int signal, siginfo_t* info, void*) {
    check_abort(signal, info);
    printf("abort handler ran, %d time(s), %d failure(s)\n", aborts, failures + abort_errors);
    if (aborts != 1) printf("FAIL the handler ran more than once\n");
    fflush(stdout);
}

void on_abort_abort(int signal, siginfo_t* info, void* context) {
    on_abort_return(signal, info, context);
    if (aborts > 3) _exit(1);
    abort();
}

pthread_mutex_t held_by_abort = PTHREAD_MUTEX_INITIALIZER;

void on_abort_wait(int signal, siginfo_t* info, void* context) {
    on_abort_return(signal, info, context);
    pthread_mutex_lock(&held_by_abort);
}

// Crash reporters pass the signal on: to the handler that was there before, or
// by putting that one back and sending the signal again.
struct sigaction before_abort;

void on_abort_pass_on(int signal, siginfo_t* info, void* context) {
    on_abort_return(signal, info, context);
    if (before_abort.sa_handler != SIG_DFL) before_abort.sa_sigaction(signal, info, context);
}

void on_abort_send_again(int signal, siginfo_t* info, void* context) {
    on_abort_return(signal, info, context);
    sigaction(SIGABRT, &before_abort, nullptr);
    syscall(SYS_tgkill, getpid(), gettid(), SIGABRT);
}

// Ends in the handler, which goes back to here.
template <class F>
void aborts_once(const char* what, F&& f) {
    const int before = aborts, errors = abort_errors;
    const bool blocked = abort_blocked();
    aborting = gettid();
    if (!sigsetjmp(escape, 1)) {
        f();
        printf("FAIL %s returned\n", what);
        ++failures;
    }
    if (aborts != before + 1 || abort_errors != errors || abort_blocked() != blocked) {
        printf("FAIL %s: the handler ran %d time(s) with %d error(s), SIGABRT blocked %d, before %d\n", what,
               aborts - before, abort_errors - errors, abort_blocked(), blocked);
        ++failures;
    }
}

void abort_ways() {
    aborts_once("abort", [] { abort(); });
    aborts_once("std::terminate", [] { std::terminate(); });
#ifdef __BIONIC__
    aborts_once("__assert2", [] { __assert2("file.cpp", 1, "function", "expression"); });
    aborts_once("android_set_abort_message", [] {
        android_set_abort_message("a message");
        abort();
    });
    aborts_once("__stack_chk_fail", [] { __stack_chk_fail(); });
    aborts_once("__getcwd_chk", [] {
        char small[8];
        __getcwd_chk(small, 100, sizeof small);
    });
    if (__android_log_assert) aborts_once("__android_log_assert", [] { __android_log_assert("condition", "tag", "text %d", 1); });
#endif
}

#ifdef __BIONIC__
// An aborter of the app's own (__android_log_set_aborter): what it was called with.
char aborter_text[64];
volatile int aborters = 0;

void keep_text(const char* text) {
    aborters = aborters + 1;
    snprintf(aborter_text, sizeof aborter_text, "%s", text);
}

void escape_with_text(const char* text) {
    keep_text(text);
    siglongjmp(escape, 1);
}

#define CHECK_ABORTER(count, text) CHECK(aborters == (count) && !strcmp(aborter_text, text))

void aborter_ways() {
    if (!__android_log_assert || !__android_log_set_aborter || !__android_log_call_aborter || !__android_log_default_aborter) {
        printf("FAIL liblog has no aborters\n");
        ++failures;
        return;
    }
    const int before = aborts;
    aborters = 0;
    __android_log_set_aborter(escape_with_text);
    if (!sigsetjmp(escape, 1)) __android_log_assert("condition", "tag", "text %d", 1);
    CHECK_ABORTER(1, "text 1");
    if (!sigsetjmp(escape, 1)) __android_log_assert("1 %d 2", "tag", nullptr);
    CHECK_ABORTER(2, "Assertion failed: 1 %d 2");
    if (!sigsetjmp(escape, 1)) __android_log_assert(nullptr, "tag", nullptr);
    CHECK_ABORTER(3, "Unspecified assertion failed");
    if (!sigsetjmp(escape, 1)) __android_log_call_aborter("called");
    CHECK_ABORTER(4, "called");
    // An aborter may return. Then the caller goes on, but __android_log_assert calls abort().
    __android_log_set_aborter(keep_text);
    __android_log_call_aborter("back");
    CHECK_ABORTER(5, "back");
    CHECK(aborts == before);
    aborts_once("an aborter that returns", [] { __android_log_assert("condition", "tag", "text %d", 2); });
    CHECK_ABORTER(6, "text 2");
    __android_log_set_aborter(__android_log_default_aborter);
    aborts_once("__android_log_assert, default aborter", [] { __android_log_assert("condition", "tag", "text %d", 3); });
    aborts_once("__android_log_call_aborter, default aborter", [] { __android_log_call_aborter("called"); });
    CHECK(aborters == 6);
}

// Android's old C++ library: it does not throw, not even in operator new.
void libstdcxx_ways() {
    void* library = dlopen("libstdc++.so", RTLD_NOW);
    static void (*pure_virtual)();
    static void* (*operator_new)(size_t);
    pure_virtual = reinterpret_cast<void (*)()>(library ? dlsym(library, "__cxa_pure_virtual") : nullptr);
    operator_new = reinterpret_cast<void* (*)(size_t)>(library ? dlsym(library, "_Znwm") : nullptr);
    CHECK(pure_virtual && operator_new);
    if (!pure_virtual || !operator_new) return;
    aborts_once("__cxa_pure_virtual", [] { pure_virtual(); });
    aborts_once("operator new", [] { operator_new(size_t{1} << 62); });
    void* p = operator_new(100);
    CHECK(p != nullptr);
    free(p);
}
#endif

}  // namespace

// abort() runs the app's own handler for SIGABRT (a crash reporter's), once and
// on the thread that called it. The handler may leave with siglongjmp. After that
// the app ends in one of these ways, given as the argument: the handler returns
// (no argument), calls abort() itself ("again"), passes the signal on ("old",
// "send"), waits for a lock this thread holds ("wait": the app hangs for 30
// seconds), or there is none ("none", "ignore").
extern "C" __attribute__((visibility("default"))) int axrb_abort_test(int argc, char** argv, char**) {
    struct sigaction sa {};
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sa.sa_sigaction = on_abort_escape;
    sigaction(SIGABRT, &sa, &before_abort);
    abort_ways();
#ifdef __BIONIC__  // newer versions of glibc end the process then
    block_abort(SIG_BLOCK);
    aborts_once("abort with SIGABRT blocked", [] { abort(); });
    block_abort(SIG_UNBLOCK);
    aborter_ways();
    libstdcxx_ways();
#endif
    for (int i = 0; i < 20; ++i) aborts_once("abort again", [] { abort(); });
    pthread_t t;
    pthread_create(&t, nullptr, [](void*) -> void* {
        abort_ways();
        return nullptr;
    }, nullptr);
    pthread_join(t, nullptr);
    printf("abort test: %d failure(s), the handler ran %d times\n", failures, aborts);
    fflush(stdout);

    aborts = 0;
    aborting = gettid();
    const char* how = argc > 0 ? argv[argc - 1] : "";
    const auto is = [&](const char* name) { return !strcmp(how, name); };
    sa.sa_sigaction = is("again") ? on_abort_abort : is("old") ? on_abort_pass_on : is("send") ? on_abort_send_again
                    : is("wait") ? on_abort_wait : on_abort_return;
    sigaction(SIGABRT, is("none") ? &before_abort : &sa, nullptr);
    if (is("ignore")) signal(SIGABRT, SIG_IGN);
    pthread_mutex_lock(&held_by_abort);
    abort();
}
