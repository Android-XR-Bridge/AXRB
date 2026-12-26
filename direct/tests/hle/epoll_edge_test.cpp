// Edge-triggered epoll: which changes of each kind of descriptor report an
// EPOLLET entry (once), and which do not. Runs as an arm64 library in the
// runtime and, for the reference, on Linux itself:
//   g++ -std=c++20 -O2 -pthread epoll_edge_test.cpp && ./a.out
// With AXRB_DIRECT_LINUX_EPOLL=0, "level ignored" tests the epoll that the HLE
// runtime then has in common with the ART-based mode.

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<int> failures{0};
const char* kind = "";  // what is being tested
#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            ++failures;                                                           \
            printf("FAILED line %d (%s): %s\n", __LINE__, kind, #condition);      \
        }                                                                         \
    } while (0)
#define CHECK_EVENTS(got, wanted)                                                              \
    do {                                                                                       \
        const uint32_t g = (got), w = (wanted);                                                \
        if (g != w) {                                                                          \
            ++failures;                                                                        \
            printf("FAILED line %d (%s): %s is %x instead of %x\n", __LINE__, kind, #got, g, w); \
        }                                                                                      \
    } while (0)

constexpr uint32_t kIn = EPOLLIN, kOut = EPOLLOUT, kEdge = EPOLLET;
constexpr int kLong = 5000, kShort = 40;  // ms: for what must come, and for what must not

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}
void pause_ms(int ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

int epoll() { return epoll_create1(EPOLL_CLOEXEC); }
int control(int ep, int op, int fd, uint32_t events) {
    epoll_event e{};
    e.events = events;
    e.data.fd = fd;
    return epoll_ctl(ep, op, fd, &e);
}
int add(int ep, int fd, uint32_t events) { return control(ep, EPOLL_CTL_ADD, fd, events); }
int modify(int ep, int fd, uint32_t events) { return control(ep, EPOLL_CTL_MOD, fd, events); }

// The next event of any descriptor (0: none in time), and nothing for a while.
uint32_t next(int ep, int ms = kLong, int* fd = nullptr) {
    epoll_event e{};
    if (epoll_wait(ep, &e, 1, ms) != 1) return 0;
    if (fd) *fd = e.data.fd;
    return e.events;
}
// Whether nothing comes. A busy computer may tell the runtime of what it has
// reported already a moment later: once more is allowed, but see run().
std::atomic<int> repeats{0};
bool quiet(int ep) {
    if (!next(ep, kShort)) return true;
#ifdef __ANDROID__
    ++repeats;
    return !next(ep, kShort);
#else
    return false;
#endif
}

void nonblocking(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }
sockaddr_in loopback(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    return a;
}
uint16_t bound(int s) {
    sockaddr_in a = loopback(0);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t n = sizeof a;
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &n);
    return ntohs(a.sin_port);
}
int listener(uint16_t& port) {
    const int s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    port = bound(s);
    CHECK(listen(s, 16) == 0);
    return s;
}
int connect_to(uint16_t port) {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    const sockaddr_in a = loopback(port);
    CHECK(connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0);
    return s;
}
int unix_listener(sockaddr_un& a, socklen_t& length) {
    static int number = 0;
    a = {};
    a.sun_family = AF_UNIX;
    const int n = snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "axrb-edge-%d-%d", getpid(), ++number);
    length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + static_cast<size_t>(n));
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&a), length) == 0);
    CHECK(listen(s, 16) == 0);
    return s;
}

enum Kind { kTcp, kPair, kUnix };
constexpr const char* kKinds[] = {"tcp", "socketpair", "unix socket"};

