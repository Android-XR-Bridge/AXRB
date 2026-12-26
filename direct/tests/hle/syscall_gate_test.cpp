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
// It also tests libc's own signal functions, which run inside translated code:
// a signal that one of them unblocks is handled before it returns, as on Linux.
// It also tests which calls go on after a signal's handler (SA_RESTART).

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/select.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <functional>
#include <initializer_list>
#include <type_traits>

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

// --- calls that a signal interrupts ---------------------------------------------------

// A thread makes `call`, which waits, and gets signals. If the call `goes_on`
// after a handler with SA_RESTART (signal(7), "Interruption of system calls and
// library functions by signal handlers"), it is still waiting after three of
// them, and `finish` then ends it. Otherwise, and always without SA_RESTART, it
// returns EINTR.
template <class Call, class Finish>
void interrupted(const char* what, bool goes_on, Call&& call, Finish&& finish) {
    for (const bool restart : {true, false}) {
        struct sigaction sa {}, old {};
        sa.sa_handler = on_usr1;
        sa.sa_flags = restart ? SA_RESTART : 0;
        sigaction(SIGUSR1, &sa, &old);
        usr1.store(0);
        struct Shared {
            std::remove_reference_t<Call>& call;
            std::atomic<bool> started{false}, done{false};
            bool result = false;
            int error = 0;
        } shared{call};
        pthread_t t;
        pthread_create(&t, nullptr, [](void* arg) -> void* {
            auto& s = *static_cast<Shared*>(arg);
            s.started.store(true);
            errno = 0;
            s.result = s.call();
            s.error = errno;
            s.done.store(true);
            return nullptr;
        }, &shared);
        while (!shared.started.load()) usleep(1000);
        const bool should_wait = restart && goes_on;
        // The first signals may come before the call waits.
        for (int i = 0; i < (should_wait ? 3 : 200) && !shared.done.load(); ++i) {
            usleep(10000);
            pthread_kill(t, SIGUSR1);
            for (int k = 0; k < 5000 && usr1.load() <= i && !shared.done.load(); ++k) usleep(1000);
        }
        usleep(10000);
        const bool waits = !shared.done.load();
        if (waits) finish();
        pthread_join(t, nullptr);
        if (waits != should_wait || (waits ? !shared.result || usr1.load() != 3 : shared.result || shared.error != EINTR)) {
            ++failures;
            printf("FAIL %s with%s SA_RESTART: %s after %d signals, then %s (errno %d)\n", what, restart ? "" : "out",
                   waits ? "still waited" : "returned", usr1.load(), shared.result ? "succeeded" : "failed", shared.error);
            fflush(stdout);
        }
        sigaction(SIGUSR1, &old, nullptr);
    }
}

#ifdef __aarch64__
// A system call of the program's own, without libc.
long raw_syscall(long nr, long a0, long a1, long a2, long a3) {
    register long x8 asm("x8") = nr;
    register long x0 asm("x0") = a0;
    register long x1 asm("x1") = a1;
    register long x2 asm("x2") = a2;
    register long x3 asm("x3") = a3;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
    if (x0 < 0 && x0 > -4096) return errno = static_cast<int>(-x0), -1;
    return x0;
}
#else
long raw_syscall(long nr, long a0, long a1, long a2, long a3) { return syscall(nr, a0, a1, a2, a3); }
#endif

// connect() to a port that opens after three signals. Windows tries a closed port
// again for two seconds (on 127.0.0.1 the runtime tells it not to), so it still
// waits then and gets through; Linux and macOS refuse at once.
void test_interrupted_connect(sockaddr_in address) {
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);
    address.sin_port = 0;
    socklen_t size = sizeof address;
    auto* to = reinterpret_cast<sockaddr*>(&address);
    const int late = socket(AF_INET, SOCK_STREAM, 0);
    if (bind(late, to, size) != 0) return void(close(late));  // macOS has 127.0.0.1 only
    CHECK(getsockname(late, to, &size) == 0);
    struct sigaction sa {}, old {};
    sa.sa_handler = on_usr1;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, &old);
    struct Shared {
        const sockaddr_in& address;
        std::atomic<bool> done{false};
        int error = 0;
    } shared{address};
    pthread_t t;
    pthread_create(&t, nullptr, [](void* arg) -> void* {
        auto& s = *static_cast<Shared*>(arg);
        const int client = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(client, reinterpret_cast<const sockaddr*>(&s.address), sizeof s.address) != 0) s.error = errno;
        else if (send(client, "", 1, 0) != 1) s.error = -1;
        s.done.store(true);
        close(client);
        return nullptr;
    }, &shared);
    for (int i = 0; i < 3; ++i) {
        usleep(20000);
        pthread_kill(t, SIGUSR1);
    }
    usleep(20000);
    const bool waits = !shared.done.load();
    CHECK(listen(late, 1) == 0);
    pthread_join(t, nullptr);
    if (shared.error != (waits ? 0 : ECONNREFUSED)) {
        ++failures;
        printf("FAIL connect with SA_RESTART: %s after three signals, then error %d\n", waits ? "still waited" : "returned", shared.error);
    }
    sigaction(SIGUSR1, &old, nullptr);
    close(late);
}

