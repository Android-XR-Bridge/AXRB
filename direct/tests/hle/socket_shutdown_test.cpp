// shutdown(2): which waiting threads it wakes, and what they and later calls
// get, for every kind of socket. Runs as an arm64 library in the runtime and,
// for the reference, on Linux itself:
//   g++ -std=c++20 -O2 -pthread socket_shutdown_test.cpp && ./a.out
// With AXRB_DIRECT_LINUX_SHUTDOWN=0, "host" tests the shutdown that the HLE
// runtime then has in common with the ART-based mode. "edge" needs an epoll
// that knows EPOLLET.

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<int> failures{0};
std::string kind;  // what is being tested
#define CHECK(condition)                                                             \
    do {                                                                             \
        if (!(condition)) {                                                          \
            ++failures;                                                              \
            printf("FAILED line %d (%s): %s\n", __LINE__, kind.c_str(), #condition); \
        }                                                                            \
    } while (0)
#define CHECK_IS(got, wanted)                                                                                        \
    do {                                                                                                             \
        const long g = (got), w = (wanted);                                                                          \
        if (g != w) {                                                                                                \
            ++failures;                                                                                              \
            printf("FAILED line %d (%s): %s is %ld (0x%lx) instead of %ld (0x%lx)\n", __LINE__, kind.c_str(), #got, g, g, w, w); \
        }                                                                                                            \
    } while (0)

constexpr int kLong = 5000, kShort = 40;  // ms: for what must come, and for what must not
constexpr long kWaiting = -9999;          // a call that has not returned

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}
void pause_ms(int ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

std::atomic<int> sigpipes{0};

// A result, or the negative errno.
long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }

sockaddr_in loopback(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    return a;
}
uint16_t bound(int s, uint16_t port = 0) {
    sockaddr_in a = loopback(port);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t n = sizeof a;
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &n);
    return ntohs(a.sin_port);
}
long connect_to(int s, uint16_t port) {
    const sockaddr_in a = loopback(port);
    return result(connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a));
}
int unix_listener(sockaddr_un& a, socklen_t& length) {
    static std::atomic<int> number{0};
    a = {};
    a.sun_family = AF_UNIX;
    const int n = snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "axrb-shutdown-%d-%d", getpid(), ++number);
    length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + static_cast<size_t>(n));
    const int s = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&a), length) == 0 && listen(s, 8) == 0);
    return s;
}

enum Kind { kTcp, kPair, kUnix, kUdp, kUdpConnected };
constexpr const char* kKinds[] = {"tcp", "socketpair", "unix socket", "udp", "connected udp"};
constexpr struct {
    int how;
    const char* name;
} kHows[] = {{SHUT_RD, "RD"}, {SHUT_WR, "WR"}, {SHUT_RDWR, "RDWR"}};
bool is_stream(Kind k) { return k < kUdp; }

// Two ends; the test shuts the first one down.
struct Ends {
    int own = -1, peer = -1;
    explicit Ends(Kind k) {
        if (k == kPair) {
            int fd[2];
            CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
            own = fd[0];
            peer = fd[1];
        } else if (k == kUnix) {
            sockaddr_un a;
            socklen_t n;
            const int l = unix_listener(a, n);
            own = socket(AF_UNIX, SOCK_STREAM, 0);
            CHECK(connect(own, reinterpret_cast<sockaddr*>(&a), n) == 0);
            peer = accept(l, nullptr, nullptr);
            close(l);
        } else if (k == kTcp) {
            const int l = socket(AF_INET, SOCK_STREAM, 0);
            const uint16_t port = bound(l);
            CHECK(listen(l, 8) == 0);
            own = socket(AF_INET, SOCK_STREAM, 0);
            CHECK_IS(connect_to(own, port), 0);
            peer = accept(l, nullptr, nullptr);
            close(l);
        } else {
            own = socket(AF_INET, SOCK_DGRAM, 0);
            peer = socket(AF_INET, SOCK_DGRAM, 0);
            const uint16_t port = bound(own), other = bound(peer);
            CHECK_IS(connect_to(peer, port), 0);
            if (k == kUdpConnected) CHECK_IS(connect_to(own, other), 0);
        }
    }
    ~Ends() {
        if (own >= 0) close(own);
        if (peer >= 0) close(peer);
    }
};

long receive(int fd, int flags = MSG_DONTWAIT) {
    char b[32];
    return result(recv(fd, b, sizeof b, flags));
}
// Data takes a moment to arrive.
bool arrives(int fd) {
    pollfd p{fd, POLLIN, 0};
    return poll(&p, 1, kLong) == 1;
}
int events(int fd) {
    pollfd p{fd, POLLIN | POLLOUT | POLLRDHUP, 0};
    poll(&p, 1, 0);
    return p.revents;
}

