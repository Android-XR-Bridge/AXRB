// connect() with AF_UNSPEC takes back what connect() did to a UDP socket: it
// hears everybody again and has to be told where to send. Compares random calls
// on some sockets with a model of what Linux does. Runs as an arm64 library in
// the runtime and, for the reference, on Linux itself:
//   g++ -std=c++20 -O2 udp_disconnect_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <deque>
#include <string>

namespace {

int failures = 0;
std::string history;
#define CHECK_IS(got, wanted)                                                                                          \
    do {                                                                                                               \
        const long g = (got), w = (wanted);                                                                            \
        if (g != w && ++failures <= 30)                                                                                \
            printf("FAILED line %d: %s is %ld instead of %ld after%s\n", __LINE__, #got, g, w, history.c_str());       \
    } while (0)

long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }

struct Address {
    sockaddr_storage storage{};
    socklen_t length;
    explicit Address(int family) : length(family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6)) {
        storage.ss_family = static_cast<sa_family_t>(family);
        if (family == AF_INET) reinterpret_cast<sockaddr_in&>(storage).sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        else reinterpret_cast<sockaddr_in6&>(storage).sin6_addr = in6addr_loopback;
    }
    sockaddr* get() { return reinterpret_cast<sockaddr*>(&storage); }
    int port() const { return ntohs(reinterpret_cast<const sockaddr_in&>(storage).sin_port); }
};

uint32_t seed = 1;
int pick(int n) {
    seed = seed * 1664525 + 1013904223;
    return static_cast<int>((seed >> 16) % static_cast<uint32_t>(n));
}

long dissolve(int fd, socklen_t length = sizeof(sockaddr)) {
    sockaddr_storage nobody{};
    nobody.ss_family = AF_UNSPEC;
    return result(connect(fd, reinterpret_cast<sockaddr*>(&nobody), length));
}

constexpr int kSockets = 4;
struct Model {
    int fd = -1, peer = -1;
    std::deque<int> waiting;  // the packets, by number
};

void test_random(int family, int rounds) {
    history.clear();
    Model s[kSockets];
    int ports[kSockets], count = 0;
    Address at(family);
    const auto to = [&](int i) {
        Address a(family);
        reinterpret_cast<sockaddr_in&>(a.storage).sin_port = htons(static_cast<uint16_t>(ports[i]));
        return a;
    };
    for (int i = 0; i < kSockets; ++i) {
        // Bound to a port of their own, which Linux keeps then, too.
        for (int tries = 0; tries < 200; ++tries) {
            s[i].fd = socket(family, SOCK_DGRAM | SOCK_NONBLOCK, 0);
            ports[i] = 20000 + (getpid() * 7 + count++ * 37 + tries * 101) % 20000;
            Address a = to(i);
            if (!bind(s[i].fd, a.get(), a.length)) break;
            close(s[i].fd);
            s[i].fd = -1;
        }
        CHECK_IS(s[i].fd >= 0, 1);
    }
    int number = 0;
    const auto receive = [&](int i) {
        int value = -1;
        Address from(family);
        const long r = result(recvfrom(s[i].fd, &value, sizeof value, 0, from.get(), &from.length));
        return r == sizeof value ? value : static_cast<int>(r);
    };
    for (int round = 0; round < rounds && failures < 5; ++round) {
        const int i = pick(kSockets), j = pick(kSockets);
        Model& a = s[i];
        const std::string name = std::to_string(i);
        if (history.size() > 400) history = "..." + history.substr(history.size() - 300);
        switch (pick(6)) {
            case 0: {
                history += " connect(" + name + "," + std::to_string(j) + ")";
                Address b = to(j);
                CHECK_IS(result(connect(a.fd, b.get(), b.length)), 0);
                a.peer = j;
                break;
            }
            case 1:
                history += " dissolve(" + name + ")";
                CHECK_IS(dissolve(a.fd), 0);
                a.peer = -1;
                break;
            case 2:
            case 3: {
                const bool named = a.peer < 0 && pick(4);
                // Who is connected to another does not hear this one, and Linux
                // answers as for a closed port. That is not what this is about.
                const int target = named ? j : a.peer;
                if (target >= 0 && s[target].peer >= 0 && s[target].peer != i) break;
                history += (named ? " sendto(" : " send(") + name + (named ? "," + std::to_string(j) : "") + ")";
                Address b = to(j);
                ++number;
                const long r = named ? result(sendto(a.fd, &number, sizeof number, MSG_NOSIGNAL, b.get(), b.length)) : result(send(a.fd, &number, sizeof number, MSG_NOSIGNAL));
                if (!named && a.peer < 0) {
                    CHECK_IS(r == -EDESTADDRREQ || r == -ENOTCONN, 1);
                    break;
                }
                CHECK_IS(r, sizeof number);
                s[target].waiting.push_back(number);
                pollfd p{s[target].fd, POLLIN, 0};
                CHECK_IS(poll(&p, 1, 2000), 1);
                break;
            }
            default: {
                history += " recv(" + name + ")";
                const int want = a.waiting.empty() ? -EAGAIN : a.waiting.front();
                CHECK_IS(receive(i), want);
                if (!a.waiting.empty()) a.waiting.pop_front();
            }
        }
        Address peer(family), own(family);
        const long r = result(getpeername(a.fd, peer.get(), &peer.length));
        CHECK_IS(r, a.peer < 0 ? -ENOTCONN : 0);
        if (!r && a.peer >= 0) CHECK_IS(peer.port(), ports[a.peer]);
        CHECK_IS(result(getsockname(a.fd, own.get(), &own.length)), 0);
        CHECK_IS(own.port(), ports[i]);
    }
    for (Model& m : s) close(m.fd);
}

