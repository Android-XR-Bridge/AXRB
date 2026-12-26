// Local sockets of every type: where one message ends (SOCK_DGRAM and
// SOCK_SEQPACKET), MSG_PEEK, MSG_TRUNC and MSG_DONTWAIT. Random calls, compared
// with a model of what Linux does. Runs as an arm64 library in the runtime and,
// for the reference, on Linux itself, where the model has to be right, too:
//   g++ -std=c++20 -O2 -pthread local_message_test.cpp && ./a.out [--seed=N]

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <deque>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;
std::string trail;  // the calls so far
#define CHECK_IS(got, wanted)                                                                                       \
    do {                                                                                                            \
        const long g = (got), w = (wanted);                                                                         \
        if (g != w && ++failures <= 20) printf("FAILED line %d: %s is %ld instead of %ld after%s\n", __LINE__, #got, g, w, trail.c_str()); \
    } while (0)

std::atomic<int> sigpipes{0};
long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }
double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}
void pause_ms(int ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

const char* type_name(int type) { return type == SOCK_STREAM ? "stream" : type == SOCK_DGRAM ? "dgram" : "seqpacket"; }

bool make(int type, bool by_connect, int fd[2]) {
    if (!by_connect) return socketpair(AF_UNIX, type, 0, fd) == 0;
    static int number = 0;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    const auto n = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 +
                                          snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "axrb-message-%d-%d", getpid(), ++number));
    const int l = socket(AF_UNIX, type, 0);
    if (bind(l, reinterpret_cast<sockaddr*>(&a), n) != 0 || listen(l, 4) != 0) return false;
    fd[0] = socket(AF_UNIX, type, 0);
    if (connect(fd[0], reinterpret_cast<sockaddr*>(&a), n) != 0) return false;
    fd[1] = accept(l, nullptr, nullptr);
    close(l);
    return fd[1] >= 0;
}

// `text` in up to three pieces.
std::vector<iovec> pieces(char* data, size_t n, std::mt19937& random) {
    std::vector<iovec> out;
    while (out.size() < 2 && n > 1) {
        const size_t part = random() % n;
        out.push_back({data, part});
        data += part;
        n -= part;
    }
    out.push_back({data, n});
    return out;
}

