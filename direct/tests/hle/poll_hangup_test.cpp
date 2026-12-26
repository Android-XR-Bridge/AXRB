// What poll() and epoll say after each shutdown(), close(), send() and recv()
// on both ends of a connection: POLLRDHUP and POLLHUP above all. Runs as an
// arm64 library in the runtime and, for the reference, on Linux itself:
//   g++ -std=c++20 -O2 -pthread poll_hangup_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<int> failures{0}, sequences{0};

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

enum What { kShutReceive, kShutSend, kShutBoth, kSend, kRead, kClose, kReset, kWhats };
constexpr const char* kNames[] = {"SHUT_RD", "SHUT_WR", "SHUT_RDWR", "send", "recv", "close", "reset"};
constexpr short kAll = POLLIN | POLLOUT | POLLRDHUP | POLLRDNORM;

// One end of the connection, and what Linux knows about it (tcp_poll() in
// net/ipv4/tcp.c, unix_poll() in net/unix/af_unix.c).
struct End {
    int fd = -1;
    bool receive_shut = false, send_shut = false, reset = false;
    int unread = 0;
};

short expected(const End& e) {
    short mask = POLLOUT;
    if (e.receive_shut) mask |= POLLIN | POLLRDNORM | POLLRDHUP;
    if (e.unread) mask |= POLLIN | POLLRDNORM;
    if (e.receive_shut && e.send_shut) mask |= POLLHUP;
    if (e.reset) mask |= POLLERR;
    return mask;
}

// False: the step makes no sense here, or resets the connection.
bool step(bool tcp, End& self, End& other, What what, const std::string& story) {
    if (self.fd < 0) return false;
    char b[16];
    switch (what) {
        case kShutReceive:
        case kShutSend:
        case kShutBoth: {
            const int how = what == kShutReceive ? SHUT_RD : what == kShutSend ? SHUT_WR : SHUT_RDWR;
            if (other.fd < 0 || self.unread) return false;
            // (TCP that is over says ENOTCONN.)
            if (shutdown(self.fd, how) != 0 && !(tcp && errno == ENOTCONN)) return false;
            if (what != kShutSend) {
                self.receive_shut = true;
                if (!tcp) other.send_shut = true;
            }
            if (what != kShutReceive) self.send_shut = other.receive_shut = true;
            return true;
        }
        case kSend:
            if (other.fd < 0 || self.send_shut || other.receive_shut) return false;
            if (send(self.fd, "abc", 3, MSG_NOSIGNAL) != 3) ++failures, printf("FAILED %s, send: errno %d\n", story.c_str(), errno);
            other.unread += 3;
            return true;
        case kRead:
            if (!self.unread) return false;
            if (recv(self.fd, b, sizeof b, MSG_DONTWAIT) != self.unread) ++failures, printf("FAILED %s, recv: errno %d\n", story.c_str(), errno);
            self.unread = 0;
            return true;
        case kClose:
            // (Unread data would reset the connection.)
            if (self.unread) return false;
            close(self.fd);
            self.fd = -1;
            other.receive_shut = true;
            if (!tcp) other.send_shut = true;
            return true;
        case kReset: {
            // (On Windows a reset takes away what is unread.)
            if (!tcp || self.send_shut || other.send_shut || other.unread) return false;
            const linger now{1, 0};
            setsockopt(self.fd, SOL_SOCKET, SO_LINGER, &now, sizeof now);
            close(self.fd);
            self.fd = -1;
            other.receive_shut = other.send_shut = other.reset = true;
            return true;
        }
        default: return false;
    }
}

std::string text(int mask) {
    std::string out;
    const struct {
        int bit;
        const char* name;
    } bits[] = {{POLLIN, " IN"}, {POLLOUT, " OUT"}, {POLLRDHUP, " RDHUP"}, {POLLHUP, " HUP"}, {POLLERR, " ERR"}, {POLLRDNORM, " RDNORM"}};
    for (const auto& b : bits)
        if (mask & b.bit) out += b.name;
    return out;
}