void test_interrupted_calls() {
    int fds[2], unix_pair[2];
    CHECK(pipe(fds) == 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, unix_pair) == 0);
    static char text[8];
    const auto hello = [](long n) { return n == 5 && !memcmp(text, "hello", 5); };
    const auto send_hello = [&] {
        memset(text, 0, sizeof text);
        CHECK(write(fds[1], "hello", 5) == 5);
    };
    const auto nothing = [] {};

    interrupted("read", true, [&] { return hello(read(fds[0], text, 5)); }, send_hello);
    interrupted("syscall(read)", true, [&] { return hello(sc(SYS_read, fds[0], text, 5)); }, send_hello);
    interrupted("svc read", true, [&] { return hello(raw_syscall(SYS_read, fds[0], reinterpret_cast<long>(text), 5, 0)); }, send_hello);
    iovec parts[2] = {{text, 2}, {text + 2, 3}};
    interrupted("readv", true, [&] { return hello(readv(fds[0], parts, 2)); }, send_hello);
    // Streams make the same calls.
    FILE* in = fdopen(fds[0], "r");
    FILE* out = fdopen(fds[1], "w");
    setvbuf(out, nullptr, _IONBF, 0);
    interrupted("fread", true, [&] { return clearerr(in), hello(static_cast<long>(fread(text, 1, 5, in))); }, send_hello);
    interrupted("fgets", true, [&] { return clearerr(in), fgets(text, 6, in) && hello(5); }, send_hello);
    const auto fill_pipe = [&] {
        fcntl(fds[1], F_SETFL, O_NONBLOCK);
        const char fill[4096] = {};
        while (write(fds[1], fill, sizeof fill) > 0) {}
        while (write(fds[1], fill, 1) > 0) {}
        fcntl(fds[1], F_SETFL, 0);
        errno = 0;
    };
    const auto empty_pipe = [&] {
        static char all[1 << 20];
        fcntl(fds[0], F_SETFL, O_NONBLOCK);
        while (read(fds[0], all, sizeof all) > 0) {}
        fcntl(fds[0], F_SETFL, 0);
    };
    interrupted("write", true, [&] { return fill_pipe(), write(fds[1], "hello", 5) == 5; }, empty_pipe);
    interrupted("fwrite", true, [&] { return fill_pipe(), clearerr(out), fwrite("hello", 1, 5, out) == 5; }, empty_pipe);
    fclose(in);
    fclose(out);

    const auto send_unix = [&] {
        memset(text, 0, sizeof text);
        CHECK(write(unix_pair[1], "hello", 5) == 5);
    };
    interrupted("recv from a socket pair", true, [&] { return hello(recv(unix_pair[0], text, 5, 0)); }, send_unix);
    close(unix_pair[0]);
    close(unix_pair[1]);

    const int event = eventfd(0, 0);
    interrupted("eventfd_read", true, [&] {
        eventfd_t value = 0;
        return eventfd_read(event, &value) == 0 && value == 7;
    }, [&] { CHECK(eventfd_write(event, 7) == 0); });
    close(event);

    // TCP on this computer.
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    CHECK(bind(listener, reinterpret_cast<sockaddr*>(&address), size) == 0 && listen(listener, 8) == 0);
    CHECK(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
    int client = -1, server = -1;
    const auto connect_client = [&] {
        client = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(connect(client, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    };
    const auto accepted = [&](int fd) {
        if (fd >= 0) server = fd;
        return fd >= 0;
    };
    interrupted("accept", true, [&] { return accepted(accept(listener, nullptr, nullptr)); }, connect_client);
    close(client);
    close(server);
    interrupted("accept4", true, [&] { return accepted(accept4(listener, nullptr, nullptr, SOCK_CLOEXEC)); }, connect_client);
    const auto send_tcp = [&] {
        memset(text, 0, sizeof text);
        CHECK(send(client, "hello", 5, 0) == 5);
    };
    interrupted("recv", true, [&] { return hello(recv(server, text, 5, 0)); }, send_tcp);
    interrupted("recvfrom", true, [&] { return hello(recvfrom(server, text, 5, 0, nullptr, nullptr)); }, send_tcp);
    interrupted("recvmsg", true, [&] {
        msghdr message{};
        message.msg_iov = parts;
        message.msg_iovlen = 2;
        return hello(recvmsg(server, &message, 0));
    }, send_tcp);
    const timeval limit{20, 0};
    CHECK(setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) == 0);
    interrupted("recv with SO_RCVTIMEO", false, [&] { return hello(recv(server, text, 5, 0)); }, send_tcp);
    interrupted("read with SO_RCVTIMEO", false, [&] { return hello(read(server, text, 5)); }, send_tcp);

    test_interrupted_connect(address);

    // Waits that never go on.
    pollfd wanted{server, POLLIN, 0};
    interrupted("poll", false, [&] { return poll(&wanted, 1, 20000) == 0; }, nothing);
    interrupted("ppoll without a timeout", false, [&] { return ppoll(&wanted, 1, nullptr, nullptr) == 1; }, send_tcp);
    interrupted("select", false, [&] {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(server, &set);
        timeval time{20, 0};
        return select(server + 1, &set, nullptr, nullptr, &time) == 0;
    }, nothing);
    const int epoll = epoll_create1(0);
    epoll_event ready{};
    interrupted("epoll_wait", false, [&] { return epoll_wait(epoll, &ready, 1, 20000) == 0; }, nothing);
    close(epoll);
    const timespec long_time{20, 0};
    interrupted("nanosleep", false, [&] { return nanosleep(&long_time, nullptr) == 0; }, nothing);
    close(listener);
    close(client);
    close(server);

    static std::atomic<uint32_t> word{0};
    const auto wake = [] {
        word.store(1);
        CHECK(wake_one(&word, FUTEX_WAKE_PRIVATE));
    };
    const auto waited = [](long r) {
        const bool woken = r == 0;
        word.store(0);
        return woken;
    };
    interrupted("syscall(FUTEX_WAIT)", true, [&] { return waited(futex(&word, FUTEX_WAIT_PRIVATE, 0)); }, wake);
    interrupted("svc FUTEX_WAIT", true, [&] {
        return waited(raw_syscall(SYS_futex, reinterpret_cast<long>(&word), FUTEX_WAIT_PRIVATE, 0, 0));
    }, wake);
    interrupted("FUTEX_WAIT with a timeout", false, [&] { return waited(futex(&word, FUTEX_WAIT_PRIVATE, 0, &long_time)); }, wake);
    static sem_t semaphore;
    sem_init(&semaphore, 0, 0);
    const auto post = [] { sem_post(&semaphore); };
    interrupted("sem_wait", true, [&] { return sem_wait(&semaphore) == 0; }, post);
    interrupted("sem_timedwait", false, [&] {
        timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 20;
        return sem_timedwait(&semaphore, &until) == 0;
    }, post);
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

// --- libc's signal functions ----------------------------------------------------------

sigset_t set_of(std::initializer_list<int> signals) {
    sigset_t set;
    sigemptyset(&set);
    for (int signal : signals) sigaddset(&set, signal);
    return set;
}
sigset_t current_mask() {
    sigset_t set;
    pthread_sigmask(SIG_SETMASK, nullptr, &set);
    return set;
}
// The masks as numbers: the signals this test uses.
unsigned mask_bits(const sigset_t& set) {
    unsigned bits = 0;
    for (int signal : {SIGUSR1, SIGUSR2, SIGPWR, SIGXCPU}) bits = bits << 1 | (sigismember(&set, signal) == 1);
    return bits;
}

std::atomic<int> handled{0};
unsigned mask_in_handler = 0;
void on_pending(int) {
    mask_in_handler = mask_bits(current_mask());
    handled.fetch_add(1);
}

// SIGUSR1 is blocked and pending when `call` unblocks it, for good or for the
// time it waits: it must have been handled once when the call returns, and the
// mask is then `after`. `in_handler` is the mask the handler runs under.
template <class Call>
void unblocks_pending(const char* what, const sigset_t& in_handler, const sigset_t& after, Call&& call) {
    const sigset_t blocked = set_of({SIGUSR1, SIGUSR2});
    long wrong_count = 0, wrong_handler_mask = 0, wrong_mask = 0;
    // More than once: which of the runtime's paths a call takes can change as
    // its caller's code is translated again.
    for (int i = 0; i < 50; ++i) {
        pthread_sigmask(SIG_SETMASK, &blocked, nullptr);
        handled.store(0);
        mask_in_handler = 0;
        pthread_kill(pthread_self(), SIGUSR1);
        if (handled.load() != 0) ++wrong_count;  // blocked: only pending
        call();
        if (handled.load() != 1) ++wrong_count;
        if (mask_in_handler != mask_bits(in_handler)) ++wrong_handler_mask;
        if (mask_bits(current_mask()) != mask_bits(after)) ++wrong_mask;
    }
    if (wrong_count || wrong_handler_mask || wrong_mask) {
        ++failures;
        printf("FAIL %s: of 50 calls, %ld returned before the handler had run (or it ran at another time), "
               "%ld ran it under another mask, %ld left another mask behind\n",
               what, wrong_count, wrong_handler_mask, wrong_mask);
        fflush(stdout);
    }
    const sigset_t none = set_of({});
    pthread_sigmask(SIG_SETMASK, &none, nullptr);
}

sigjmp_buf jump;
void on_usr2_jump(int) { siglongjmp(jump, 1); }

void test_unblocking_calls() {
    struct sigaction sa {}, old_usr1 {}, old_usr2 {};
    sa.sa_handler = on_pending;
    sigaction(SIGUSR1, &sa, &old_usr1);
    const sigset_t usr1 = set_of({SIGUSR1}), usr2 = set_of({SIGUSR2}), both = set_of({SIGUSR1, SIGUSR2});

    unblocks_pending("sigprocmask(SIG_UNBLOCK)", both, usr2, [&] { CHECK(sigprocmask(SIG_UNBLOCK, &usr1, nullptr) == 0); });
    unblocks_pending("sigprocmask(SIG_SETMASK)", both, usr2, [&] { CHECK(sigprocmask(SIG_SETMASK, &usr2, nullptr) == 0); });
    unblocks_pending("pthread_sigmask(SIG_UNBLOCK)", both, usr2, [&] { CHECK(pthread_sigmask(SIG_UNBLOCK, &usr1, nullptr) == 0); });
    unblocks_pending("pthread_sigmask(SIG_SETMASK)", both, usr2, [&] { CHECK(pthread_sigmask(SIG_SETMASK, &usr2, nullptr) == 0); });

    // The waits under a mask of their own. SIGUSR2 is not in it, so the handler
    // runs with only SIGUSR1 blocked; the caller's mask is back at the end.
    const sigset_t none = set_of({});
    const timespec long_time{20, 0};
    unblocks_pending("sigsuspend", usr1, both, [&] {
        errno = 0;
        CHECK(sigsuspend(&none) == -1 && errno == EINTR);
    });
    unblocks_pending("pause", usr1, both, [&] {
        // pause() waits under the caller's mask on glibc and under none on Android.
#ifdef __ANDROID__
        errno = 0;
        CHECK(pause() == -1 && errno == EINTR);
#else
        sigsuspend(&none);
#endif
    });
    unblocks_pending("ppoll", usr1, both, [&] {
        errno = 0;
        CHECK(ppoll(nullptr, 0, &long_time, &none) == -1 && errno == EINTR);
    });
    unblocks_pending("pselect", usr1, both, [&] {
        errno = 0;
        CHECK(pselect(0, nullptr, nullptr, nullptr, &long_time, &none) == -1 && errno == EINTR);
    });
    // The same with no time to wait.
    const timespec no_time{0, 0};
    unblocks_pending("ppoll without waiting", usr1, both, [&] {
        errno = 0;
        CHECK(ppoll(nullptr, 0, &no_time, &none) == -1 && errno == EINTR);
    });
    unblocks_pending("pselect without waiting", usr1, both, [&] {
        errno = 0;
        CHECK(pselect(0, nullptr, nullptr, nullptr, &no_time, &none) == -1 && errno == EINTR);
    });
    const int epoll = epoll_create1(0);
    epoll_event event{};
    unblocks_pending("epoll_pwait", usr1, both, [&] {
        errno = 0;
        CHECK(epoll_pwait(epoll, &event, 1, 20000, &none) == -1 && errno == EINTR);
    });
    close(epoll);

    // siglongjmp brings the mask of sigsetjmp back, which unblocks SIGUSR1
    // while SIGUSR2's handler is left behind.
    sa.sa_handler = on_usr2_jump;
    sa.sa_mask = usr1;
    sigaction(SIGUSR2, &sa, &old_usr2);
    int jumps = 0, early = 0;
    static int round;  // not a local: siglongjmp would leave it undefined
    for (round = 0; round < 50; ++round) {
        handled.store(0);
        if (sigsetjmp(jump, 1) == 0) {
            pthread_sigmask(SIG_SETMASK, &both, nullptr);
            pthread_kill(pthread_self(), SIGUSR1);
            raise(SIGUSR2);
            pthread_sigmask(SIG_SETMASK, &usr1, nullptr);  // the handler of SIGUSR2 jumps
            CHECK(!"the handler has run and left");
        } else {
            ++jumps;
            if (handled.load() != 1) ++early;
            if (mask_bits(current_mask()) != 0) ++early;
        }
    }
    CHECK(jumps == 50);
    CHECK(early == 0);
    pthread_sigmask(SIG_SETMASK, &none, nullptr);
    sigaction(SIGUSR2, &old_usr2, nullptr);

    // raise, pthread_kill and kill to a thread that does not block the signal.
    struct {
        const char* what;
        int (*send)();
    } const senders[] = {{"raise", [] { return raise(SIGUSR1); }},
                         {"pthread_kill", [] { return pthread_kill(pthread_self(), SIGUSR1); }},
                         {"kill", [] { return kill(getpid(), SIGUSR1); }}};
    for (const auto& s : senders) {
        int late = 0;
        for (int i = 0; i < 50; ++i) {
            handled.store(0);
            CHECK(s.send() == 0);
            if (handled.load() != 1) ++late;
        }
        if (late) {
            ++failures;
            printf("FAIL %s: returned %d of 50 times before the handler had run\n", s.what, late);
        }
    }
    sigaction(SIGUSR1, &old_usr1, nullptr);
}

// sigwait is never interrupted (bionic's signal.cpp: it waits again after
// EINTR), sigtimedwait and sigwaitinfo are.
struct SigwaitContext {
    std::atomic<int> tid{0};
    std::atomic<bool> done{false};
    int use = 0, result = -1, error = 0, signal = 0;
};
void* sigwait_thread(void* arg) {
    auto* c = static_cast<SigwaitContext*>(arg);
    const sigset_t usr2 = set_of({SIGUSR2});
    pthread_sigmask(SIG_BLOCK, &usr2, nullptr);
    c->tid.store(static_cast<int>(gettid()));
    errno = 0;
    if (c->use == 0) c->result = sigwait(&usr2, &c->signal);
    else c->result = sigwaitinfo(&usr2, nullptr);
    c->error = errno;
    c->done.store(true);
    return nullptr;
}
void test_sigwait() {
    struct sigaction sa {}, old {};
    sa.sa_handler = on_pending;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, &old);
    for (int use : {0, 1}) {
        SigwaitContext c;
        c.use = use;
        pthread_t t;
        pthread_create(&t, nullptr, sigwait_thread, &c);
        while (!c.tid.load()) usleep(1000);
        handled.store(0);
        // Handled signals first: every handler runs while the thread goes on waiting.
        for (int i = 1; i <= 5; ++i) {
            usleep(10000);
            if (c.done.load()) break;
            pthread_kill(t, SIGUSR1);
            for (int k = 0; k < 5000 && handled.load() < i; ++k) usleep(1000);
            if (handled.load() != i) break;
        }
        usleep(10000);
        if (use == 0) {
            CHECK(handled.load() == 5);
            CHECK(!c.done.load());
            pthread_kill(t, SIGUSR2);
        }
        pthread_join(t, nullptr);
        if (use == 0) CHECK(c.result == 0 && c.signal == SIGUSR2);
        else CHECK(c.result == -1 && c.error == EINTR && handled.load() == 1);
    }
    sigaction(SIGUSR1, &old, nullptr);
}

// Signals to the process. While every thread blocks one, it waits for the first
// thread that takes it in sigwaitinfo(), whichever that is and whenever it asks.
siginfo_t got_info;
std::atomic<int> got{0};
std::atomic<pthread_t> got_by{};
void on_info(int, siginfo_t* info, void*) {
    got_info = *info;
    got_by.store(pthread_self());
    got.fetch_add(1);
}
bool is_from_us(const siginfo_t& info, int code, int value) {
    return info.si_signo == SIGUSR2 && info.si_code == code && (code == SI_TIMER || (info.si_pid == getpid() && info.si_uid == getuid())) &&
           (code == SI_USER || info.si_value.sival_int == value);
}
struct WaitContext {
    std::atomic<bool> started{false};
    int result = 0;
    siginfo_t info{};
};
void* wait_for_usr2(void* arg) {
    auto* c = static_cast<WaitContext*>(arg);
    const sigset_t usr2 = set_of({SIGUSR2});
    const timespec limit{2, 0};
    c->started.store(true);
    c->result = sigtimedwait(&usr2, &c->info, &limit);
    return nullptr;
}
template <class Send>
void one_waits(const char* what, int code, int value, Send&& send) {
    for (const bool sent_before : {false, true}) {
        WaitContext c;
        pthread_t t;
        if (sent_before) {
            send();
            usleep(50000);
        }
        pthread_create(&t, nullptr, wait_for_usr2, &c);
        if (!sent_before) {
            while (!c.started.load()) usleep(1000);
            usleep(50000);
            send();
        }
        pthread_join(t, nullptr);
        if (c.result != SIGUSR2 || !is_from_us(c.info, code, value)) {
            ++failures;
            printf("FAIL %s, %s the wait: result %d, code %d, value %d\n", what, sent_before ? "before" : "during", c.result, c.info.si_code,
                   c.info.si_value.sival_int);
        }
        sigset_t pending;
        CHECK(sigpending(&pending) == 0 && !sigismember(&pending, SIGUSR2));
    }
}
void test_process_signals() {
    struct sigaction sa {}, old {};
    sa.sa_sigaction = on_info;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR2, &sa, &old);
    sigval value{};
    value.sival_int = 1234;
    CHECK(sigqueue(getpid(), SIGUSR2, value) == 0 && got.load() == 1 && is_from_us(got_info, SI_QUEUE, 1234));
    value.sival_int = 5678;
    CHECK(pthread_sigqueue(pthread_self(), SIGUSR2, value) == 0 && got.load() == 2 && is_from_us(got_info, SI_QUEUE, 5678));
    CHECK(kill(getpid(), SIGUSR2) == 0 && got.load() == 3 && is_from_us(got_info, SI_USER, 0));
    CHECK(sigqueue(getpid(), 0, value) == 0 && pthread_sigqueue(pthread_self(), 0, value) == 0 && kill(getpid(), 0) == 0 && got.load() == 3);
    CHECK(sigqueue(getpid(), 65, value) == -1 && errno == EINVAL);

    const sigset_t usr2 = set_of({SIGUSR2});
    pthread_sigmask(SIG_BLOCK, &usr2, nullptr);
    one_waits("kill", SI_USER, 0, [] { CHECK(kill(getpid(), SIGUSR2) == 0); });
    one_waits("sigqueue", SI_QUEUE, 5678, [&] { CHECK(sigqueue(getpid(), SIGUSR2, value) == 0); });
    timer_t timer;
    sigevent event{};
    event.sigev_notify = SIGEV_SIGNAL;
    event.sigev_signo = SIGUSR2;
    event.sigev_value.sival_int = 91;
    CHECK(timer_create(CLOCK_MONOTONIC, &event, &timer) == 0);
    one_waits("a timer", SI_TIMER, 91, [&] {
        const itimerspec soon{{0, 0}, {0, 1000000}};
        CHECK(timer_settime(timer, 0, &soon, nullptr) == 0);
    });
    timer_delete(timer);
    // Nobody waits: the first thread keeps it until it unblocks it.
    CHECK(kill(getpid(), SIGUSR2) == 0 && got.load() == 3);
    pthread_sigmask(SIG_UNBLOCK, &usr2, nullptr);
    CHECK(got.load() == 4);
    sigaction(SIGUSR2, &old, nullptr);
}

