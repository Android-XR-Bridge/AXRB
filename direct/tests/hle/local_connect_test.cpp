// connect(2) to the same PC as an app sees it: generated combinations of
// addresses, listeners (open, closed, with a full queue), options and of what
// happens while the client waits. Runs as an arm64 library in the runtime and,
// for the reference, on Linux itself:
//   g++ -std=c++20 -O2 -pthread local_connect_test.cpp && ./a.out
// Arguments: --seed=N, --cases=N, --only=N (one case), --crowd=N (clients at
// once; Linux takes up to a minute for 200), --print, --limit (how long a
// client waits at a full queue: two minutes).

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<int> failures{0};
bool print_all = false;
#ifdef __ANDROID__
constexpr bool kRuntime = true;
#else
constexpr bool kRuntime = false;
#endif
#define CHECK(condition)                                              \
    do {                                                              \
        if (!(condition)) {                                           \
            ++failures;                                               \
            printf("FAILED line %d: %s\n", __LINE__, #condition);     \
        }                                                             \
    } while (0)

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}
void pause_ms(double ms) {
    timespec t{static_cast<time_t>(ms / 1000), static_cast<long>((ms - 1000 * static_cast<long>(ms / 1000)) * 1e6)};
    while (nanosleep(&t, &t) != 0) {
    }
}
int result(int r) { return r < 0 ? -errno : r; }

union Address {
    sockaddr any;
    sockaddr_in v4;
    sockaddr_in6 v6;
};
socklen_t length_of(const Address& a) { return a.any.sa_family == AF_INET ? sizeof a.v4 : sizeof a.v6; }

// ----------------------------------------------------------------------------
// One case.

enum Family { kLoopback, kOtherLoopback, kLoopback6, kMapped, kFamilies };  // 127.0.0.1, 127.x.y.z, ::1, ::ffff:127.x.y.z
enum Listener { kOpen, kClosed, kFull, kListeners };
enum Later { kNothing, kDrains, kCloses, kOpens, kLaters };           // what the listener does while the client waits
enum Mode { kBlocking, kTimeout, kNonBlocking, kModes };              // kTimeout: SO_SNDTIMEO
enum Act { kNone, kShutdownRead, kShutdownWrite, kShutdownBoth, kSignal, kConnectAgain, kClose, kActs };  // what the client does
constexpr const char* kFamilyNames[] = {"127.0.0.1", "127.x.y.z", "::1", "::ffff:127.x.y.z"};
constexpr const char* kListenerNames[] = {"open", "closed", "full"};
constexpr const char* kLaterNames[] = {"-", "drains", "closes", "opens"};
constexpr const char* kModeNames[] = {"blocking", "SO_SNDTIMEO", "non-blocking"};
constexpr const char* kActNames[] = {"-", "shutdown RD", "shutdown WR", "shutdown RDWR", "signal", "connect again", "close"};

constexpr int kActAt = 100, kTimeoutAt = 400, kLaterAt = 600;  // ms after the connect
constexpr int kRetry = 1000;                                   // Linux knocks again after a second
constexpr int kSlack = 4000;                                   // for a busy PC

struct Case {
    Family family;
    Listener listener;
    Later later;
    Mode mode;
    Act act;
    int linger;     // -1: not set, else its seconds
    bool any;       // the listener is bound to 0.0.0.0 or ::
    bool again;     // a blocking connect() that ended early is called again
    uint32_t host;
    bool shuts() const { return act >= kShutdownRead && act <= kShutdownBoth; }
    bool ends() const { return later == kDrains || later == kCloses; }
    std::string text() const {
        char b[200];
        snprintf(b, sizeof b, "%s%s, %s, %s, %s, %s, linger %d%s", kFamilyNames[family], any ? " (any)" : "", kListenerNames[listener],
                 kLaterNames[later], kModeNames[mode], kActNames[act], linger, again ? ", again" : "");
        return b;
    }
};

Address address_of(const Case& c, uint16_t port) {
    Address a{};
    if (c.family == kLoopback || c.family == kOtherLoopback) {
        a.v4.sin_family = AF_INET;
        a.v4.sin_port = htons(port);
        a.v4.sin_addr.s_addr = htonl(c.host);
        return a;
    }
    a.v6.sin6_family = AF_INET6;
    a.v6.sin6_port = htons(port);
    uint8_t* b = a.v6.sin6_addr.s6_addr;
    b[15] = 1;
    if (c.family == kMapped) {
        const uint32_t host = htonl(c.host);
        b[10] = b[11] = 0xff;
        memcpy(b + 12, &host, 4);
    }
    return a;
}