// Two connected, non-blocking ends at rest.
void connected(Kind k, int fd[2], int buffer = 0) {
    if (k == kPair) {
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
    } else if (k == kUnix) {
        sockaddr_un a;
        socklen_t n;
        const int l = unix_listener(a, n);
        fd[0] = socket(AF_UNIX, SOCK_STREAM, 0);
        CHECK(connect(fd[0], reinterpret_cast<sockaddr*>(&a), n) == 0);
        fd[1] = accept(l, nullptr, nullptr);
        close(l);
    } else {
        uint16_t port;
        const int l = listener(port);
        if (buffer) setsockopt(l, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof buffer);
        fd[0] = connect_to(port);
        pollfd p{l, POLLIN, 0};
        poll(&p, 1, kLong);
        fd[1] = accept(l, nullptr, nullptr);
        close(l);
        const int on = 1;
        for (int i = 0; i < 2; ++i) setsockopt(fd[i], IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    }
    CHECK(fd[1] >= 0);
    for (int i = 0; i < 2; ++i) {
        if (buffer) setsockopt(fd[i], SOL_SOCKET, SO_SNDBUF, &buffer, sizeof buffer);
        if (buffer) setsockopt(fd[i], SOL_SOCKET, SO_RCVBUF, &buffer, sizeof buffer);
        nonblocking(fd[i]);
    }
    if (k == kTcp) pause_ms(30);  // the host still reports the connection
}
void close_both(const int fd[2]) {
    close(fd[0]);
    close(fd[1]);
}

bool put(int fd, size_t n) {
    const std::vector<char> data(n, 'x');
    return write(fd, data.data(), n) == static_cast<ssize_t>(n);
}
size_t fill(int fd) {
    const std::vector<char> data(4096, 'x');
    size_t total = 0;
    for (ssize_t n; (n = write(fd, data.data(), data.size())) > 0;) total += static_cast<size_t>(n);
    CHECK(errno == EAGAIN);
    return total;
}
// Reads until EAGAIN (or, with `total`, until that much came).
size_t drain(int fd, size_t total = 0) {
    char data[4096];
    size_t got = 0;
    const double end = now_ms() + kLong;
    do {
        for (ssize_t n; (n = read(fd, data, sizeof data)) > 0;) got += static_cast<size_t>(n);
    } while (got < total && now_ms() < end);
    return got;
}
void reset(int fd) {
    const linger l{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    close(fd);
}

// ---------------------------------------------------------------------------

void test_reading(Kind k) {
    int fd[2];
    connected(k, fd);
    const int ep = epoll();
    CHECK(add(ep, fd[0], kIn | kOut | EPOLLRDHUP | kEdge) == 0);
    CHECK_EVENTS(next(ep), kOut);
    CHECK(quiet(ep));
    CHECK(put(fd[1], 100));
    CHECK_EVENTS(next(ep), kIn | kOut);
    CHECK(quiet(ep));
    // More on top of unread data is news, what a read or a look leaves is not.
    CHECK(put(fd[1], 50));
    CHECK_EVENTS(next(ep), kIn | kOut);
    char data[4096];
    CHECK(read(fd[0], data, 10) == 10);
    CHECK((next(ep, kShort) & kIn) == 0);
    if (k == kTcp) CHECK(recv(fd[0], data, 10, MSG_PEEK) == 10);  // the runtime's unix sockets cannot peek
    CHECK(quiet(ep));
    CHECK(put(fd[1], 7));
    CHECK_EVENTS(next(ep), kIn | kOut);
    CHECK(quiet(ep));
    // Modifying the entry, and adding it again, starts over.
    CHECK(modify(ep, fd[0], kIn | kEdge) == 0);
    CHECK_EVENTS(next(ep), kIn);
    CHECK(quiet(ep));
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, fd[0], nullptr) == 0);
    CHECK(quiet(ep));
    CHECK(add(ep, fd[0], kIn | kEdge) == 0);
    CHECK_EVENTS(next(ep), kIn);
    // A read that got less than it asked for: the next data is an edge, with
    // or without EAGAIN in between.
    CHECK(read(fd[0], data, sizeof data) == 147);
    CHECK(quiet(ep));
    CHECK(put(fd[1], 5));
    CHECK_EVENTS(next(ep), kIn);
    CHECK(drain(fd[0]) == 5);
    CHECK(quiet(ep));
    CHECK(put(fd[1], 5));
    CHECK_EVENTS(next(ep), kIn);
    // Many arrivals that nobody reads.
    for (int i = 0; i < 20; ++i) {
        CHECK(put(fd[1], 1));
        CHECK_EVENTS(next(ep), kIn);
    }
    CHECK(drain(fd[0]) == 25);
    CHECK(quiet(ep));
    close(ep);
    close_both(fd);
}

void test_writing(Kind k) {
    int fd[2];
    connected(k, fd, k == kTcp ? 8192 : 0);
    const int ep = epoll();
    CHECK(add(ep, fd[0], kIn | kOut | kEdge) == 0);
    CHECK_EVENTS(next(ep), kOut);
    for (int round = 0; round < 3; ++round) {
        size_t sent = fill(fd[0]);
        while (next(ep, kShort)) {}  // tcp: what the fill itself set free
        sent += fill(fd[0]);
        CHECK(drain(fd[1], sent) == sent);
        CHECK_EVENTS(next(ep), kOut);
    }
    while (next(ep, kShort)) {}
    CHECK(quiet(ep));
    // The same while another thread sleeps in epoll_wait.
    const size_t sent = fill(fd[0]);
    while (next(ep, kShort)) {}
    const size_t more = fill(fd[0]);
    uint32_t got = 0;
    std::thread sleeper([&] { got = next(ep); });
    pause_ms(20);
    CHECK(drain(fd[1], sent + more) == sent + more);
    sleeper.join();
    CHECK_EVENTS(got, kOut);
    while (next(ep, kShort)) {}
    // Writing is asked for only while the other thread sleeps already.
    CHECK(modify(ep, fd[0], kIn | kEdge) == 0);
    const size_t last = fill(fd[0]);
    CHECK(quiet(ep));
    const size_t rest = fill(fd[0]);
    got = 0;
    std::thread second([&] { got = next(ep); });
    pause_ms(20);
    CHECK(modify(ep, fd[0], kIn | kOut | kEdge) == 0);
    pause_ms(20);
    CHECK(drain(fd[1], last + rest) == last + rest);
    second.join();
    CHECK_EVENTS(got, kOut);
    close(ep);
    close_both(fd);
}