// A call on a thread of its own.
struct Call {
    std::atomic<long> value{kWaiting};
    std::thread thread;
    explicit Call(std::function<long()> body) : thread([this, body] { value = body(); }) {}
    ~Call() { thread.join(); }
    long within(int ms) {
        for (const double end = now_ms() + ms; value == kWaiting && now_ms() < end;) pause_ms(1);
        return value;
    }
};

// The calls that wait on a socket. `events` 0: poll for POLLHUP alone.
long wait_poll(int fd, short events) {
    pollfd p{fd, events, 0};
    const long n = result(poll(&p, 1, kLong));
    return n == 1 ? p.revents : n;
}
long wait_epoll(int fd, uint32_t events) {
    const int ep = epoll_create1(0);
    epoll_event e{};
    e.events = events;
    epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    const long n = result(epoll_wait(ep, &e, 1, kLong));
    close(ep);
    return n == 1 ? static_cast<long>(e.events) : n;
}
long wait_send(int fd) {
    static const std::vector<char> big(1 << 16);
    long r;
    while ((r = result(send(fd, big.data(), big.size(), MSG_NOSIGNAL))) > 0) {
    }
    return r;
}

// What a waiting `body` returns when its socket is shut down; `wanted`
// kWaiting: nothing, until the peer goes away.
void test_wake(Kind k, int how, const char* name, std::function<long(int)> body, long wanted) {
    const std::string before = kind;
    kind += std::string(", waiting ") + name;
    Ends s(k);
    {
        Call call([&] { return body(s.own); });
        CHECK_IS(call.within(kShort), kWaiting);
        CHECK_IS(result(shutdown(s.own, how)), k == kUdp ? -ENOTCONN : 0);
        CHECK_IS(call.within(wanted == kWaiting ? kShort : kLong), wanted);
        if (call.value == kWaiting) {
            shutdown(s.own, SHUT_RDWR);
            if (call.within(kLong) == kWaiting) {  // it must end somehow
                close(s.peer);
                s.peer = -1;
            }
        }
    }
    kind = before;
}

void test_waiting(Kind k, int how) {
    const bool rd = how != SHUT_WR, both = how == SHUT_RDWR;
    const long nothing = kWaiting;
    test_wake(k, how, "recv", [](int fd) { return receive(fd, 0); }, rd ? 0 : nothing);
    test_wake(k, how, "read", [](int fd) { char b[8]; return result(read(fd, b, 8)); }, rd ? 0 : nothing);
    test_wake(k, how, "poll", [](int fd) { return wait_poll(fd, POLLIN); }, both ? POLLIN | POLLHUP : rd ? POLLIN : nothing);
    test_wake(k, how, "poll for POLLRDHUP", [](int fd) { return wait_poll(fd, POLLRDHUP); },
              both ? POLLRDHUP | POLLHUP : rd ? POLLRDHUP : nothing);
    test_wake(k, how, "poll for POLLHUP", [](int fd) { return wait_poll(fd, 0); }, both ? POLLHUP : nothing);
    test_wake(k, how, "epoll", [](int fd) { return wait_epoll(fd, EPOLLIN | EPOLLRDHUP); },
              both ? EPOLLIN | EPOLLRDHUP | EPOLLHUP : rd ? EPOLLIN | EPOLLRDHUP : nothing);
    if (is_stream(k)) test_wake(k, how, "send", wait_send, how != SHUT_RD ? -EPIPE : nothing);
}