void test_calls(int type, bool by_connect, uint32_t seed) {
    std::mt19937 random(seed);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<uint32_t>(n)); };
    trail = std::string(" ") + type_name(type) + (by_connect ? " (connect)" : "") + " seed " + std::to_string(seed) + ":";
    int fd[2];
    if (!make(type, by_connect, fd)) {
        ++failures;
        printf("FAILED to make a %s: errno %d\n", type_name(type), errno);
        return;
    }
    const bool stream = type == SOCK_STREAM;
    int value = 0;
    socklen_t size = sizeof value;
    CHECK_IS(getsockopt(fd[0], SOL_SOCKET, SO_TYPE, &value, &size), 0);
    CHECK_IS(value, type);
    std::deque<std::string> sent[2];  // to fd[i]; a stream has one string at most
    unsigned char next = 0;
    static char data[70000];
    for (int step = 0; step < 60; ++step) {
        const int i = pick(2);
        const int s = fd[i];
        char what[80];
        const int kind = pick(10);
        if (kind < 4) {  // send
            static constexpr int kSizes[] = {0, 1, 2, 5, 17, 300, 5000};
            std::deque<std::string>& queue = sent[1 - i];
            const size_t n = static_cast<size_t>(kSizes[pick(7)]);
            const int way = pick(4);
            if (queue.size() >= 6) continue;
            for (size_t k = 0; k < n; ++k) data[k] = static_cast<char>(next++);
            const std::string text(data, n);
            snprintf(what, sizeof what, " %d%s(%zu)", i, way == 0 ? "send" : way == 1 ? "sendmsg" : way == 2 ? "write" : "writev", n);
            trail += what;
            long r;
            auto list = pieces(data, n, random);
            msghdr message{};
            message.msg_iov = list.data();
            message.msg_iovlen = list.size();
            if (way == 0) r = result(send(s, data, n, pick(2) ? MSG_DONTWAIT : 0));
            else if (way == 1) r = result(sendmsg(s, &message, MSG_NOSIGNAL));
            else if (way == 2 && n) r = result(write(s, data, n));
            else r = n ? result(writev(s, list.data(), static_cast<int>(list.size()))) : result(send(s, data, n, 0));
            CHECK_IS(r, static_cast<long>(n));
            if (!stream) queue.push_back(text);
            else if (n && queue.empty()) queue.push_back(text);
            else if (n) queue.back() += text;
        } else if (kind < 8) {  // receive
            static constexpr int kSizes[] = {1, 3, 8, 100, 6000, 60000};
            std::deque<std::string>& queue = sent[i];
            const size_t room = static_cast<size_t>(kSizes[pick(6)]);
            const bool peek = pick(3) == 0, whole = pick(4) == 0;
            int flags = (peek ? MSG_PEEK : 0) | (whole ? MSG_TRUNC : 0);
            const int way = flags ? pick(2) : pick(4);
            // Without waiting: this call alone, or the file.
            const bool file = queue.empty() && (way > 1 || pick(2));
            if (file) fcntl(s, F_SETFL, O_NONBLOCK);
            else if (queue.empty() || pick(2)) flags |= MSG_DONTWAIT;
            if (stream) flags &= ~MSG_TRUNC;  // (discards the data there)
            snprintf(what, sizeof what, " %d%s(%zu, 0x%x)", i, way == 0 ? "recv" : way == 1 ? "recvmsg" : way == 2 ? "read" : "readv", room, flags);
            trail += what;
            memset(data, 'z', room);
            auto list = pieces(data, room, random);
            msghdr message{};
            message.msg_iov = list.data();
            message.msg_iovlen = list.size();
            message.msg_flags = 0x5555;
            const long r = way == 0   ? result(recv(s, data, room, flags))
                           : way == 1 ? result(recvmsg(s, &message, flags))
                           : way == 2 ? result(read(s, data, room))
                                      : result(readv(s, list.data(), static_cast<int>(list.size())));
            if (file) fcntl(s, F_SETFL, 0);
            if (queue.empty()) {
                CHECK_IS(r, -EAGAIN);
                continue;
            }
            const std::string& first = queue.front();
            const size_t n = std::min(room, first.size());
            CHECK_IS(r, static_cast<long>((flags & MSG_TRUNC) ? first.size() : n));
            CHECK_IS(memcmp(data, first.data(), n), 0);
            if (n < room) CHECK_IS(data[n], 'z');
            if (way == 1) CHECK_IS(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC), !stream && first.size() > room ? MSG_TRUNC : 0);
            if (peek) continue;
            if (stream && first.size() > room) queue.front().erase(0, room);
            else queue.pop_front();
        } else {  // look
            const std::deque<std::string>& queue = sent[i];
            pollfd p{s, POLLIN | POLLOUT | POLLRDHUP, 0};
            snprintf(what, sizeof what, " %dpoll", i);
            trail += what;
            poll(&p, 1, 0);
            // (Linux calls a socket full long before a send() has to wait.)
            size_t unread = 0;
            for (const std::string& m : sent[1 - i]) unread += m.size();
            CHECK_IS(p.revents & ~(unread > 10000 ? POLLOUT : 0), (unread > 10000 ? 0 : POLLOUT) | (queue.empty() ? 0 : POLLIN));
            int available = -1;
            CHECK_IS(ioctl(s, FIONREAD, &available), 0);
            size_t all = 0;
            for (const std::string& m : queue) all += m.size();
            // (Linux 5 and 6 count what was read of a stream's first piece, too.)
            if (stream) CHECK_IS(available >= static_cast<int>(all) && (all || !available), 1);
            else CHECK_IS(available, static_cast<long>(type == SOCK_SEQPACKET || queue.empty() ? all : queue.front().size()));
        }
    }
    // The end: what was sent before is still read.
    // (Its own unread data would reset the connection.)
    for (; !sent[0].empty(); sent[0].pop_front()) CHECK_IS(result(recv(fd[0], data, sizeof data, 0)), static_cast<long>(sent[0].front().size()));
    const int how = pick(3);
    trail += how == 0 ? " 0close" : how == 1 ? " 0shutdown(WR)" : " 0shutdown(RDWR)";
    if (how == 0) close(fd[0]);
    else CHECK_IS(result(shutdown(fd[0], how == 1 ? SHUT_WR : SHUT_RDWR)), 0);
    for (; !sent[1].empty(); sent[1].pop_front()) {
        const std::string& first = sent[1].front();
        CHECK_IS(result(recv(fd[1], data, sizeof data, 0)), static_cast<long>(first.size()));
        CHECK_IS(memcmp(data, first.data(), first.size()), 0);
    }
    // A datagram socket is not told that its peer has gone, until it sends.
    const bool told = type != SOCK_DGRAM;
    CHECK_IS(result(recv(fd[1], data, 10, MSG_DONTWAIT)), told ? 0 : -EAGAIN);
    if (told) CHECK_IS(result(recv(fd[1], data, 10, 0)), 0);
    const int before = sigpipes;
    CHECK_IS(result(send(fd[1], "x", 1, 0)), how == 1 ? 1 : how == 2 || told ? -EPIPE : -ECONNREFUSED);
    CHECK_IS(sigpipes - before, stream && how != 1 ? 1 : 0);
    if (how) close(fd[0]);
    close(fd[1]);
}