int new_socket(const Address& a) {
    const int s = socket(a.any.sa_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int off = 0;
    if (a.any.sa_family == AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
    return s;
}
int events(int fd, int ms = 0) {
    pollfd p{fd, POLLIN | POLLOUT | POLLRDHUP, 0};
    return poll(&p, 1, ms) == 1 ? p.revents : 0;
}
int socket_error(int s) {
    int error = -1;
    socklen_t n = sizeof error;
    getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &n);
    return -error;
}
// Clients leave with a reset: thousands of ports would stay in use otherwise.
void leave(int s) {
    const linger now{1, 0};
    setsockopt(s, SOL_SOCKET, SO_LINGER, &now, sizeof now);
    close(s);
}

struct Server {
    int fd = -1;
    Address at{};
    std::vector<int> clients;   // that fill its queue
    std::vector<int> accepted;
    // backlog 0: nobody listens, but the port is nobody else's either.
    bool open(const Address& a, int backlog) {
        at = a;
        fd = new_socket(at);
        socklen_t n = length_of(at);
        if (bind(fd, &at.any, n) != 0 || (backlog && listen(fd, backlog) != 0) || getsockname(fd, &at.any, &n) != 0) return false;
        fcntl(fd, F_SETFL, O_NONBLOCK);
        return true;
    }
    // Clients until one has to wait; that one goes away again.
    bool fill(const Address& to) {
        for (int i = 0; i < 400; ++i) {
            const int s = new_socket(to);
            fcntl(s, F_SETFL, O_NONBLOCK);
            connect(s, &to.any, length_of(to));
            if (events(s, 150) == 0) {
                close(s);
                return true;
            }
            clients.push_back(s);
        }
        return false;
    }
    void take() {
        for (int s; (s = accept(fd, nullptr, nullptr)) >= 0;) accepted.push_back(s);
    }
    void close_listener() {
        if (fd >= 0) close(fd);
        fd = -1;
    }
    ~Server() {
        for (const int s : clients) leave(s);
        close_listener();
        for (const int s : accepted) leave(s);
    }
};

// What the client saw.
struct Outcome {
    int first = 1;     // connect()
    double first_ms = 0;
    int act = 0;       // shutdown() or the second connect()
    int again = 1;     // Case::again
    int during = 0;    // poll() right before the act
    int waiting_error = 0, waiting_send = 0, waiting_receive = 0;  // SO_ERROR, send() and recv() at that time
    int last_events = 0, last_error = 0;  // poll() and SO_ERROR at the end
    double last_ms = 0;
    int usable = 0;       // a byte arrives at the server; -1: not tried
    int next = 1;         // after a failure: connect() to an open port with the same socket
};

Outcome run(const Case& c, bool& skipped) {
    Outcome o;
    Server server, other;
    skipped = false;
    const Address own = address_of(c, 0);
    Address any = own;
    if (c.any && own.any.sa_family == AF_INET) any.v4.sin_addr.s_addr = INADDR_ANY;
    if (c.any && own.any.sa_family == AF_INET6) any.v6.sin6_addr = in6addr_any;
    if (!server.open(any, c.listener == kFull ? 1 : c.listener == kOpen ? 16 : 0)) {
        skipped = true;  // no IPv6
        return o;
    }
    const Address to = address_of(c, ntohs(server.at.v4.sin_port));  // (at the same place in both)
    if (c.listener == kFull && !server.fill(to)) {
        CHECK(!"the queue never fills");
        return o;
    }
    int client = new_socket(to);
    if (c.linger >= 0) {
        const linger l{1, c.linger};
        setsockopt(client, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    }
    if (c.mode == kNonBlocking) fcntl(client, F_SETFL, O_NONBLOCK);
    if (c.mode == kTimeout) {
        const timeval limit{0, kTimeoutAt * 1000};
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    }
    const double start = now_ms();
    std::atomic<bool> done{false}, returned{false};
    const auto sleep_until = [&](double ms) {
        while (!done && now_ms() - start < ms) pause_ms(2);
        return !done;
    };
    std::thread listener([&] {
        if (c.later == kNothing || !sleep_until(kLaterAt)) return;
        // What ends the first call early comes first, on a busy PC, too.
        while (!done && !returned && (c.mode == kTimeout || c.act == kSignal || c.shuts())) pause_ms(2);
        if (c.later == kCloses) server.close_listener();
        if (c.later == kOpens && c.listener == kClosed) listen(server.fd, 16);
        if (c.later == kDrains && server.fd >= 0)
            while (!done) {
                server.take();
                pause_ms(2);
            }
    });
    const pthread_t self = pthread_self();
    std::thread actor([&] {
        if (c.act == kNone || c.act == kClose || !sleep_until(kActAt)) return;
        o.during = events(client);
        if (o.during == 0) {
            const int flags = fcntl(client, F_GETFL);
            o.waiting_error = socket_error(client);
            char b;
            if (flags & O_NONBLOCK) o.waiting_send = result(static_cast<int>(send(client, "x", 1, MSG_NOSIGNAL)));
            o.waiting_receive = result(static_cast<int>(recv(client, &b, 1, MSG_DONTWAIT)));
        }
        if (c.act == kSignal) {
            if (!returned) o.act = pthread_kill(self, SIGUSR1);
        } else if (c.act == kConnectAgain) {
            if (c.mode == kNonBlocking) o.act = result(connect(client, &to.any, length_of(to)));
        } else {
            o.act = result(shutdown(client, c.act - kShutdownRead));
        }
    });
    o.first = result(connect(client, &to.any, length_of(to)));
    o.first_ms = now_ms() - start;
    returned = true;
    if (c.again && (o.first == -EINTR || o.first == -EINPROGRESS) && c.mode != kNonBlocking)
        do o.again = result(connect(client, &to.any, length_of(to)));
        while (o.again == -EINTR || o.again == -EALREADY);
    if (c.act == kClose) {
        sleep_until(kActAt);
        close(client);
        client = -1;
        o.last_ms = now_ms() - start;
        // Nobody may be left who still knocks.
        if (c.listener == kFull && c.mode != kBlocking) {
            pause_ms(20);
            size_t before = server.clients.size();
            server.take();
            pause_ms(60);
            server.take();
            o.next = static_cast<int>(server.accepted.size() - before);
        }
    } else {
        // Until it is over, or for as long as a listener that never moves needs.
        const double until = c.ends() ? kLaterAt + kRetry + kSlack : kLaterAt + 100;
        while (now_ms() - start < until && (o.last_events = events(client)) == 0) pause_ms(1);
        o.last_ms = now_ms() - start;
        // (A failure may be seen half told, as POLLERR alone.)
        if (o.last_events) pause_ms(5), o.last_events = events(client);
        actor.join();
        actor = {};
        o.last_error = o.last_events ? socket_error(client) : 0;
    }
    done = true;
    listener.join();
    if (actor.joinable()) actor.join();
    if (client >= 0 && o.last_events == POLLOUT && server.fd >= 0 && !c.shuts()) {
        // Its byte arrives at one of the connections.
        if (send(client, "!", 1, MSG_NOSIGNAL) != 1) o.usable = -errno;
        for (const double end = now_ms() + kSlack; o.usable == 0 && now_ms() < end; pause_ms(1)) {
            server.take();
            for (const int s : server.accepted) {
                char b = 0;
                if (recv(s, &b, 1, MSG_DONTWAIT) == 1 && b == '!') o.usable = 1;
            }
        }
    }
    if (client >= 0 && o.last_events & POLLHUP) {
        if (other.open(own, 4)) {
            fcntl(client, F_SETFL, 0);
            o.next = result(connect(client, &other.at.any, length_of(other.at)));
        }
    }
    if (client >= 0) leave(client);
    return o;
}

// What Linux does (this program passes there, too).
void check(const Case& c, const Outcome& o, int number) {
    std::string wrong;
    const auto is = [&](const char* what, int got, int wanted) {
        char b[120];
        if (got == wanted) return;
        snprintf(b, sizeof b, "; %s %d instead of %d", what, got, wanted);
        wrong += b;
    };
    const auto between = [&](const char* what, double got, double least, double most) {
        char b[120];
        if (got >= least && got <= most) return;
        snprintf(b, sizeof b, "; %s after %.1f ms instead of %.0f to %.0f", what, got, least, most);
        wrong += b;
    };
    const bool waits = c.mode != kNonBlocking;
    constexpr int kMask = POLLIN | POLLOUT | POLLERR | POLLHUP, kFailed = kMask, kRefused = POLLOUT | POLLHUP;
    if (c.listener != kFull) {
        const bool open = c.listener == kOpen;
        is("connect()", o.first, !waits ? -EINPROGRESS : open ? 0 : -ECONNREFUSED);
        between("connect()", o.first_ms, 0, kSlack);
        if (c.act != kClose) {
            is("poll()", o.last_events & kMask, open ? POLLOUT : waits ? kRefused : kFailed);
            between("poll()", o.last_ms, 0, kSlack);
            // (A second connect() has taken it.)
            if (c.act != kConnectAgain) is("SO_ERROR", o.last_error, open || waits ? 0 : -ECONNREFUSED);
            if (open && !c.shuts() && c.later != kCloses) is("a byte that arrives", o.usable, 1);
            if (!open && waits) is("the next connect()", o.next, 0);
        }
    } else {
        // It waits, whatever the listener does about its queue. shutdown(), a
        // signal and SO_SNDTIMEO end the call; only shutdown() ends the connect.
        const int outcome = c.later == kDrains ? 0 : -ECONNREFUSED;
        const bool early = c.shuts() || c.act == kSignal || c.mode == kTimeout;
        if (!waits) {
            is("connect()", o.first, -EINPROGRESS);
            between("connect()", o.first_ms, 0, kActAt);
        } else {
            is("connect()", o.first, c.shuts() ? -ECONNRESET : c.act == kSignal ? -EINTR : c.mode == kTimeout ? -EINPROGRESS : outcome);
            const int at = c.shuts() || c.act == kSignal ? kActAt : c.mode == kTimeout ? kTimeoutAt : kLaterAt;
            between("connect()", o.first_ms, at - 2, at + (early ? 0 : kRetry) + kSlack);
        }
        if (c.act != kNone && c.act != kClose) {
            is("poll() before", o.during, 0);
            is("SO_ERROR before", o.waiting_error, 0);
            if (!waits) is("send() before", o.waiting_send, -EAGAIN);
            is("recv() before", o.waiting_receive, -EAGAIN);
            is("shutdown(), pthread_kill() or connect()", o.act, c.act == kConnectAgain && !waits ? -EALREADY : 0);
        }
        if (o.again != 1) is("connect() again", o.again, outcome);
        if (c.act == kClose) {
            if ((!waits || c.mode == kTimeout) && o.again == 1) is("connections after close()", o.next, 0);
        } else if (c.shuts()) {
            is("poll()", o.last_events & (kMask & ~POLLIN), waits ? kRefused : kFailed & ~POLLIN);
            between("poll()", o.last_ms, kActAt - 2, kActAt + kSlack);
            is("SO_ERROR", o.last_error, waits ? 0 : -ECONNRESET);
            // (In the runtime an attempt may have got through just then.)
            if (waits && !(kRuntime && o.next == -EISCONN)) is("the next connect()", o.next, 0);
        } else if (!c.ends()) {
            is("poll()", o.last_events, 0);
        } else {
            const bool told = (waits && !early) || o.again != 1;  // by connect()
            is("poll()", o.last_events & kMask, outcome == 0 ? POLLOUT : told ? kRefused : kFailed);
            between("poll()", o.last_ms, kLaterAt - 2, kLaterAt + kRetry + kSlack);
            is("SO_ERROR", o.last_error, told ? 0 : outcome);
            if (outcome == 0) is("a byte that arrives", o.usable, 1);
        }
    }
    if (print_all || !wrong.empty()) {
        printf("%scase %d: %s: connect %d after %.1f, poll before %x, SO_ERROR %d, send %d, recv %d, act %d, again %d; end: poll %x, SO_ERROR %d after %.1f, usable %d, next %d%s\n",
               wrong.empty() ? "" : "FAILED ", number, c.text().c_str(), o.first, o.first_ms, o.during, o.waiting_error, o.waiting_send,
               o.waiting_receive, o.act, o.again, o.last_events, o.last_error, o.last_ms, o.usable, o.next, wrong.c_str());
    }
    if (!wrong.empty()) ++failures;
}

void test_cases(uint32_t seed, int count, int only) {
    std::mt19937 random(seed);
    std::vector<Case> cases;
    for (int i = 0; i < count; ++i) {
        Case c;
        const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<uint32_t>(n)); };
        c.family = static_cast<Family>(pick(kFamilies));
        c.listener = pick(3) ? kFull : static_cast<Listener>(pick(2));
        c.mode = static_cast<Mode>(pick(kModes));
        c.act = static_cast<Act>(pick(kActs));
        c.later = static_cast<Later>(pick(c.listener == kFull ? 3 : kLaters));
        if (c.listener == kFull && c.mode == kBlocking && c.later == kNothing) c.later = pick(2) ? kDrains : kCloses;  // it must end
        c.linger = pick(3) - 1;
        c.any = pick(3) == 0;
        c.again = c.ends() && pick(2) == 0;
        c.host = c.family == kLoopback ? 0x7F000001u : 0x7F000000u | (random() % 0xFFFFFEu + 1);
        cases.push_back(c);
    }
    std::atomic<int> next{0}, run_count{0};
    std::vector<std::thread> workers;
    for (int w = 0; w < 24; ++w)
        workers.emplace_back([&] {
            for (int i; (i = next++) < count;) {
                if (only >= 0 && i != only) continue;
                bool skipped;
                const Outcome o = run(cases[static_cast<size_t>(i)], skipped);
                if (skipped) continue;
                check(cases[static_cast<size_t>(i)], o, i);
                ++run_count;
            }
        });
    for (std::thread& w : workers) w.join();
    printf("%d cases\n", run_count.load());
}