// Whether poll() and epoll_wait() come to say so (TCP takes a moment).
bool look(const End& e, int epoll, const std::string& story) {
    const short wanted = expected(e);
    const double end = now_ms() + 700;
    for (;;) {
        pollfd p{e.fd, kAll, 0};
        poll(&p, 1, 0);
        epoll_event event{};
        epoll_wait(epoll, &event, 1, 0);
        if (p.revents == wanted && event.events == static_cast<uint32_t>(wanted)) return true;
        if (now_ms() > end) {
            ++failures;
            printf("FAILED %s: poll%s, epoll%s, instead of%s\n", story.c_str(), text(p.revents).c_str(),
                   text(static_cast<int>(event.events)).c_str(), text(wanted).c_str());
            return false;
        }
        const timespec t{0, 200'000};
        nanosleep(&t, nullptr);
    }
}

int listener(sockaddr_in& at) {
    const int l = socket(AF_INET, SOCK_STREAM, 0);
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof at;
    if (bind(l, reinterpret_cast<sockaddr*>(&at), n) || listen(l, 8) || getsockname(l, reinterpret_cast<sockaddr*>(&at), &n)) ++failures;
    return l;
}

// Every sequence of `length` steps that begins with `first`.
void run(bool tcp, int first, int length) {
    sockaddr_in at{};
    const int l = tcp ? listener(at) : -1;
    constexpr int kSteps = kWhats * 2;
    int count = 1;
    for (int i = 1; i < length; ++i) count *= kSteps;
    for (int n = 0; n < count; ++n) {
        End end[2];
        int fd[2], epoll[2];
        if (tcp) {
            fd[0] = socket(AF_INET, SOCK_STREAM, 0);
            if (connect(fd[0], reinterpret_cast<sockaddr*>(&at), sizeof at) != 0) ++failures, printf("FAILED connect: errno %d\n", errno);
            fd[1] = accept(l, nullptr, nullptr);
        } else if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) != 0) {
            ++failures;
        }
        for (int i = 0; i < 2; ++i) {
            end[i].fd = fd[i];
            epoll[i] = epoll_create1(0);
            epoll_event event{static_cast<uint32_t>(kAll), {}};
            epoll_ctl(epoll[i], EPOLL_CTL_ADD, fd[i], &event);
        }
        std::string story = tcp ? "tcp" : "socketpair";
        int rest = n;
        for (int i = 0; i < length; ++i) {
            const int s = i ? rest % kSteps : first;
            if (i) rest /= kSteps;
            const int who = s / kWhats;
            const auto what = static_cast<What>(s % kWhats);
            if (!step(tcp, end[who], end[1 - who], what, story)) break;
            if (i + 1 == length) ++sequences;
            story += std::string(who ? ", b " : ", a ") + kNames[what];
            bool good = true;
            for (int e = 0; e < 2; ++e)
                if (end[e].fd >= 0) good &= look(end[e], epoll[e], story + (e ? ": b" : ": a"));
            if (!good) break;
        }
        for (int i = 0; i < 2; ++i) {
            if (end[i].fd >= 0) close(end[i].fd);
            close(epoll[i]);
        }
        if (failures > 40) break;
    }
    if (tcp) close(l);
}

int run_test() {
    std::vector<std::thread> threads;
    // (The ends are alike: only `a` begins.)
    for (int tcp = 0; tcp < 2; ++tcp)
        for (int first = 0; first < kWhats; ++first) threads.emplace_back(run, tcp != 0, first, 3);
    for (std::thread& t : threads) t.join();
    printf("poll hangup test: %d failures in %d sequences\n", failures.load(), sequences.load());
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_poll_hangup_test() { return run_test(); }

#ifndef __ANDROID__
int main() { return run_test(); }
#endif