// A full queue: a sender that may wait waits for room, and the message stays whole.
void test_full(int type) {
    trail = std::string(" ") + type_name(type) + ", full";
    int fd[2];
    if (!make(type, false, fd)) return;
    static const std::vector<char> big(1 << 20, 'b');
    CHECK_IS(result(send(fd[0], big.data(), big.size(), 0)), -EMSGSIZE);
    int count = 0;
    long r;
    while ((r = result(send(fd[0], big.data(), 60000, MSG_DONTWAIT))) == 60000 && count < 10000) ++count;
    CHECK_IS(r, -EAGAIN);
    CHECK_IS(count >= 1 && count < 1000, 1);
    std::atomic<long> late{-1};
    std::thread sender([&] { late = result(send(fd[0], big.data(), 60001, 0)); });
    pause_ms(50);
    CHECK_IS(late, -1);
    static char data[70000];
    for (int i = 0; i < count; ++i) CHECK_IS(result(recv(fd[1], data, sizeof data, 0)), 60000);
    CHECK_IS(result(recv(fd[1], data, sizeof data, 0)), 60001);
    sender.join();
    CHECK_IS(late, 60001);
    close(fd[0]);
    close(fd[1]);
}

// One thread waits in recv() while others peek and look without waiting: the
// flags of their calls are their own.
void test_threads(int type) {
    trail = std::string(" ") + type_name(type) + ", threads";
    int fd[2];
    if (!make(type, false, fd)) return;
    constexpr int kMessages = 2000;
    std::atomic<bool> done{false};
    std::atomic<int> wrong{0};
    std::vector<std::thread> others;
    for (int k = 0; k < 2; ++k)
        others.emplace_back([&, k] {
            char b[4];
            while (!done) {
                const long r = result(recv(fd[0], b, sizeof b, k ? MSG_PEEK | MSG_DONTWAIT : MSG_PEEK));
                if (r != 4 && r != -EAGAIN && !(r == 0 && done)) ++wrong;
                if (k == 0 && r == -EAGAIN) ++wrong;  // this one may wait
            }
        });
    std::thread sender([&] {
        for (int i = 0; i < kMessages; ++i) {
            send(fd[1], &i, 4, 0);
            if (i % 16 == 0) pause_ms(1);
        }
    });
    for (int i = 0; i < kMessages; ++i) {
        int got = -1;
        const long r = result(recv(fd[0], &got, 4, 0));
        if (r != 4 || got != i) {
            CHECK_IS(r, 4);
            CHECK_IS(got, i);
            break;
        }
    }
    sender.join();
    done = true;
    for (int i = 0; i < 2; ++i) send(fd[1], "last", 4, 0);
    for (std::thread& t : others) t.join();
    CHECK_IS(wrong, 0);
    close(fd[0]);
    close(fd[1]);
}

int run_test(int argc, char** argv) {
    uint32_t seed = 1;
    for (int i = 0; i < argc; ++i)
        if (!strncmp(argv[i], "--seed=", 7)) seed = static_cast<uint32_t>(atoi(argv[i] + 7)) * 1000;
    struct sigaction action = {};
    action.sa_handler = [](int) { ++sigpipes; };
    sigaction(SIGPIPE, &action, nullptr);
    sigset_t unblocked;  // an app starts with it blocked
    sigemptyset(&unblocked);
    sigaddset(&unblocked, SIGPIPE);
    pthread_sigmask(SIG_UNBLOCK, &unblocked, nullptr);
    const double start = now_ms();
    for (const int type : {SOCK_STREAM, SOCK_DGRAM, SOCK_SEQPACKET}) {
        for (uint32_t i = 0; i < 300; ++i) test_calls(type, type != SOCK_DGRAM && i % 2, seed + i);
        if (type != SOCK_STREAM) test_full(type);
        test_threads(type);
    }
    printf("local message test: %d failures (%.1f s)\n", failures, (now_ms() - start) / 1000);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_local_message_test(int argc, char** argv, char**) { return run_test(argc, argv); }

#ifndef __ANDROID__
int main(int argc, char** argv) { return run_test(argc, argv); }
#endif