void test_refused(int family) {
    history = " test_refused";
    Address gone(family), at(family), nobody(family);
    int other = socket(family, SOCK_DGRAM, 0);
    CHECK_IS(result(bind(other, gone.get(), gone.length)), 0);
    getsockname(other, gone.get(), &gone.length);
    close(other);
    const int fd = socket(family, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    CHECK_IS(result(bind(fd, at.get(), at.length)), 0);
    char b[8];
    pollfd p{fd, POLLIN, 0};
    for (int i = 0; i < 3; ++i) {
        CHECK_IS(result(connect(fd, gone.get(), gone.length)), 0);
        CHECK_IS(result(send(fd, "x", 1, 0)), 1);
        CHECK_IS(poll(&p, 1, 2000), 1);
        CHECK_IS(result(recv(fd, b, sizeof b, 0)), -ECONNREFUSED);
        CHECK_IS(dissolve(fd), 0);
        // Not connected: nobody tells it.
        CHECK_IS(result(sendto(fd, "x", 1, 0, gone.get(), gone.length)), 1);
        CHECK_IS(poll(&p, 1, 50), 0);
        CHECK_IS(result(recv(fd, b, sizeof b, 0)), -EAGAIN);
    }
    close(fd);
}

void test_fresh(int family) {
    history = " test_fresh";
    const int fd = socket(family, SOCK_DGRAM, 0);
    for (const socklen_t length : {2, 8, 16, 28, 128}) CHECK_IS(dissolve(fd, length), 0);
    for (const socklen_t length : {0, 1}) CHECK_IS(dissolve(fd, length), -EINVAL);
    CHECK_IS(result(send(fd, "x", 1, 0)) < 0, 1);
    close(fd);
}

int run_test(int rounds) {
    for (const int family : {AF_INET, AF_INET6}) {
        const int probe = socket(family, SOCK_DGRAM, 0);
        Address at(family);
        const bool there = probe >= 0 && !bind(probe, at.get(), at.length);
        close(probe);
        if (!there) continue;
        test_fresh(family);
        test_refused(family);
        for (int i = 0; i < 10; ++i) test_random(family, rounds / 10);
    }
    printf("udp disconnect test: %d failures\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_udp_disconnect_test(int argc, const char** argv) {
    return run_test(argc > 1 && atoi(argv[argc - 1]) > 0 ? atoi(argv[argc - 1]) : 5000);
}

#ifndef __ANDROID__
int main(int argc, const char** argv) { return axrb_udp_disconnect_test(argc, argv); }
#endif