// The events of a peer that closed or shut down. The runtime on a Linux host
// leaves out a TCP peer's EPOLLRDHUP.
bool ended(Kind k, uint32_t events) {
    const uint32_t wanted = k == kTcp ? kIn : kIn | EPOLLRDHUP;
    return (events & wanted) == wanted;
}

void test_closing(Kind k) {
    for (int round = 0; round < 4; ++round) {
        int fd[2];
        connected(k, fd);
        const int ep = epoll();
        CHECK(add(ep, fd[0], kIn | kOut | EPOLLRDHUP | kEdge) == 0);
        CHECK_EVENTS(next(ep), kOut);
        char data[8];
        uint32_t got;
        if (round == 0) {  // half-closed, on top of unread data
            CHECK(put(fd[1], 3));
            CHECK_EVENTS(next(ep), kIn | kOut);
            shutdown(fd[1], SHUT_WR);
            got = next(ep);
            CHECK(ended(k, got));
            CHECK(quiet(ep));
            CHECK(read(fd[0], data, sizeof data) == 3);
            CHECK(read(fd[0], data, sizeof data) == 0);
            close(fd[1]);
        } else if (round == 1) {  // closed, at rest
            close(fd[1]);
            got = next(ep);
            CHECK(ended(k, got));
            CHECK(read(fd[0], data, sizeof data) == 0);
            CHECK(quiet(ep));
        } else if (round == 2) {  // reset, while we wait
            std::thread peer([&] {
                pause_ms(20);
                if (k == kTcp) reset(fd[1]);
                else close(fd[1]);
            });
            got = next(ep);
            peer.join();
            CHECK((got & kIn) && (got & EPOLLHUP));
            if (k == kTcp) CHECK((got & EPOLLERR) && read(fd[0], data, sizeof data) == -1 && errno == ECONNRESET);
            while (next(ep, kShort)) {}
            CHECK(quiet(ep));
        } else {  // closed under a full send
            fill(fd[0]);
            while (next(ep, kShort)) {}
            fill(fd[0]);
            if (k == kTcp) reset(fd[1]);
            else close(fd[1]);
            got = next(ep);
            CHECK(got & EPOLLHUP);
            CHECK(write(fd[0], data, 1) == -1 && (errno == EPIPE || errno == ECONNRESET));
        }
        close(ep);
        close(fd[0]);
    }
}

void test_entries(Kind k) {
    int fd[2];
    connected(k, fd);
    char data[64];
    // EPOLLONESHOT: once, then not before EPOLL_CTL_MOD, which looks again.
    const int once = epoll();
    CHECK(add(once, fd[0], kIn | kEdge | EPOLLONESHOT) == 0);
    CHECK(put(fd[1], 1));
    CHECK_EVENTS(next(once), kIn);
    CHECK(put(fd[1], 1));
    CHECK(quiet(once));
    CHECK(modify(once, fd[0], kIn | kEdge | EPOLLONESHOT) == 0);
    CHECK_EVENTS(next(once), kIn);
    CHECK(quiet(once));
    CHECK(drain(fd[0]) == 2);
    CHECK(modify(once, fd[0], kIn | kEdge | EPOLLONESHOT) == 0);
    CHECK(quiet(once));
    CHECK(put(fd[1], 1));
    CHECK_EVENTS(next(once), kIn);
    CHECK(drain(fd[0]) == 1);
    close(once);
    // Two edge-triggered sets and a level-triggered one on the same file.
    const int a = epoll(), b = epoll(), level = epoll();
    CHECK(add(a, fd[0], kIn | kEdge) == 0);
    CHECK(add(b, fd[0], kIn | kEdge) == 0);
    CHECK(add(level, fd[0], kIn) == 0);
    CHECK(quiet(a) && quiet(level));
    for (int round = 0; round < 3; ++round) {
        CHECK(put(fd[1], 1));
        CHECK_EVENTS(next(a), kIn);
        CHECK_EVENTS(next(b), kIn);
        CHECK(quiet(a) && quiet(b));
        for (int i = 0; i < 3; ++i) CHECK_EVENTS(next(level), kIn);
    }
    CHECK(read(fd[0], data, 2) == 2);
    CHECK_EVENTS(next(level), kIn);
    CHECK(quiet(a) && quiet(b));
    CHECK(read(fd[0], data, 2) == 1);
    CHECK(quiet(level));
    // The level-triggered entry becomes an edge-triggered one, and back.
    CHECK(put(fd[1], 1));
    CHECK_EVENTS(next(level), kIn);
    CHECK(modify(level, fd[0], kIn | kEdge) == 0);
    CHECK_EVENTS(next(level), kIn);
    CHECK(quiet(level));
    CHECK(modify(level, fd[0], kIn) == 0);
    for (int i = 0; i < 3; ++i) CHECK_EVENTS(next(level), kIn);
    // Two threads wait in one set: one of them gets the edge.
    CHECK(drain(fd[0]) == 1);
    while (next(a, kShort)) {}
    std::atomic<int> woken{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 2; ++i) threads.emplace_back([&] { if (next(a, 300) == kIn) ++woken; });
    pause_ms(50);
    CHECK(put(fd[1], 1));
    for (std::thread& t : threads) t.join();
    CHECK(woken == 1);
    close(a);
    close(b);
    close(level);
    close_both(fd);
    // More entries are due than there is room for: each has its turn, once.
    int x[2], y[2];
    connected(k, x);
    connected(k, y);
    const int ep = epoll();
    CHECK(add(ep, x[0], kIn | kEdge) == 0 && add(ep, y[0], kIn | kEdge) == 0);
    CHECK(put(x[1], 1) && put(y[1], 1));
    pause_ms(20);
    int first = -1, second = -1;
    CHECK_EVENTS(next(ep, kLong, &first), kIn);
    CHECK_EVENTS(next(ep, kLong, &second), kIn);
    CHECK(first != second);
    CHECK(quiet(ep));
    close(ep);
    close_both(x);
    close_both(y);
}

