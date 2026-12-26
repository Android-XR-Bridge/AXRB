// SO_RCVTIMEO and SO_SNDTIMEO: how long accept(), recv(), send() and connect() wait, also
// with timeouts of many years. Runs as an arm64 library in the runtime and, for
// the reference, on Linux itself:
//   g++ -std=c++20 -O2 -pthread socket_timeout_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <thread>
#include <vector>

namespace {

std::atomic<int> failures{0};
thread_local const char* kind_name = "";
#define CHECK_IS(got, wanted)                                                                               \
    do {                                                                                                    \
        const long g = (got), w = (wanted);                                                                 \
        if (g != w) {                                                                                       \
            ++failures;                                                                                     \
            printf("FAILED line %d (%s): %s is %ld instead of %ld\n", __LINE__, kind_name, #got, g, w);     \
        }                                                                                                   \
    } while (0)

constexpr int kShort = 150, kLater = 300;  // ms

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}
void pause_ms(int ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}
long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }

void set_timeout(int fd, int which, int64_t seconds, int ms = 0) {
    const timeval limit{static_cast<time_t>(seconds), ms * 1000};
    CHECK_IS(result(setsockopt(fd, SOL_SOCKET, which, &limit, sizeof limit)), 0);
    timeval got{};
    socklen_t n = sizeof got;
    CHECK_IS(result(getsockopt(fd, SOL_SOCKET, which, &got, &n)), 0);
    if (seconds < 1000000) {
        CHECK_IS(got.tv_sec, limit.tv_sec);
        CHECK_IS(got.tv_usec / 10000, limit.tv_usec / 10000);  // (Linux counts in ticks)
    }
}

// Whether `body` returns `wanted` after `ms`.
template <class F>
void returns(const char* what, F&& body, long wanted, int ms) {
    const double start = now_ms();
    const long got = body();
    const double took = now_ms() - start;
    if (got != wanted || took < ms - 15 || took > ms + 2000) {
        ++failures;
        printf("FAILED %s, %s: %ld after %.0f ms instead of %ld after %d ms\n", kind_name, what, got, took, wanted, ms);
    }
}

struct Listener {
    int fd;
    sockaddr_storage at{};
    socklen_t length;
    explicit Listener(int family) : fd(socket(family, SOCK_STREAM, 0)) {
        at.ss_family = static_cast<sa_family_t>(family);
        if (family == AF_UNIX) {
            static std::atomic<int> number{0};
            auto& u = reinterpret_cast<sockaddr_un&>(at);
            length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 +
                                            snprintf(u.sun_path + 1, sizeof u.sun_path - 1, "axrb-timeout-%d-%d", getpid(), ++number));
        } else {
            reinterpret_cast<sockaddr_in&>(at).sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            length = sizeof(sockaddr_in);
        }
        CHECK_IS(result(bind(fd, reinterpret_cast<sockaddr*>(&at), length)), 0);
        CHECK_IS(result(listen(fd, 4)), 0);
        if (family != AF_UNIX) CHECK_IS(result(getsockname(fd, reinterpret_cast<sockaddr*>(&at), &length)), 0);
    }
    ~Listener() { close(fd); }
    int client() {
        const int s = socket(at.ss_family, SOCK_STREAM, 0);
        CHECK_IS(result(connect(s, reinterpret_cast<sockaddr*>(&at), length)), 0);
        return s;
    }
    long accept_one() {
        const int s = accept(fd, nullptr, nullptr);
        if (s < 0) return -errno;
        close(s);
        return 0;
    }
};