// Many clients at once: each is served, and none is reset.
void test_crowd(int count, int backlog) {
    Case c{};
    c.host = INADDR_LOOPBACK;
    Server server;
    CHECK(server.open(address_of(c, 0), backlog));
    std::vector<pollfd> clients;
    const double start = now_ms();
    for (int i = 0; i < count; ++i) {
        const int s = new_socket(server.at);
        fcntl(s, F_SETFL, O_NONBLOCK);
        const int r = result(connect(s, &server.at.any, length_of(server.at)));
        if (r != 0 && r != -EINPROGRESS) {
            ++failures;
            printf("FAILED client %d of %d: connect %d\n", i, count, r);
        }
        clients.push_back({s, POLLOUT, 0});
    }
    // An echo for each of them.
    std::atomic<bool> done{false};
    std::thread echo([&] {
        while (!done) {
            server.take();
            for (const int s : server.accepted) {
                char b[4];
                const ssize_t n = recv(s, b, sizeof b, MSG_DONTWAIT);
                if (n > 0) send(s, b, static_cast<size_t>(n), MSG_NOSIGNAL);
            }
            pause_ms(1);
        }
    });
    int served = 0;
    while (served < count && now_ms() - start < 120000) {
        poll(clients.data(), clients.size(), 100);
        for (pollfd& p : clients) {
            if (p.fd < 0 || !p.revents) continue;
            char b[4] = "abc";
            const int error = socket_error(p.fd);
            const ssize_t n = p.events == POLLOUT ? send(p.fd, b, 4, MSG_NOSIGNAL) : recv(p.fd, b, 4, 0);
            if (error || n != 4) {
                ++failures;
                printf("FAILED client of %d: %s %d, errno %d, SO_ERROR %d\n", count, p.events == POLLOUT ? "send" : "recv", static_cast<int>(n), errno, -error);
            } else if (p.events == POLLOUT) {
                p.events = POLLIN;
                continue;
            }
            leave(p.fd);
            p.fd = -1;
            ++served;
        }
    }
    done = true;
    echo.join();
    CHECK(served == count);
    printf("%d clients at once, queue of %d: served in %.0f ms\n", count, backlog, now_ms() - start);
    for (const pollfd& p : clients)
        if (p.fd >= 0) leave(p.fd);
}