// Closing a descriptor while another thread sleeps in epoll_wait takes effect
// at once, and its number is free for the next one.
void test_close_beside_wait(Kind k) {
    int fd[2];
    connected(k, fd);
    const int ep = epoll(), end = eventfd(0, 0);
    CHECK(add(ep, fd[0], kIn | kEdge) == 0 && add(ep, end, kIn) == 0);
    std::vector<int> seen;
    std::thread sleeper([&] {
        for (;;) {
            int which = -1;
            if (!next(ep, 3 * kLong, &which)) break;
            seen.push_back(which);
            if (which == end) break;
        }
    });
    pause_ms(50);
    close(fd[0]);
    pollfd p{fd[1], POLLIN, 0};
    CHECK(poll(&p, 1, 2000) == 1);
    char data;
    CHECK(read(fd[1], &data, 1) == 0);
    close(fd[1]);
    int again[2];
    connected(k, again);
    const int old = fd[0], reused = again[0] == old ? 0 : 1;
    CHECK(add(ep, again[reused], kIn | kEdge) == 0);
    CHECK(put(again[1 - reused], 1));
    pause_ms(50);
    const uint64_t one = 1;
    CHECK(write(end, &one, 8) == 8);
    sleeper.join();
#ifdef __ANDROID__
    // Otherwise than on Linux the thread hears of the byte twice when it comes
    // just while the new entry is looked at; and the lower number comes first
    // when a busy computer lets the thread run only after both have happened.
    int other = -1;
    if (seen.size() == 1 && next(ep, 0, &other)) seen.insert(seen.begin(), other);
    if (seen.size() == 3 && seen[0] == seen[1]) seen.erase(seen.begin());
#endif
    CHECK(seen.size() == 2 && seen[0] == again[reused] && seen[1] == end);
    close_both(again);
    close(ep);
    close(end);
}

void test_udp() {
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0), peer = socket(AF_INET, SOCK_DGRAM, 0);
    const sockaddr_in to = loopback(bound(s));
    const auto send = [&](size_t n) {
        const char data[64] = {};
        CHECK(sendto(peer, data, n, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to) == static_cast<ssize_t>(n));
    };
    pause_ms(30);
    const int ep = epoll();
    CHECK(add(ep, s, kIn | kOut | kEdge) == 0);
    CHECK_EVENTS(next(ep), kOut);
    CHECK(quiet(ep));
    char data[64];
    for (int round = 0; round < 3; ++round) {
        send(20);
        CHECK_EVENTS(next(ep), kIn | kOut);
        send(0);
        CHECK_EVENTS(next(ep), kIn | kOut);
        CHECK(quiet(ep));
        CHECK(recv(s, data, sizeof data, 0) == 20);
        CHECK(recv(s, data, sizeof data, 0) == 0);
        CHECK(recv(s, data, sizeof data, 0) == -1 && errno == EAGAIN);
        CHECK((next(ep, kShort) & kIn) == 0);
    }
    close(ep);
    close(s);
    close(peer);
}

void test_pipe() {
    int fd[2];
    CHECK(pipe2(fd, O_NONBLOCK) == 0);
    const int in = epoll(), out = epoll();
    CHECK(add(in, fd[0], kIn | kEdge) == 0 && add(out, fd[1], kOut | kEdge) == 0);
    CHECK(quiet(in));
    CHECK_EVENTS(next(out), kOut);
    CHECK(quiet(out));
    char data[64];
    for (int i = 0; i < 3; ++i) {
        CHECK(put(fd[1], 10));
        CHECK_EVENTS(next(in), kIn);
    }
    CHECK(read(fd[0], data, 5) == 5);
    CHECK(quiet(in));
    CHECK(quiet(out));  // it was never full
    CHECK(drain(fd[0]) == 25);
    for (int round = 0; round < 3; ++round) {
        const size_t full = fill(fd[1]);
        CHECK_EVENTS(next(in), kIn);
        CHECK(quiet(in) && quiet(out));
        CHECK(drain(fd[0]) == full);
        CHECK_EVENTS(next(out), kOut);
        CHECK(quiet(in) && quiet(out));
    }
    close(fd[1]);
    CHECK_EVENTS(next(in), EPOLLHUP);
    CHECK(quiet(in));
    close(fd[0]);
    CHECK(pipe2(fd, O_NONBLOCK) == 0);
    CHECK(add(out, fd[1], kEdge) == 0);  // an error alone needs no event asked for
    CHECK(quiet(out));
    close(fd[0]);
    CHECK_EVENTS(next(out), EPOLLERR);
    CHECK(quiet(out));
    close(fd[1]);
    close(in);
    close(out);
}

