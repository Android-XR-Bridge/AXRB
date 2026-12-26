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
// It also tests which calls go on after a signal's handler (SA_RESTART).

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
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

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_syscall_gate_test(int, char**, char**) {
    test_plain_calls();
    test_wake_without_waiters();
    test_wait_results();
    test_wake_wakes();
    test_ping_pong();
    test_interrupted_calls();
    test_signals();
    printf("syscall gate test: %d failure(s), %ld syscall() calls\n", failures, calls.load());
    fflush(stdout);
    return failures;
}