// Calls after the shutdown.
void test_after(Kind k, int how) {
    const bool rd = how != SHUT_WR, wr = how != SHUT_RD, both = rd && wr;
    const int wanted = POLLOUT | (rd ? POLLIN | POLLRDHUP : 0) | (both ? POLLHUP : 0);
    {
        Ends s(k);
        CHECK_IS(events(s.own), POLLOUT);
        CHECK_IS(result(shutdown(s.own, how)), k == kUdp ? -ENOTCONN : 0);
        CHECK_IS(events(s.own), wanted);
        // A datagram socket ends only the calls that wait.
        CHECK_IS(receive(s.own), rd && is_stream(k) ? 0 : -EAGAIN);
        if (rd) CHECK_IS(receive(s.own, 0), 0);
        if (k != kUdp) {
            const int signals = sigpipes;
            CHECK_IS(result(send(s.own, "abc", 3, MSG_NOSIGNAL)), wr ? -EPIPE : 3);
            CHECK_IS(sigpipes - signals, 0);
            CHECK_IS(result(send(s.own, "abc", 3, 0)), wr ? -EPIPE : 3);
            CHECK_IS(result(write(s.own, "abc", 3)), wr ? -EPIPE : 3);
            CHECK_IS(sigpipes - signals, wr && is_stream(k) ? 2 : 0);
        }
        // The peer: it reads the end, and it can send unless nobody receives.
        if (is_stream(k)) {
            if (wr) CHECK(arrives(s.peer) && receive(s.peer) == 0);
            if (k == kTcp && how == SHUT_RD) {  // Linux still takes what comes
                CHECK_IS(result(send(s.peer, "late", 4, MSG_NOSIGNAL)), 4);
                long got = 0;
                for (const double end = now_ms() + kLong; got == 0 && now_ms() < end; pause_ms(1)) got = receive(s.own);
                CHECK_IS(got, 4);
            }
            if (how == SHUT_WR) {
                CHECK_IS(result(send(s.peer, "late", 4, MSG_NOSIGNAL)), 4);
                CHECK(arrives(s.own) && receive(s.own) == 4);
            } else if (k != kTcp) {
                CHECK_IS(result(send(s.peer, "late", 4, MSG_NOSIGNAL)), -EPIPE);
                CHECK_IS(receive(s.own), 0);
            }
            // (POLLIN: the end, or what was sent above.)
            if (k != kTcp) CHECK_IS(events(s.peer), POLLOUT | POLLIN | (wr ? POLLRDHUP : 0) | (both ? POLLHUP : 0));
        }
    }
    {
        // What had arrived before is still read, and what was sent arrives.
        Ends s(k);
        CHECK_IS(result(send(s.peer, "hello", 5, 0)), 5);
        CHECK(arrives(s.own));
        if (k != kUdp) CHECK_IS(result(send(s.own, "answer", 6, 0)), 6);
        shutdown(s.own, how);
        CHECK_IS(events(s.own), wanted | POLLIN);
        CHECK_IS(receive(s.own), 5);
        CHECK_IS(receive(s.own), rd && is_stream(k) ? 0 : -EAGAIN);
        if (k != kUdp) CHECK(arrives(s.peer) && receive(s.peer) == 6);
    }
}

void test_listener() {
    const auto accept_one = [](int l) { return result(accept(l, nullptr, nullptr)); };
    for (const int how : {SHUT_RD, SHUT_RDWR}) {
        kind = how == SHUT_RD ? "listener, RD" : "listener, RDWR";
        for (int waits = 0; waits < 3; ++waits) {
            const int l = socket(AF_INET, SOCK_STREAM, 0);
            bound(l);
            CHECK(listen(l, 8) == 0);
            {
                Call call([&] { return waits == 0 ? accept_one(l) : waits == 1 ? wait_poll(l, POLLIN) : wait_epoll(l, EPOLLIN); });
                CHECK_IS(call.within(kShort), kWaiting);
                CHECK_IS(result(shutdown(l, how)), 0);
                CHECK_IS(call.within(kLong), waits == 0 ? -EINVAL : POLLHUP);
            }
            CHECK_IS(accept_one(l), -EINVAL);
            CHECK_IS(events(l), POLLOUT | POLLHUP);
            CHECK_IS(result(shutdown(l, how)), -ENOTCONN);
            close(l);
        }
    }
    kind = "listener, again";
    {
        // The port is named, so that it stays bound after the shutdown.
        int client = socket(AF_INET, SOCK_STREAM, 0);
        const uint16_t port = bound(client);
        close(client);
        const int l = socket(AF_INET, SOCK_STREAM, 0);
        bound(l, port);
        CHECK(listen(l, 8) == 0);
        client = socket(AF_INET, SOCK_STREAM, 0);
        CHECK_IS(connect_to(client, port), 0);
        CHECK_IS(result(shutdown(l, SHUT_WR)), 0);  // changes nothing
        CHECK(arrives(l));
        int accepted = accept(l, nullptr, nullptr);
        CHECK(accepted >= 0);
        // The client goes first: its side keeps the port busy, not the listener's.
        close(client);
        CHECK(arrives(accepted));
        close(accepted);
        CHECK_IS(result(shutdown(l, SHUT_RDWR)), 0);
        CHECK_IS(accept_one(l), -EINVAL);
        CHECK_IS(result(listen(l, 8)), 0);
        client = socket(AF_INET, SOCK_STREAM, 0);
        CHECK_IS(connect_to(client, port), 0);
        accepted = accept(l, nullptr, nullptr);
        CHECK(accepted >= 0);
        for (const int fd : {accepted, client, l}) close(fd);
    }
    kind = "unix listener";
    sockaddr_un a;
    socklen_t n;
    const int l = unix_listener(a, n);
    {
        Call call([&] { return accept_one(l); });
        CHECK_IS(call.within(kShort), kWaiting);
        CHECK_IS(result(shutdown(l, SHUT_RDWR)), 0);
        CHECK_IS(call.within(kLong), -EINVAL);
    }
    CHECK_IS(accept_one(l), -EINVAL);
    CHECK_IS(events(l), POLLIN | POLLHUP | POLLRDHUP);
    const int late = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK_IS(result(connect(late, reinterpret_cast<sockaddr*>(&a), n)), -ECONNREFUSED);
    close(late);
    close(l);
}