void test_eventfd() {
    const int ep = epoll(), fd = eventfd(0, EFD_NONBLOCK);
    CHECK(add(ep, fd, kIn | kEdge) == 0);
    CHECK(quiet(ep));
    // A waker as in mio: written to, never read.
    for (uint64_t i = 1; i <= 3; ++i) {
        CHECK(write(fd, &i, 8) == 8);
        CHECK_EVENTS(next(ep), kIn);
        CHECK(quiet(ep));
    }
    // As in Boost.Asio: never written to again, but modified.
    for (int i = 0; i < 3; ++i) {
        CHECK(modify(ep, fd, kIn | EPOLLERR | kEdge) == 0);
        CHECK_EVENTS(next(ep), kIn);
        CHECK(quiet(ep));
    }
    uint32_t got = 0;
    std::thread sleeper([&] { got = next(ep); });
    pause_ms(20);
    CHECK(modify(ep, fd, kIn | EPOLLERR | kEdge) == 0);
    sleeper.join();
    CHECK_EVENTS(got, kIn);
    uint64_t value;
    CHECK(read(fd, &value, 8) == 8 && value == 6);
    CHECK(quiet(ep));
    close(fd);
    // A semaphore that is still up after a read.
    const int up = eventfd(3, EFD_NONBLOCK | EFD_SEMAPHORE);
    CHECK(add(ep, up, kIn | kEdge) == 0);
    CHECK_EVENTS(next(ep), kIn);
    CHECK(read(up, &value, 8) == 8 && value == 1);
    CHECK(quiet(ep));
    // Full, then read: writable again.
    const int full = eventfd(0, EFD_NONBLOCK);
    value = ~0ull - 1;
    CHECK(write(full, &value, 8) == 8);
    const int out = epoll();
    CHECK(add(out, full, kIn | kEdge) == 0);
    CHECK_EVENTS(next(out), kIn);
    CHECK(read(full, &value, 8) == 8);
    CHECK(quiet(out));
    close(up);
    close(full);
    close(out);
    close(ep);
}

void test_timer() {
    const int ep = epoll(), fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    const auto set = [&](long first_ms, long interval_ms) {
        const itimerspec t{{0, interval_ms * 1000000}, {0, first_ms * 1000000}};
        CHECK(timerfd_settime(fd, 0, &t, nullptr) == 0);
    };
    uint64_t count = 0;
    CHECK(add(ep, fd, kIn | kEdge) == 0);
    CHECK(quiet(ep));
    set(20, 0);
    CHECK_EVENTS(next(ep), kIn);
    CHECK(quiet(ep));
    set(20, 0);  // again, without a read
    CHECK_EVENTS(next(ep), kIn);
    CHECK(read(fd, &count, 8) == 8 && count == 1);
    CHECK(quiet(ep));
    // An interval: nothing more until it is read, then each expiry.
    set(10, 10);
    CHECK_EVENTS(next(ep), kIn);
    CHECK(quiet(ep));
    for (int i = 0; i < 5; ++i) {
        CHECK(read(fd, &count, 8) == 8 && count >= 1);
        CHECK_EVENTS(next(ep), kIn);
    }
    CHECK(quiet(ep));
    set(0, 0);
    CHECK(quiet(ep));
    // Set by another thread during the wait.
    uint32_t got = 0;
    std::thread sleeper([&] { got = next(ep); });
    pause_ms(20);
    set(10, 0);
    sleeper.join();
    CHECK_EVENTS(got, kIn);
    close(fd);
    close(ep);
}

void test_nested() {
    for (const uint32_t inner_edge : {uint32_t{0}, kEdge}) {
        const int outer = epoll(), inner = epoll(), fd = eventfd(0, EFD_NONBLOCK), later = eventfd(0, EFD_NONBLOCK);
        CHECK(add(inner, fd, kIn | inner_edge) == 0);
        CHECK(add(outer, inner, kIn | kEdge) == 0);
        CHECK(quiet(outer));
        uint64_t one = 1;
        for (int i = 0; i < 3; ++i) {
            CHECK(write(fd, &one, 8) == 8);
            CHECK_EVENTS(next(outer), kIn);
            CHECK(quiet(outer));
        }
        CHECK_EVENTS(next(inner), kIn);
        pollfd p{inner, POLLIN, 0};
        CHECK(poll(&p, 1, 0) == (inner_edge ? 0 : 1));  // its edge was taken
        uint64_t value;
        CHECK(read(fd, &value, 8) == 8);
        CHECK(quiet(inner));
        // While the outer one is waited for: an event of the inner one's
        // descriptor, and of one that is added to it meanwhile.
        uint32_t got = 0;
        std::thread sleeper([&] { got = next(outer); });
        pause_ms(20);
        CHECK(write(fd, &one, 8) == 8);
        sleeper.join();
        CHECK_EVENTS(got, kIn);
        CHECK(read(fd, &value, 8) == 8);
        while (next(outer, kShort)) {}
        got = 0;
        std::thread second([&] { got = next(outer); });
        pause_ms(20);
        CHECK(add(inner, later, kIn | inner_edge) == 0);
        pause_ms(20);
        CHECK(write(later, &one, 8) == 8);
        second.join();
        CHECK_EVENTS(got, kIn);
        close(outer);
        close(inner);
        close(fd);
        close(later);
    }
}

