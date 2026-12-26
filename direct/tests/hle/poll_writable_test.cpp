// poll() and select() for writing: a socket whose buffer is full becomes
// writable when its peer reads. Runs as an arm64 library in the runtime and,
// for the reference, on Linux itself:
//   g++ -std=c++20 -O2 -pthread poll_writable_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <thread>
#include <vector>

namespace {

std::atomic<int> failures{0};
constexpr int kLimit = 3000, kReadsAt = 60;  // ms

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}
void pause_ms(int ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

enum Kind { kPair, kUnix, kTcp, kTcpBig, kKinds };  // kTcpBig: filled by one large send()
constexpr const char* kKindNames[] = {"socketpair", "unix socket", "tcp", "tcp, one large send"};
enum Wait { kPoll, kPollBoth, kPpoll, kSelect, kSelectBoth, kWaits };  // ...Both: for reading, too
constexpr const char* kWaitNames[] = {"poll", "poll in and out", "ppoll", "select", "select in and out"};
enum Event { kReads, kCloses, kSends, kEvents };  // what the peer does; kSends: data for the other direction only
constexpr const char* kEventNames[] = {"peer reads", "peer closes", "peer sends"};

bool make(Kind kind, int fd[2]) {
    if (kind == kPair) return socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0;
    sockaddr_storage a{};
    socklen_t n;
    if (kind == kUnix) {
        auto& u = reinterpret_cast<sockaddr_un&>(a);
        static std::atomic<int> number{0};
        u.sun_family = AF_UNIX;
        n = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 +
                                   snprintf(u.sun_path + 1, sizeof u.sun_path - 1, "axrb-writable-%d-%d", getpid(), ++number));
    } else {
        auto& in = reinterpret_cast<sockaddr_in&>(a);
        in.sin_family = AF_INET;
        in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        n = sizeof in;
    }
    const int l = socket(a.ss_family, SOCK_STREAM, 0);
    if (bind(l, reinterpret_cast<sockaddr*>(&a), n) != 0 || listen(l, 4) != 0) return false;
    if (kind != kUnix) getsockname(l, reinterpret_cast<sockaddr*>(&a), &n);
    fd[0] = socket(a.ss_family, SOCK_STREAM, 0);
    if (connect(fd[0], reinterpret_cast<sockaddr*>(&a), n) != 0) return false;
    fd[1] = accept(l, nullptr, nullptr);
    close(l);
    return fd[1] >= 0;
}

bool writable(int fd) {
    pollfd p{fd, POLLOUT, 0};
    return poll(&p, 1, 0) == 1 && (p.revents & POLLOUT);
}

// The result of one wait: what is ready of POLLIN and POLLOUT, or 0.
int wait_for(Wait way, int fd) {
    const bool both = way == kPollBoth || way == kSelectBoth;
    if (way <= kPpoll) {
        pollfd p{fd, static_cast<short>(POLLOUT | (both ? POLLIN : 0)), 0};
        const timespec limit{kLimit / 1000, 0};
        const int n = way == kPpoll ? ppoll(&p, 1, &limit, nullptr) : poll(&p, 1, kLimit);
        return n == 1 ? p.revents : 0;
    }
    fd_set in, out;
    FD_ZERO(&in);
    FD_ZERO(&out);
    FD_SET(fd, &in);
    FD_SET(fd, &out);
    timeval limit{kLimit / 1000, 0};
    if (select(fd + 1, both ? &in : nullptr, &out, nullptr, &limit) <= 0) return 0;
    return (both && FD_ISSET(fd, &in) ? POLLIN : 0) | (FD_ISSET(fd, &out) ? POLLOUT : 0);
}

void test(Kind kind, Wait way, Event event) {
    int fd[2];
    if (!make(kind, fd)) {
        ++failures;
        printf("FAILED %s: errno %d\n", kKindNames[kind], errno);
        return;
    }
    if (kind == kTcp) {
        const int size = 65536;  // Linux lets it grow otherwise
        setsockopt(fd[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof size);
    }
    // Until poll() says that it is full, also after what is under way has
    // arrived. No send() has to fail for that.
    static const std::vector<char> data(32 << 20);
    const size_t piece = kind == kTcpBig ? data.size() : 4096;
    fcntl(fd[0], F_SETFL, O_NONBLOCK);
    while (writable(fd[0])) {
        while (writable(fd[0]) && send(fd[0], data.data(), piece, MSG_NOSIGNAL) > 0) {
        }
        pause_ms(400);
    }
    fcntl(fd[0], F_SETFL, 0);
    std::atomic<bool> done{false};
    const double start = now_ms();
    std::thread peer([&] {
        pause_ms(kReadsAt);
        if (event == kSends) {
            send(fd[1], "x", 1, MSG_NOSIGNAL);
            // Reading comes later: what the other direction brought does not
            // end a wait for writing.
            pause_ms(kReadsAt);
        }
        if (event == kCloses) {
            close(fd[1]);
            return;
        }
        std::vector<char> room(1 << 20);
        while (!done && now_ms() - start < kLimit + 1000)
            if (recv(fd[1], room.data(), room.size(), MSG_DONTWAIT) <= 0) pause_ms(1);
    });
    int ready = 0;
    const bool both = way == kPollBoth || way == kSelectBoth;
    ready = wait_for(way, fd[0]);
    const double took = now_ms() - start;
    const bool sent = both && event == kSends;
    const int wanted = sent ? POLLIN : POLLOUT;
    const int least = event == kSends && !sent ? 2 * kReadsAt : kReadsAt;
    if (!(ready & wanted) && !(event == kCloses && ready)) {
        ++failures;
        printf("FAILED %s, %s, %s: ready %x after %.0f ms\n", kKindNames[kind], kWaitNames[way], kEventNames[event], ready, took);
    } else if (took < least - 2 || took > kLimit / 2) {
        ++failures;
        printf("FAILED %s, %s, %s: after %.0f ms\n", kKindNames[kind], kWaitNames[way], kEventNames[event], took);
    } else if (event == kReads && send(fd[0], "y", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1) {
        ++failures;
        printf("FAILED %s, %s: send after it, errno %d\n", kKindNames[kind], kWaitNames[way], errno);
    }
    done = true;
    peer.join();
    close(fd[0]);
    if (event != kCloses) close(fd[1]);
}

int run_test() {
    std::vector<std::thread> all;
    for (int k = 0; k < kKinds; ++k)
        for (int w = 0; w < kWaits; ++w)
            for (int e = 0; e < kEvents; ++e) all.emplace_back(test, static_cast<Kind>(k), static_cast<Wait>(w), static_cast<Event>(e));
    for (std::thread& t : all) t.join();
    printf("poll writable test: %d failures\n", failures.load());
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_poll_writable_test() { return run_test(); }

#ifndef __ANDROID__
int main() { return run_test(); }
#endif