void test_errors() {
    for (const Kind k : {kTcp, kPair, kUdp}) {
        kind = std::string(kKinds[k]) + ", errors";
        Ends s(k);
        CHECK_IS(result(shutdown(s.own, 7)), -EINVAL);
        CHECK_IS(result(shutdown(s.own, -1)), -EINVAL);
        CHECK_IS(events(s.own), POLLOUT);
    }
    const int fresh = socket(AF_INET, SOCK_STREAM, 0);
    CHECK_IS(result(shutdown(fresh, SHUT_RDWR)), -ENOTCONN);
    close(fresh);
}

// SO_RCVTIMEO and SO_SNDTIMEO.
void test_timeouts(Kind k) {
    kind = std::string(kKinds[k]) + ", timeouts";
    Ends s(k);
    const timeval tv{0, 30000};
    CHECK(setsockopt(s.own, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) == 0 && setsockopt(s.own, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv) == 0);
    timeval back{};
    socklen_t n = sizeof back;
    CHECK(getsockopt(s.own, SOL_SOCKET, SO_RCVTIMEO, &back, &n) == 0 && n == sizeof back && back.tv_sec == 0 && back.tv_usec >= 20000 &&
          back.tv_usec <= 40000);
    for (const bool sending : {false, true}) {
        double start = 0;
        Call call([&] {
            start = now_ms();
            return sending ? wait_send(s.own) : receive(s.own, 0);
        });
        CHECK_IS(call.within(kLong), -EAGAIN);
        CHECK(now_ms() - start >= 15);
        if (call.value == kWaiting) shutdown(s.own, SHUT_RDWR), close(s.peer), s.peer = -1;
    }
    const timeval never{};
    setsockopt(s.own, SOL_SOCKET, SO_RCVTIMEO, &never, sizeof never);
    if (s.peer >= 0) {
        Call call([&] { return receive(s.own, 0); });
        CHECK_IS(call.within(100), kWaiting);
        CHECK_IS(result(send(s.peer, "late", 4, 0)), 4);
        CHECK_IS(call.within(kLong), 4);
    }
}

// The usual end of a network thread, by many at once.
void test_many() {
    kind = "many threads";
    std::vector<Ends*> ends;
    std::vector<Call*> calls;
    for (int i = 0; i < 100; ++i) {
        Ends* s = new Ends(static_cast<Kind>(i % 5));
        ends.push_back(s);
        calls.push_back(new Call([s] { return receive(s->own, 0); }));
    }
    pause_ms(kShort);
    for (Ends* s : ends) shutdown(s->own, SHUT_RDWR);
    for (Call* c : calls) {
        CHECK_IS(c->within(kLong), 0);
        if (c->value == kWaiting) _exit(1);
        delete c;
    }
    for (Ends* s : ends) delete s;
}

// A shutdown beside arriving data, and beside a close by the peer or of the
// descriptor itself: the reader sees the beginning of the data, then the end.
void test_races(Kind k, int rounds) {
    kind = std::string(kKinds[k]) + ", races";
    for (int i = 0; i < rounds && failures < 20; ++i) {
        Ends s(k);
        std::atomic<int> ready{0};
        const auto start = [&] {
            ++ready;
            while (ready < 3) {
            }
        };
        Call reader([&] {
            uint8_t b[64], next = 0;
            for (;;) {
                const long n = result(recv(s.own, b, sizeof b, 0));
                if (n <= 0) return n;
                for (long at = 0; at < n; ++at)
                    if (b[at] != next++) return -1000L;
            }
        });
        std::thread writer([&] {
            uint8_t b[200];
            for (int at = 0; at < 200; ++at) b[at] = static_cast<uint8_t>(at);
            start();
            for (int at = 0; at < 200; at += 40)
                if (send(s.peer, b + at, 40, MSG_NOSIGNAL) != 40) break;
            if (i % 3 == 0) shutdown(s.peer, SHUT_RDWR);
        });
        std::thread closer([&] {
            const int copy = dup(s.own);
            start();
            for (volatile int spin = 0; spin < (i % 50) * 200;) spin = spin + 1;
            shutdown(s.own, SHUT_RDWR);
            close(copy);
        });
        start();
        writer.join();
        closer.join();
        // Data that comes after the shutdown resets a TCP connection.
        const long end = reader.within(kLong);
        CHECK(end == 0 || (k == kTcp && end == -ECONNRESET));
        if (end == kWaiting) _exit(1);
    }
}