void test_listener(bool inet) {
    sockaddr_un a{};
    socklen_t length = 0;
    uint16_t port = 0;
    const int ep = epoll();
    int l;
    if (inet) {  // registered before it listens, as in Boost.Asio
        l = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        CHECK(add(ep, l, kIn | kEdge) == 0);
        CHECK_EVENTS(next(ep), EPOLLHUP);
        port = bound(l);
        CHECK(listen(l, 16) == 0);
    } else {
        l = unix_listener(a, length);
        CHECK(add(ep, l, kIn | kEdge) == 0);
    }
    CHECK(quiet(ep));
    std::vector<int> fds;
    const auto connect_one = [&] {
        if (inet) {
            fds.push_back(connect_to(port));
        } else {
            fds.push_back(socket(AF_UNIX, SOCK_STREAM, 0));
            CHECK(connect(fds.back(), reinterpret_cast<sockaddr*>(&a), length) == 0);
        }
    };
    for (int round = 0; round < 3; ++round) {
        connect_one();
        CHECK_EVENTS(next(ep), kIn);
        CHECK(quiet(ep));
        connect_one();  // on top of one that waits
        CHECK_EVENTS(next(ep), kIn);
        for (int i = 0; i < 2; ++i) {
            fds.push_back(accept(l, nullptr, nullptr));
            CHECK(fds.back() >= 0);
        }
        CHECK(accept(l, nullptr, nullptr) == -1 && errno == EAGAIN);
        CHECK(quiet(ep));
    }
    for (int fd : fds) close(fd);
    close(l);
    close(ep);
}

// A socket that connects after it was registered, or fails to.
void test_connecting() {
    uint16_t port;
    const int l = listener(port), ep = epoll();
    int s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(add(ep, s, kIn | kOut | kEdge) == 0);
    CHECK_EVENTS(next(ep), kOut | EPOLLHUP);
    CHECK(quiet(ep));
    sockaddr_in to = loopback(port);
    CHECK(connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0 || errno == EINPROGRESS);
    CHECK_EVENTS(next(ep), kOut);
    while (next(ep, kShort)) {}
    int peer = accept(l, nullptr, nullptr);
    CHECK(peer >= 0 && put(peer, 1));
    CHECK_EVENTS(next(ep), kIn | kOut);
    close(peer);
    close(s);
    close(l);  // nobody listens any more
    s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) == -1 && (errno == EINPROGRESS || errno == ECONNREFUSED));
    CHECK(add(ep, s, kIn | kOut | kEdge) == 0);
    const uint32_t got = next(ep);
    CHECK((got & (EPOLLERR | EPOLLHUP)) == (EPOLLERR | EPOLLHUP));
    CHECK(quiet(ep));
    close(s);
    // A unix socket that is registered, and waited for, before it connects.
    sockaddr_un a;
    socklen_t length;
    const int ul = unix_listener(a, length);
    s = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(add(ep, s, kIn | kEdge) == 0);
    while (next(ep, kShort)) {}
    uint32_t woken = 0;
    std::thread sleeper([&] { woken = next(ep); });
    pause_ms(20);
    CHECK(connect(s, reinterpret_cast<sockaddr*>(&a), length) == 0);
    peer = accept(ul, nullptr, nullptr);
    CHECK(peer >= 0 && put(peer, 1));
    sleeper.join();
    CHECK_EVENTS(woken, kIn);
    close(peer);
    close(s);
    close(ul);
    close(ep);
}

// A thread that sleeps in epoll_wait does not keep a file open that another one
// closes: the other end hears of it at once, not when the wait ends.
enum How { kClosed, kRemoved, kCopied };
template <typename Gone>
void close_beside_level_wait(int fd, uint32_t events, How how, Gone&& gone) {
    const int ep = epoll(), end = eventfd(0, 0);
    CHECK(add(ep, fd, events) == 0 && add(ep, end, kIn) == 0);
    int which = -1;
    std::thread sleeper([&] { CHECK_EVENTS(next(ep, 3 * kLong, &which), kIn); });
    pause_ms(50);
    const int copy = how == kCopied ? dup(fd) : -1;
    if (how == kRemoved) CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, fd, nullptr) == 0);
    close(fd);
    if (how == kCopied) {
        CHECK(!gone(kShort));
        close(copy);
    }
    CHECK(gone(2000));
    CHECK(eventfd_write(end, 1) == 0);
    sleeper.join();
    CHECK(which == end);
    close(ep);
    close(end);
}

