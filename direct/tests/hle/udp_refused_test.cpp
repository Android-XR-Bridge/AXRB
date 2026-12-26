// UDP and a port where nobody listens: what a socket is told after it has sent
// there. Linux tells a connected socket ECONNREFUSED, once, and any other
// nothing. Runs as an arm64 library in the runtime and, for the reference, on
// Linux itself:
//   g++ -std=c++20 -O2 udp_refused_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

int failures = 0;
const char* family_name = "";
#define CHECK_IS(got, wanted)                                                                                          \
    do {                                                                                                               \
        const long g = (got), w = (wanted);                                                                            \
        if (g != w) {                                                                                                  \
            ++failures;                                                                                                \
            printf("FAILED line %d (%s): %s is %ld instead of %ld\n", __LINE__, family_name, #got, g, w);              \
        }                                                                                                              \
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
};

struct Socket {
    int fd;
    Address at;
    explicit Socket(int family) : fd(socket(family, SOCK_DGRAM, 0)), at(family) {
        CHECK_IS(result(bind(fd, at.get(), at.length)), 0);
        CHECK_IS(result(getsockname(fd, at.get(), &at.length)), 0);
        const timeval limit{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    }
    ~Socket() { close(fd); }
    long connect(Address& to) { return result(::connect(fd, to.get(), to.length)); }
    long send(const char* text) { return result(::send(fd, text, strlen(text), MSG_NOSIGNAL)); }
    long send(const char* text, Address& to) { return result(sendto(fd, text, strlen(text), MSG_NOSIGNAL, to.get(), to.length)); }
    long receive(int flags = 0) {
        char b[16];
        return result(recv(fd, b, sizeof b, flags));
    }
    int events(int ms) {
        pollfd p{fd, POLLIN, 0};
        return poll(&p, 1, ms) == 1 ? p.revents : 0;
    }
};

void test(int family) {
    family_name = family == AF_INET ? "IPv4" : "IPv6";
    Address nobody(family);
    {
        Socket gone(family);
        nobody = gone.at;
    }
    {
        // A server that answers a client that has left, and goes on.
        Socket server(family), client(family);
        for (int i = 0; i < 3; ++i) CHECK_IS(server.send("answer", nobody), 6);
        CHECK_IS(server.events(100), 0);
        CHECK_IS(server.receive(MSG_DONTWAIT), -EAGAIN);
        CHECK_IS(client.send("question", server.at), 8);
        CHECK_IS(server.receive(), 8);  // the first that comes, not an error
        CHECK_IS(server.receive(MSG_DONTWAIT), -EAGAIN);
        for (int i = 0; i < 3; ++i) {
            CHECK_IS(server.send("answer", nobody), 6);
            CHECK_IS(server.send("hello", client.at), 5);
            CHECK_IS(client.receive(), 5);
        }
    }
    {
        // A connected client: told once for what it has sent.
        Socket client(family), server(family);
        CHECK_IS(client.connect(nobody), 0);
        CHECK_IS(client.send("question"), 8);
        CHECK_IS(client.events(2000) != 0, 1);
        CHECK_IS(client.receive(), -ECONNREFUSED);
        CHECK_IS(client.receive(MSG_DONTWAIT), -EAGAIN);
        CHECK_IS(client.send("again"), 5);
        CHECK_IS(client.receive(), -ECONNREFUSED);  // a recv() that waits
        // The same socket, connected to somebody.
        CHECK_IS(client.connect(server.at), 0);
        CHECK_IS(client.send("question"), 8);
        CHECK_IS(server.receive(), 8);
        CHECK_IS(server.send("answer", client.at), 6);
        CHECK_IS(client.receive(), 6);
    }
}

int run_test() {
    test(AF_INET);
    const int v6 = socket(AF_INET6, SOCK_DGRAM, 0);
    Address own(AF_INET6);
    if (v6 >= 0 && bind(v6, own.get(), own.length) == 0) test(AF_INET6);
    if (v6 >= 0) close(v6);
    printf("udp refused test: %d failures\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_udp_refused_test() { return run_test(); }

#ifndef __ANDROID__
int main() { return run_test(); }
#endif