// A system call made without libc, as Go programs do.
long raw(long nr, long a = 0, long b = 0, long c = 0, long d = 0) {
#ifdef __aarch64__
    register long x8 asm("x8") = nr;
    register long x0 asm("x0") = a;
    register long x1 asm("x1") = b;
    register long x2 asm("x2") = c;
    register long x3 asm("x3") = d;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
    return x0;
#else
    const long r = syscall(nr, a, b, c, d);
    return r < 0 ? -errno : r;
#endif
}
long raw_sigprocmask(int how, uint64_t set) { return raw(SYS_rt_sigprocmask, how, reinterpret_cast<long>(&set), 0, 8); }
constexpr uint64_t kUsr2 = 1ull << (SIGUSR2 - 1);

// What lets a signal through that every thread blocks. The thread starts with
// SIGUSR2 blocked.
struct Unblock {
    const char* name;
    void (*let)();
};
int epoll_for_masks = -1;
const Unblock kUnblocks[] = {
    {"pthread_sigmask", [] {
        const sigset_t usr2 = set_of({SIGUSR2});
        pthread_sigmask(SIG_UNBLOCK, &usr2, nullptr);
    }},
    {"rt_sigprocmask without libc", [] { CHECK(raw_sigprocmask(SIG_UNBLOCK, kUsr2) == 0); }},
    {"sigsuspend", [] {
        const sigset_t none = set_of({});
        CHECK(sigsuspend(&none) == -1 && errno == EINTR);
    }},
    {"ppoll", [] {
        const sigset_t none = set_of({});
        const timespec limit{2, 0};
        CHECK(ppoll(nullptr, 0, &limit, &none) == -1 && errno == EINTR);
    }},
    {"pselect", [] {
        const sigset_t none = set_of({});
        const timespec limit{2, 0};
        CHECK(pselect(0, nullptr, nullptr, nullptr, &limit, &none) == -1 && errno == EINTR);
    }},
    {"epoll_pwait", [] {
        const sigset_t none = set_of({});
        epoll_event event;
        CHECK(epoll_pwait(epoll_for_masks, &event, 1, 2000, &none) == -1 && errno == EINTR);
    }},
    {"the end of a handler", [] {
        // The mask it goes back to lets SIGUSR2 through.
        struct sigaction sa {}, old {};
        sa.sa_sigaction = [](int, siginfo_t*, void* context) { sigdelset(&static_cast<ucontext_t*>(context)->uc_sigmask, SIGUSR2); };
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGUSR1, &sa, &old);
        pthread_kill(pthread_self(), SIGUSR1);
        sigaction(SIGUSR1, &old, nullptr);
    }},
    {"sigtimedwait", [] {
        const sigset_t usr2 = set_of({SIGUSR2});
        const timespec now{0, 0};
        siginfo_t info;
        CHECK(sigtimedwait(&usr2, &info, &now) == SIGUSR2);
        on_info(SIGUSR2, &info, nullptr);
    }},
    {"rt_sigtimedwait without libc", [] {
        const uint64_t usr2 = kUsr2;
        const timespec now{0, 0};
        siginfo_t info;
        CHECK(raw(SYS_rt_sigtimedwait, reinterpret_cast<long>(&usr2), reinterpret_cast<long>(&info), reinterpret_cast<long>(&now), 8) == SIGUSR2);
        on_info(SIGUSR2, &info, nullptr);
    }},
};
struct UnblockContext {
    const Unblock* way;
    sem_t started, go, stopped;
};
void* unblocks_later(void* arg) {
    auto* c = static_cast<UnblockContext*>(arg);
    sem_post(&c->started);
    while (sem_wait(&c->go)) {}
    sigset_t pending;
    CHECK(sigpending(&pending) == 0 && sigismember(&pending, SIGUSR2));  // the same for every thread
    c->way->let();
    sem_post(&c->stopped);
    return nullptr;
}
void test_blocked_by_all() {
    struct sigaction sa {}, old {};
    sa.sa_sigaction = on_info;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR2, &sa, &old);
    const sigset_t usr2 = set_of({SIGUSR2});
    pthread_sigmask(SIG_BLOCK, &usr2, nullptr);
    epoll_for_masks = epoll_create1(0);
    siginfo_t info{};
    info.si_code = SI_QUEUE;
    info.si_pid = getpid();
    info.si_uid = getuid();
    info.si_value.sival_int = 77;
    struct {
        const char* name;
        int code;
        std::function<long()> send;
    } const sends[] = {
        {"kill", SI_USER, [] { return kill(getpid(), SIGUSR2); }},
        {"sigqueue", SI_QUEUE, [&] { return sigqueue(getpid(), SIGUSR2, info.si_value); }},
        {"kill without libc", SI_USER, [] { return raw(SYS_kill, getpid(), SIGUSR2); }},
        {"rt_sigqueueinfo without libc", SI_QUEUE, [&] { return raw(SYS_rt_sigqueueinfo, getpid(), SIGUSR2, reinterpret_cast<long>(&info)); }},
    };
    for (const auto& s : sends)
        for (const Unblock& way : kUnblocks) {
            UnblockContext c{&way, {}, {}, {}};
            for (sem_t* sem : {&c.started, &c.go, &c.stopped}) sem_init(sem, 0, 0);
            pthread_t t;
            pthread_create(&t, nullptr, unblocks_later, &c);
            while (sem_wait(&c.started)) {}
            const int before = got.load();
            CHECK(s.send() == 0 && s.send() == 0 && got.load() == before);  // the second is one too many
            sigset_t pending;
            CHECK(sigpending(&pending) == 0 && sigismember(&pending, SIGUSR2));
            sem_post(&c.go);
            timespec limit;
            clock_gettime(CLOCK_REALTIME, &limit);
            limit.tv_sec += 3;
            int stopped;
            while ((stopped = sem_timedwait(&c.stopped, &limit)) && errno == EINTR) {}
            if (stopped) pthread_kill(t, SIGUSR2);  // sigsuspend waits without end
            if (got.load() != before + 1 || !pthread_equal(got_by.load(), t) || !is_from_us(got_info, s.code, 77)) {
                ++failures;
                printf("FAIL %s, then %s: handled %d times, code %d\n", s.name, way.name, got.load() - before, got_info.si_code);
            }
            pthread_join(t, nullptr);
            CHECK(sigpending(&pending) == 0 && !sigismember(&pending, SIGUSR2));
            const timespec now{0, 0};
            sigtimedwait(&usr2, nullptr, &now);  // what a failed check left
            for (sem_t* sem : {&c.started, &c.go, &c.stopped}) sem_destroy(sem);
        }
    // To one thread it stays with that thread.
    const int before = got.load();
    CHECK(raw(SYS_tgkill, getpid(), gettid(), SIGUSR2) == 0);
    pthread_t t;
    pthread_create(&t, nullptr, [](void*) -> void* {
        sigset_t pending;
        CHECK(sigpending(&pending) == 0 && !sigismember(&pending, SIGUSR2));
        raw_sigprocmask(SIG_UNBLOCK, kUsr2);
        return nullptr;
    }, nullptr);
    pthread_join(t, nullptr);
    CHECK(got.load() == before);
    CHECK(raw_sigprocmask(SIG_UNBLOCK, kUsr2) == 0 && got.load() == before + 1 && got_info.si_code == SI_TKILL);
    CHECK(raw(SYS_rt_tgsigqueueinfo, getpid(), gettid(), SIGUSR2, reinterpret_cast<long>(&info)) == 0 && got.load() == before + 2 && is_from_us(got_info, SI_QUEUE, 77));
    CHECK(raw(SYS_rt_sigqueueinfo, getpid(), SIGUSR2, reinterpret_cast<long>(&info)) == 0 && got.load() == before + 3 && is_from_us(got_info, SI_QUEUE, 77));
    CHECK(raw(SYS_kill, getpid(), 0) == 0 && raw(SYS_kill, getpid(), 65) == -EINVAL && got.load() == before + 3);
    CHECK(raw(SYS_rt_sigqueueinfo, getpid(), 0, reinterpret_cast<long>(&info)) == 0 && raw(SYS_rt_sigqueueinfo, getpid(), 65, reinterpret_cast<long>(&info)) == -EINVAL && got.load() == before + 3);
    close(epoll_for_masks);
    sigaction(SIGUSR2, &old, nullptr);
}