void test_close_beside_level_wait() {
    const auto has = [](int fd, short events, int ms) {
        pollfd p{fd, events, 0};
        return poll(&p, 1, ms) == 1;
    };
    for (const How how : {kClosed, kRemoved, kCopied}) {
        char data;
        for (const Kind k : {kTcp, kPair, kUnix}) {
            int fd[2];
            connected(k, fd);
            close_beside_level_wait(fd[0], kIn, how, [&](int ms) { return has(fd[1], POLLIN, ms) && read(fd[1], &data, 1) == 0; });
            close(fd[1]);
        }
        int p[2];
        CHECK(pipe(p) == 0);
        close_beside_level_wait(p[0], kIn, how, [&](int ms) { return has(p[1], 0, ms) && write(p[1], "x", 1) < 0 && errno == EPIPE; });
        close(p[1]);
        CHECK(pipe(p) == 0);
        close_beside_level_wait(p[1], 0, how, [&](int ms) { return has(p[0], POLLIN, ms) && read(p[0], &data, 1) == 0; });
        close(p[0]);
        // The port of a listening socket is free again.
        uint16_t port;
        close_beside_level_wait(listener(port), kIn, how, [&](int ms) {
            const sockaddr_in a = loopback(port);
            const double give_up = now_ms() + ms;
            for (;; pause_ms(5)) {
                const int s = socket(AF_INET, SOCK_STREAM, 0);
                const bool bound = bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
                close(s);
                if (bound || now_ms() > give_up) return bound;
            }
        });
    }
}

// Entries without EPOLLET, or with `ignored`, where that changes nothing:
// what is ready is reported at every call.
void test_level(Kind k, uint32_t ignored) {
    int fd[2];
    connected(k, fd);
    const int ep = epoll();
    const auto every_time = [&](uint32_t events) {
        for (int i = 0; i < 3; ++i) CHECK_EVENTS(next(ep), events);
    };
    CHECK(add(ep, fd[0], kIn | ignored) == 0);
    CHECK(quiet(ep));
    CHECK(put(fd[1], 100));
    every_time(kIn);
    char data[64];
    CHECK(read(fd[0], data, 10) == 10);
    every_time(kIn);
    CHECK(drain(fd[0]) == 90);
    CHECK(quiet(ep));
    CHECK(modify(ep, fd[0], kIn | kOut | ignored) == 0);
    every_time(kOut);
    CHECK(put(fd[1], 1));
    CHECK(drain(fd[0], 1) == 1);
    every_time(kOut);
    // Once, until it is modified.
    CHECK(modify(ep, fd[0], kOut | EPOLLONESHOT | ignored) == 0);
    CHECK_EVENTS(next(ep), kOut);
    CHECK(quiet(ep));
    CHECK(modify(ep, fd[0], kIn | EPOLLRDHUP | ignored) == 0);
    CHECK(quiet(ep));
    // Added while another thread waits; more is ready than there is room for.
    const int more = eventfd(0, EFD_NONBLOCK);
    std::thread adder([&] {
        pause_ms(20);
        CHECK(eventfd_write(more, 1) == 0 && add(ep, more, kIn | ignored) == 0);
    });
    every_time(kIn);
    adder.join();
    CHECK(put(fd[1], 1));
    epoll_event both[2];
    while (epoll_wait(ep, both, 2, kLong) == 1) {}
    for (int i = 0; i < 3; ++i) {
        CHECK_EVENTS(next(ep), kIn);
        CHECK(epoll_wait(ep, both, 2, kLong) == 2);
    }
    close(more);
    CHECK(drain(fd[0], 1) == 1);
    CHECK(quiet(ep));
    close(fd[1]);
    CHECK(ended(k, next(ep)));
    CHECK(read(fd[0], data, 1) == 0);
    CHECK(ended(k, next(ep)));
    close(fd[0]);
    close(ep);
}

// ---------------------------------------------------------------------------
// Two event loops that send each other messages of random sizes, with small
// buffers, written the usual way: read and write until EAGAIN (or a short
// count, as tokio does), then wait for the next edge.

struct Random {
    uint64_t state;
    uint32_t operator()(uint32_t limit) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(state >> 33) % limit;
    }
};

struct End {
    int fd = -1;
    Random sizes, contents;
    int to_send, to_receive;
    std::vector<uint8_t> out, in;
    size_t out_at = 0;
    long wakes = 0;