// An edge-triggered entry tells of the shutdown, and then keeps quiet.
void test_edge(Kind k) {
    for (const auto [how, name] : kHows) {
        kind = std::string(kKinds[k]) + ", " + name + ", edge";
        Ends s(k);
        const int ep = epoll_create1(0);
        epoll_event e{};
        e.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET;
        CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, s.own, &e) == 0);
        const auto next = [&](int ms) { return epoll_wait(ep, &e, 1, ms) == 1 ? static_cast<long>(e.events) : 0; };
        // It may tell of the same twice: Linux does so when TCP's peer confirms
        // the end, and the runtime when the two directions change one by one.
        const auto quiet = [&] {
            for (int more = 0; more < 3; ++more)
                if (!next(kShort)) return true;
            return false;
        };
        CHECK_IS(next(kLong), EPOLLOUT);
        CHECK(quiet());
        Call call([&] { return next(kLong); });
        CHECK_IS(call.within(kShort), kWaiting);
        shutdown(s.own, how);
        const long wanted = EPOLLOUT | (how != SHUT_WR ? EPOLLIN | EPOLLRDHUP : 0) | (how == SHUT_RDWR ? EPOLLHUP : 0);
        CHECK_IS(call.within(kLong), wanted);
        CHECK(quiet());
        close(ep);
    }
}

// The host's shutdown wakes nobody, and a socketpair remembers only what its
// peer did.
void test_host() {
    for (const Kind k : {kTcp, kPair}) {
        kind = std::string(kKinds[k]) + ", host";
        Ends s(k);
        Call call([&] { return receive(s.own, 0); });
        CHECK_IS(call.within(kShort), kWaiting);
        CHECK_IS(result(shutdown(s.own, SHUT_RD)), 0);
        CHECK_IS(call.within(kShort), kWaiting);
        CHECK_IS(receive(s.own), k == kTcp ? 0 : -EAGAIN);
        close(s.peer);
        s.peer = -1;
        CHECK_IS(call.within(kLong), 0);
    }
    kind = "tcp, host";
    Ends s(kTcp);
    CHECK_IS(result(shutdown(s.own, 7)), 0);
    CHECK_IS(result(send(s.own, "abc", 3, MSG_NOSIGNAL)), -EPIPE);
}

int run(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    struct sigaction action {};
    action.sa_handler = [](int) { ++sigpipes; };
    sigaction(SIGPIPE, &action, nullptr);
    sigset_t unblocked;  // an app starts with it blocked
    sigemptyset(&unblocked);
    sigaddset(&unblocked, SIGPIPE);
    pthread_sigmask(SIG_UNBLOCK, &unblocked, nullptr);
    const auto test = [&](const char* name, auto&& body, bool on_its_own = true) {
        bool wanted = argc < 2 && on_its_own;
        for (int i = 1; i < argc; ++i) wanted |= strcmp(argv[i], name) == 0;
        if (!wanted) return;
        kind = name;
        const double start = now_ms();
        body();
        printf("%s: %.1f s\n", name, (now_ms() - start) / 1000);
    };
    for (const Kind k : {kTcp, kPair, kUnix, kUdp, kUdpConnected})
        test(kKinds[k], [&] {
            for (const auto [how, name] : kHows) {
                kind = std::string(kKinds[k]) + ", " + name;
                test_after(k, how);
                test_waiting(k, how);
            }
        });
    test("listener", test_listener);
    test("errors", test_errors);
    test("timeouts", [] {
        for (const Kind k : {kTcp, kPair, kUnix}) test_timeouts(k);
    });
    test("many", test_many);
    test("races", [] {
        for (const Kind k : {kTcp, kPair, kUnix}) test_races(k, 300);
    });
    test("edge", [] {
        for (const Kind k : {kTcp, kPair, kUnix, kUdp, kUdpConnected}) test_edge(k);
    }, false);
    test("host", test_host, false);
    printf("socket shutdown test: %d failure(s)\n", failures.load());
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_socket_shutdown_test(int argc, char** argv, char**) { return run(argc, argv); }
#ifndef __ANDROID__
int main(int argc, char** argv) { return run(argc, argv); }
#endif