void test(int family, const char* name) {
    kind_name = name;
    Listener l(family);
    // accept(): SO_RCVTIMEO counts, SO_SNDTIMEO does not.
    set_timeout(l.fd, SO_RCVTIMEO, 0, kShort);
    {
        std::atomic<bool> done{false};
        std::thread rescue([&] {  // so that it ends in any case
            for (int i = 0; i < 100 && !done; ++i) pause_ms(20);
            if (!done) close(l.client());
        });
        returns("accept() with SO_RCVTIMEO", [&] { return l.accept_one(); }, -EAGAIN, kShort);
        done = true;
        rescue.join();
    }
    {
        int late = -1;
        std::thread client([&] {
            pause_ms(50);
            late = l.client();
        });
        returns("accept() of a client that comes in time", [&] { return l.accept_one(); }, 0, 50);
        client.join();
        close(late);
    }
    // Longer than any app runs. (922 seconds in nanoseconds, times the 10 MHz
    // of a clock, are 2^63.)
    for (const int64_t seconds : {int64_t{0}, int64_t{1000}, int64_t{86400} * 365, int64_t{1} << 40}) {
        set_timeout(l.fd, SO_RCVTIMEO, seconds);
        set_timeout(l.fd, SO_SNDTIMEO, 0, 10);
        int late = -1;
        std::thread client([&] {
            pause_ms(kLater);
            late = l.client();
        });
        returns("accept() with a long SO_RCVTIMEO", [&] { return l.accept_one(); }, 0, kLater);
        client.join();
        close(late);
    }
    const int one = l.client(), two = accept(l.fd, nullptr, nullptr);
    char b[8];
    const auto receive = [&] { return result(recv(one, b, sizeof b, 0)); };
    set_timeout(one, SO_RCVTIMEO, 0, kShort);
    returns("recv() with SO_RCVTIMEO", receive, -EAGAIN, kShort);
    for (const int64_t seconds : {int64_t{0}, int64_t{1000}, int64_t{86400} * 365, int64_t{1} << 40}) {
        set_timeout(one, SO_RCVTIMEO, seconds);
        std::thread peer([&] {
            pause_ms(kLater);
            send(two, "abc", 3, MSG_NOSIGNAL);
        });
        returns("recv() with a long SO_RCVTIMEO", receive, 3, kLater);
        peer.join();
    }
    static const std::vector<char> data(1 << 20);
    const auto fill = [&] {
        long r;
        while ((r = result(send(one, data.data(), data.size(), MSG_NOSIGNAL))) > 0) {
        }
        return r;
    };
    set_timeout(one, SO_SNDTIMEO, 0, kShort);
    CHECK_IS(fill(), -EAGAIN);
    while (send(one, "x", 1, MSG_NOSIGNAL | MSG_DONTWAIT) > 0) {  // (Linux waits for more room than one byte takes)
    }
    returns("send() with SO_SNDTIMEO", [&] { return result(send(one, "x", 1, MSG_NOSIGNAL)); }, -EAGAIN, kShort);
    close(one);
    close(two);
}

// connect() with SO_SNDTIMEO to a listener whose queue is full: Linux waits.
// (Windows refuses the client, after two seconds at an address other than
// 127.0.0.1.)
void test_connect() {
    kind_name = "connect";
    const int l = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);
    socklen_t length = sizeof at;
    const auto* to = reinterpret_cast<sockaddr*>(&at);
    CHECK_IS(result(bind(l, to, length)), 0);
    CHECK_IS(result(listen(l, 1)), 0);
    CHECK_IS(result(getsockname(l, reinterpret_cast<sockaddr*>(&at), &length)), 0);
    std::vector<int> clients;
    for (bool full = false; !full && clients.size() < 50;) {
        const int s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        clients.push_back(s);
        connect(s, to, length);
        pollfd p{s, POLLOUT, 0};
        full = poll(&p, 1, 100) == 0;
    }
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    set_timeout(s, SO_RCVTIMEO, 0, 10);
    set_timeout(s, SO_SNDTIMEO, 0, kShort);
    returns("connect() with SO_SNDTIMEO", [&] { return result(connect(s, to, length)); }, -EINPROGRESS, kShort);
    clients.push_back(s);
    for (int c : clients) close(c);
    close(l);
}

int run_test() {
    std::thread tcp(test, AF_INET, "tcp"), local(test, AF_UNIX, "unix socket"), connecting(test_connect);
    tcp.join();
    local.join();
    connecting.join();
    printf("socket timeout test: %d failures\n", failures.load());
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_socket_timeout_test() { return run_test(); }

#ifndef __ANDROID__
int main() { return run_test(); }
#endif