// Two threads wait and two signals come: one for each.
void test_two_wait() {
    const int signal = SIGRTMIN + 5;
    const sigset_t set = set_of({signal});
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    pthread_t threads[2];
    for (pthread_t& t : threads)
        pthread_create(&t, nullptr, [](void*) -> void* {
            const sigset_t set = set_of({SIGRTMIN + 5});
            const timespec limit{3, 0};
            siginfo_t info;
            return reinterpret_cast<void*>(static_cast<long>(sigtimedwait(&set, &info, &limit) > 0 ? info.si_value.sival_int : -1));
        }, nullptr);
    usleep(100000);
    for (int i = 1; i <= 2; ++i) CHECK(sigqueue(getpid(), signal, sigval{i}) == 0);
    void* results[2];
    for (int i = 0; i < 2; ++i) pthread_join(threads[i], &results[i]);
    const long a = reinterpret_cast<long>(results[0]), b = reinterpret_cast<long>(results[1]);
    if (a + b != 3 || a * b != 2) {
        ++failures;
        printf("FAIL two waits: signals %ld and %ld\n", a, b);
    }
    pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
}

// The way collectors of garbage stop the world (Boehm's, which Unity's IL2CPP
// has): a signal whose handler reports and then waits in sigsuspend for a second
// signal, everything else blocked. A thread that returns from sigsuspend before
// the second signal's handler ran keeps all signals blocked for ever, and the
// next collection waits for it in vain.
sem_t world_stopped;
std::atomic<int> collection{0}, stopped{0};
void on_stop(int) {
    const int mine = collection.load();
    sem_post(&world_stopped);
    sigset_t wait;
    sigfillset(&wait);
    sigdelset(&wait, SIGXCPU);
    do sigsuspend(&wait);
    while (stopped.load() && collection.load() == mine);
}
void on_go(int) {}
std::atomic<bool> quit{false};
void test_stop_the_world() {
    constexpr int kThreads = 12, kCollections = 300;
    struct sigaction sa {}, old_stop {}, old_go {};
    sigfillset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sa.sa_handler = on_stop;
    sigaction(SIGPWR, &sa, &old_stop);
    sa.sa_handler = on_go;
    sigaction(SIGXCPU, &sa, &old_go);
    sem_init(&world_stopped, 0, 0);
    pthread_t threads[kThreads];
    for (pthread_t& t : threads)
        pthread_create(&t, nullptr, [](void*) -> void* {
            while (!quit.load()) usleep(200);
            return nullptr;
        }, nullptr);
    usleep(100000);
    int done = 0, missing = 0;
    for (; done < kCollections && !missing; ++done) {
        collection.fetch_add(1);
        stopped.store(1);
        for (pthread_t t : threads) pthread_kill(t, SIGPWR);
        timespec limit;
        clock_gettime(CLOCK_REALTIME, &limit);
        limit.tv_sec += 10;
        for (int i = 0; i < kThreads; ++i) {
            int r;
            while ((r = sem_timedwait(&world_stopped, &limit)) == -1 && errno == EINTR) {}
            if (r) ++missing;
        }
        stopped.store(0);
        for (pthread_t t : threads) pthread_kill(t, SIGXCPU);
        usleep(200);
    }
    if (missing) {
        ++failures;
        printf("FAIL stop the world: %d of %d threads no longer take signals after %d collections\n", missing, kThreads, done);
        fflush(stdout);
    }
    quit.store(true);
    for (pthread_t t : threads) pthread_join(t, nullptr);
    sem_destroy(&world_stopped);
    sigaction(SIGPWR, &old_stop, nullptr);
    sigaction(SIGXCPU, &old_go, nullptr);
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_syscall_gate_test(int, char**, char**) {
    test_plain_calls();
    test_wake_without_waiters();
    test_wait_results();
    test_wake_wakes();
    test_ping_pong();
    test_interrupted_calls();
    test_signals();
    test_unblocking_calls();
    test_sigwait();
    test_process_signals();
    test_blocked_by_all();
    test_two_wait();
    test_stop_the_world();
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
