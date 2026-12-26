// The addresses of sockets: getsockname() before bind(), and IPv6 sockets of UDP
// that are given a plain IPv4 address. Runs as an arm64 library in the runtime
// and, for the reference, on Linux itself:
//   g++ -std=c++20 -O2 socket_address_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <initializer_list>
#include <string>

namespace {

int failures = 0, checks = 0;
std::string what;
#define CHECK_IS(got, wanted)                                                                                          \
    do {                                                                                                               \
        const long g = (got), w = (wanted);                                                                            \
        ++checks;                                                                                                      \
        if (g != w && ++failures <= 40) printf("FAILED line %d: %s: %s is %ld instead of %ld\n", __LINE__, what.c_str(), #got, g, w); \
    } while (0)

long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }

sockaddr_in local(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = port;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

void test_names() {
    for (const int family : {AF_INET, AF_INET6})
        for (const int type : {SOCK_STREAM, SOCK_DGRAM}) {
            what = std::string(family == AF_INET ? "IPv4 " : "IPv6 ") + (type == SOCK_STREAM ? "TCP" : "UDP") + ", not bound";
            const int s = socket(family, type, 0);
            const socklen_t whole = family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
            for (const socklen_t room : {socklen_t{64}, whole, socklen_t{4}, socklen_t{0}}) {
                unsigned char name[64];
                memset(name, 0xEE, sizeof name);
                socklen_t length = room;
                CHECK_IS(result(getsockname(s, reinterpret_cast<sockaddr*>(name), &length)), 0);
                CHECK_IS(length, whole);
                for (socklen_t i = 0; i < sizeof name; ++i) CHECK_IS(name[i], i >= room || i >= whole ? 0xEE : i == 0 ? family : 0);
            }
            sockaddr_storage peer;
            socklen_t length = sizeof peer;
            CHECK_IS(result(getpeername(s, reinterpret_cast<sockaddr*>(&peer), &length)), -ENOTCONN);
            // The real name, once it has one.
            sockaddr_in6 v6{};
            v6.sin6_family = AF_INET6;
            v6.sin6_addr = in6addr_loopback;
            sockaddr_in v4 = local(0);
            CHECK_IS(result(bind(s, family == AF_INET ? reinterpret_cast<sockaddr*>(&v4) : reinterpret_cast<sockaddr*>(&v6), whole)), 0);
            sockaddr_in name{};  // (the port is at the same place in both)
            length = sizeof name;
            CHECK_IS(result(getsockname(s, reinterpret_cast<sockaddr*>(&name), &length)), 0);
            CHECK_IS(name.sin_port != 0, true);
            close(s);
        }
}

enum Way { kSendto, kSendmsg, kSendmmsg, kConnected, kWays };
constexpr const char* kWayNames[] = {"sendto", "sendmsg", "sendmmsg", "connect"};

long put(int s, Way way, sockaddr_in to) {
    char byte = static_cast<char>('a' + way);
    iovec part{&byte, 1};
    mmsghdr message{};
    message.msg_hdr.msg_name = &to;
    message.msg_hdr.msg_namelen = sizeof to;
    message.msg_hdr.msg_iov = &part;
    message.msg_hdr.msg_iovlen = 1;
    switch (way) {
        case kSendto: return result(sendto(s, &byte, 1, 0, reinterpret_cast<sockaddr*>(&to), sizeof to));
        case kSendmsg: return result(sendmsg(s, &message.msg_hdr, 0));
        case kSendmmsg: return result(sendmmsg(s, &message, 1, 0));
        default:
            if (const long r = result(connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to))) return r;
            return result(send(s, &byte, 1, 0));
    }
}

// An IPv6 socket on this PC's own address only: a port on all of them would make
// Windows' firewall ask. Mapped: ::ffff:127.0.0.1, which reaches IPv4, else ::1.
int local_ipv6(bool mapped) {
    const int s = socket(AF_INET6, SOCK_DGRAM, 0), only = !mapped;
    CHECK_IS(result(setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &only, sizeof only)), 0);
    sockaddr_in6 at{};
    at.sin6_family = AF_INET6;
    at.sin6_addr = in6addr_loopback;
    const in_addr v4 = local(0).sin_addr;
    if (mapped) {
        memset(&at.sin6_addr, 0, 10);
        memset(reinterpret_cast<char*>(&at.sin6_addr) + 10, 0xff, 2);
        memcpy(reinterpret_cast<char*>(&at.sin6_addr) + 12, &v4, 4);
    }
    CHECK_IS(result(bind(s, reinterpret_cast<sockaddr*>(&at), sizeof at)), 0);
    return s;
}