// How long a client waits when nothing ever changes.
void test_limit() {
    Case c{};
    c.host = INADDR_LOOPBACK;
    Server server;
    CHECK(server.open(address_of(c, 0), 1) && server.fill(server.at));
    const int s = new_socket(server.at);
    const double start = now_ms();
    const int r = result(connect(s, &server.at.any, length_of(server.at)));
    printf("connect() at a full queue: %d after %.0f s\n", r, (now_ms() - start) / 1000);
    CHECK(r == -ETIMEDOUT);
    close(s);
}

int run_test(int argc, char** argv) {
    uint32_t seed = 1;
    int cases = 240, only = -1, crowd = 200;
    bool limit = false;
    for (int i = 0; i < argc; ++i) {
        if (!strncmp(argv[i], "--seed=", 7)) seed = static_cast<uint32_t>(atoi(argv[i] + 7));
        if (!strncmp(argv[i], "--cases=", 8)) cases = atoi(argv[i] + 8);
        if (!strncmp(argv[i], "--crowd=", 8)) crowd = atoi(argv[i] + 8);
        if (!strncmp(argv[i], "--only=", 7)) only = atoi(argv[i] + 7);
        if (!strcmp(argv[i], "--print")) print_all = true;
        if (!strcmp(argv[i], "--limit")) limit = true;
    }
    struct sigaction action = {};
    action.sa_handler = [](int) {};
    sigaction(SIGUSR1, &action, nullptr);
    const double start = now_ms();
    if (limit) test_limit();
    test_cases(seed, cases, only);
    if (only < 0 && crowd) test_crowd(crowd, 16);
    printf("local connect test: %d failures (%.1f s)\n", failures.load(), (now_ms() - start) / 1000);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_local_connect_test(int argc, char** argv, char**) { return run_test(argc, argv); }

#ifndef __ANDROID__
int main(int argc, char** argv) { return run_test(argc, argv); }
#endif