    bool send_some(bool short_counts) {
        for (;;) {
            if (out_at == out.size()) {
                if (!to_send) return true;
                --to_send;
                const uint32_t n = sizes(20) ? 1 + sizes(300) : 1 + sizes(20000);
                out.resize(4 + n);
                memcpy(out.data(), &n, 4);
                for (uint32_t i = 0; i < n; ++i) out[4 + i] = static_cast<uint8_t>(n * 31 + i);
                out_at = 0;
            }
            const ssize_t n = write(fd, out.data() + out_at, out.size() - out_at);
            if (n < 0) return errno == EAGAIN;
            const bool all = static_cast<size_t>(n) == out.size() - out_at;
            out_at += static_cast<size_t>(n);
            if (!all && short_counts) return true;
        }
    }
    bool receive_some(bool short_counts) {
        uint8_t data[7000];
        for (;;) {
            const size_t room = 1 + contents(sizeof data);
            const ssize_t n = read(fd, data, room);
            if (n < 0) return errno == EAGAIN;
            if (n == 0) return false;
            in.insert(in.end(), data, data + n);
            size_t at = 0;
            for (uint32_t size; in.size() - at >= 4; at += 4 + size) {
                memcpy(&size, in.data() + at, 4);
                if (in.size() - at < 4 + size) break;
                for (uint32_t i = 0; i < size; ++i)
                    if (in[at + 4 + i] != static_cast<uint8_t>(size * 31 + i)) return false;
                --to_receive;
            }
            in.erase(in.begin(), in.begin() + static_cast<ptrdiff_t>(at));
            if (short_counts && static_cast<size_t>(n) < room) return true;
        }
    }
};

void exchange(Kind k, bool short_counts, int messages) {
    int fd[2];
    connected(k, fd, k == kTcp ? 16384 : 0);
    std::atomic<bool> stalled{false};
    long wakes = 0;
    const double start = now_ms();
    std::vector<std::thread> threads;
    std::atomic<long> total_wakes{0};
    for (int i = 0; i < 2; ++i)
        threads.emplace_back([&, i] {
            End end;
            end.fd = fd[i];
            end.sizes.state = 17 + static_cast<uint64_t>(i);
            end.contents.state = 99 + static_cast<uint64_t>(i);
            end.to_send = end.to_receive = messages;
            const int ep = epoll();
            add(ep, end.fd, kIn | kOut | EPOLLRDHUP | kEdge);
            while (end.to_send || end.out_at != end.out.size() || end.to_receive) {
                const uint32_t events = next(ep, 20000);
                ++end.wakes;
                if (!events) stalled = true;
                if (!events || ((events & kIn) && !end.receive_some(short_counts) && end.to_receive) ||
                    ((events & kOut) && !end.send_some(short_counts))) {
                    printf("FAILED %s loop %d (%s): events %x, %d to send, %d to receive, errno %d\n", kKinds[k], i,
                           short_counts ? "short counts" : "until EAGAIN", events, end.to_send, end.to_receive, errno);
                    ++failures;
                    break;
                }
            }
            total_wakes += end.wakes;
            close(ep);
        });
    for (std::thread& t : threads) t.join();
    wakes = total_wakes;
    printf("%s, %s: 2 x %d messages in %.0f ms, %ld wakes%s\n", kKinds[k], short_counts ? "short counts" : "until EAGAIN", messages,
           now_ms() - start, wakes, stalled ? ", STALLED" : "");
    close_both(fd);
}

// All tests that Linux passes, or those whose names are given behind the
// program's.
int run(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    const auto test = [&](const char* name, auto&& body, bool linux_passes = true) {
        bool wanted = argc < 2 && linux_passes;
        for (int i = 1; i < argc; ++i) wanted |= strcmp(argv[i], name) == 0;
        if (!wanted) return;
        kind = name;
        const double start = now_ms();
        body();
        printf("%s: %.1f s\n", name, (now_ms() - start) / 1000);
    };
    for (const Kind k : {kTcp, kPair, kUnix})
        test(kKinds[k], [&] {
            test_reading(k);
            test_writing(k);
            test_closing(k);
            test_entries(k);
            test_close_beside_wait(k);
        });
    test("udp", test_udp);
    test("pipe", test_pipe);
    test("eventfd", test_eventfd);
    test("timerfd", test_timer);
    test("nested", test_nested);
    test("listener", [] {
        test_listener(true);
        test_listener(false);
    });
    test("connecting", test_connecting);
    test("level", [] {
        for (const Kind k : {kTcp, kPair, kUnix}) test_level(k, 0);
    });
    test("level, close beside wait", test_close_beside_level_wait);
    test("ignored", [] {
        for (const Kind k : {kTcp, kPair, kUnix}) test_level(k, kEdge);
        exchange(kTcp, false, 10000);
    }, false);
    test("exchange", [] {
        std::vector<std::thread> pairs;
        for (const Kind k : {kTcp, kPair})
            for (const bool short_counts : {false, true}) pairs.emplace_back(exchange, k, short_counts, 50000);
        for (std::thread& t : pairs) t.join();
    });
    if (repeats) printf("%d repeats\n", repeats.load());
    CHECK(repeats <= 3);
    printf("epoll edge test: %d failure(s)\n", failures.load());
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_epoll_edge_test(int argc, char** argv, char**) { return run(argc, argv); }
#ifndef __ANDROID__
int main(int argc, char** argv) { return run(argc, argv); }
#endif