bool mapped(const sockaddr_in6& a, uint16_t port) {
    const sockaddr_in v4 = local(port);
    static const unsigned char kPrefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    return a.sin6_family == AF_INET6 && a.sin6_port == port && !memcmp(&a.sin6_addr, kPrefix, 12) &&
           !memcmp(reinterpret_cast<const char*>(&a.sin6_addr) + 12, &v4.sin_addr, 4);
}

void test_plain_ipv4() {
    const int receiver = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in to = local(0);
    socklen_t length = sizeof to;
    CHECK_IS(result(bind(receiver, reinterpret_cast<sockaddr*>(&to), length)), 0);
    getsockname(receiver, reinterpret_cast<sockaddr*>(&to), &length);
    for (int w = 0; w < kWays; ++w) {
        const Way way = static_cast<Way>(w);
        what = std::string("IPv6 UDP to an IPv4 address, ") + kWayNames[way];
        const int s = local_ipv6(true);
        CHECK_IS(put(s, way, to), 1);
        pollfd ready{receiver, POLLIN, 0}, answered{s, POLLIN, 0};
        CHECK_IS(poll(&ready, 1, 5000), 1);
        char byte = 0;
        sockaddr_in from{};
        length = sizeof from;
        CHECK_IS(result(recvfrom(receiver, &byte, 1, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &length)), 1);
        CHECK_IS(byte, 'a' + way);
        CHECK_IS(from.sin_family == AF_INET && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK), true);
        // The answer comes from the same peer, in the socket's own family.
        CHECK_IS(result(sendto(receiver, "?", 1, 0, reinterpret_cast<sockaddr*>(&from), sizeof from)), 1);
        CHECK_IS(poll(&answered, 1, 5000), 1);
        sockaddr_in6 peer{};
        length = sizeof peer;
        CHECK_IS(result(recvfrom(s, &byte, 1, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&peer), &length)), 1);
        CHECK_IS(length, sizeof peer);
        CHECK_IS(mapped(peer, to.sin_port), true);
        peer = {};
        length = sizeof peer;
        CHECK_IS(result(getpeername(s, reinterpret_cast<sockaddr*>(&peer), &length)), way == kConnected ? 0 : -ENOTCONN);
        if (way == kConnected) CHECK_IS(mapped(peer, to.sin_port), true);
        close(s);

        what = std::string("IPv6 alone, ") + kWayNames[way];
        const int only = local_ipv6(false);
        CHECK_IS(put(only, way, to) < 0, true);
        close(only);
        CHECK_IS(poll(&ready, 1, 20), 0);
    }
    what = "IPv4 UDP to an IPv6 address";
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    const sockaddr_in own = local(0);
    CHECK_IS(result(bind(s, reinterpret_cast<const sockaddr*>(&own), sizeof own)), 0);
    sockaddr_in6 v6{};
    v6.sin6_family = AF_INET6;
    v6.sin6_port = to.sin_port;
    v6.sin6_addr = in6addr_loopback;
    CHECK_IS(result(sendto(s, "x", 1, 0, reinterpret_cast<sockaddr*>(&v6), sizeof v6)), -EAFNOSUPPORT);
    close(s);
    close(receiver);
}

int run_test() {
    test_names();
    test_plain_ipv4();
    printf("socket address test: %d failures in %d checks\n", failures, checks);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_socket_address_test() { return run_test(); }

#ifndef __ANDROID__
int main() { return run_test(); }
#endif
