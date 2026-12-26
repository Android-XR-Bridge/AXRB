// getaddrinfo(): one entry for each kind of socket an address can be used with,
// in Android's order, for every combination of hints that needs no name server.
// What is wanted is worked out here the way bionic does it (libc/dns/net/
// getaddrinfo.c, explore[] and android_getaddrinfofornetcontext()). Runs as an
// arm64 library in the runtime and, for the reference, with bionic itself:
//   clang++ --target=aarch64-linux-android29 -static -std=c++20 address_info_test.cpp

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace {

int failures = 0, cases = 0;
// The runtime passes on the order of the host's addresses. glibc's, on a Linux
// host, differs in one case, and it takes ::ffff:a.b.c.d for an IPv4 address.
bool glibc = false;

struct Question {
    const char* node;
    const char* service;
    int flags, family, type, protocol;
    std::string text() const {
        char b[160];
        snprintf(b, sizeof b, "getaddrinfo(%s, %s, flags %x family %d type %d protocol %d)", node ? node : "NULL", service ? service : "NULL",
                 static_cast<unsigned>(flags), family, type, protocol);
        return b;
    }
};

std::string entry(int family, int type, int protocol, const void* address, int port, const char* name) {
    char ip[INET6_ADDRSTRLEN] = "", b[200];
    inet_ntop(family, address, ip, sizeof ip);
    snprintf(b, sizeof b, " [%d %d %d %s %d%s%s]", family, type, protocol, ip, port, name ? " " : "", name ? name : "");
    return b;
}

std::string entry(const addrinfo* a) {
    if (a->ai_family == AF_INET6) {
        auto* s = reinterpret_cast<const sockaddr_in6*>(a->ai_addr);
        return entry(a->ai_family, a->ai_socktype, a->ai_protocol, &s->sin6_addr, ntohs(s->sin6_port), a->ai_canonname) +
               (a->ai_addrlen == sizeof *s && s->sin6_family == AF_INET6 ? "" : " BAD ADDRESS");
    }
    auto* s = reinterpret_cast<const sockaddr_in*>(a->ai_addr);
    return entry(a->ai_family, a->ai_socktype, a->ai_protocol, &s->sin_addr, ntohs(s->sin_port), a->ai_canonname) +
           (a->ai_addrlen == sizeof *s && s->sin_family == AF_INET ? "" : " BAD ADDRESS");
}

int port_of(const char* service, int type) {
    if (!service) return 0;
    if (type == SOCK_RAW) return -1;
    if (service[0] >= '0' && service[0] <= '9') return atoi(service);
    if (!strcmp(service, "domain")) return 53;
    if (!strcmp(service, "ssh")) return 22;
    if (!strcmp(service, "tftp") && type == SOCK_DGRAM) return 69;
    return -1;
}

const struct {
    int type, protocol;
} kKinds[] = {{SOCK_DGRAM, IPPROTO_UDP}, {SOCK_STREAM, IPPROTO_TCP}, {SOCK_RAW, 0}};  // the last only if asked for

std::string wanted(const Question& q) {
    std::string out;
    const bool ipv4_first = glibc && !q.node && (q.flags & AI_PASSIVE);
    for (const int family : {ipv4_first ? AF_INET : AF_INET6, ipv4_first ? AF_INET6 : AF_INET}) {
        if (q.family && q.family != family) continue;
        for (const auto& kind : kKinds) {
            if (q.type != kind.type && (q.type || kind.type == SOCK_RAW)) continue;
            if (q.protocol && kind.protocol && q.protocol != kind.protocol) continue;
            const int port = port_of(q.service, kind.type);
            if (port < 0) continue;
            uint8_t address[16];
            const char* node = q.node;
            if (!node) {
                const bool passive = q.flags & AI_PASSIVE;
                node = family == AF_INET6 ? passive ? "::" : "::1" : passive ? "0.0.0.0" : "127.0.0.1";
            }
            if (glibc && q.family == AF_INET && !strncmp(node, "::ffff:", 7)) node += 7;
            if (inet_pton(family, node, address) != 1) continue;
            out += entry(family, kind.type, kind.protocol ? kind.protocol : q.protocol, address, port, q.node && (q.flags & AI_CANONNAME) ? q.node : nullptr);
        }
    }
    return out;
}

std::string given(const Question& q) {
    addrinfo hints{}, *list = nullptr;
    hints.ai_flags = q.flags;
    hints.ai_family = q.family;
    hints.ai_socktype = q.type;
    hints.ai_protocol = q.protocol;
    const int error = getaddrinfo(q.node, q.service, &hints, &list);
    if (error) return "";
    std::string out;
    for (const addrinfo* a = list; a; a = a->ai_next) out += entry(a);
    freeaddrinfo(list);
    return out;
}

void test_all(bool print) {
    int shown = 0;
    for (const char* node : {static_cast<const char*>(nullptr), "127.0.0.1", "192.0.2.7", "0.0.0.0", "::1", "::", "2001:db8::7", "::ffff:192.0.2.7"})
        for (const char* service : {static_cast<const char*>(nullptr), "0", "80", "65535", "domain", "ssh", "tftp"})
            for (const int family : {AF_UNSPEC, AF_INET, AF_INET6})
                for (const int type : {0, SOCK_STREAM, SOCK_DGRAM, SOCK_RAW})
                    for (const int protocol : {0, static_cast<int>(IPPROTO_TCP), static_cast<int>(IPPROTO_UDP)})
                        for (const int flags : {0, AI_PASSIVE, AI_CANONNAME, AI_NUMERICHOST, AI_NUMERICSERV, AI_NUMERICHOST | AI_NUMERICSERV, AI_ADDRCONFIG}) {
                            if (!node && !service) continue;
                            if ((type == SOCK_STREAM && protocol == IPPROTO_UDP) || (type == SOCK_DGRAM && protocol == IPPROTO_TCP)) continue;
                            if (type == SOCK_RAW && (protocol || service)) continue;  // (Android wants no service then)
                            // Android has "ssh" for UDP, too, and "tftp" for UDP alone, where others have it for TCP.
                            const bool tcp = type == SOCK_STREAM || protocol == IPPROTO_TCP;
                            if (service && ((!strcmp(service, "ssh") && !tcp) || (!strcmp(service, "tftp") && tcp))) continue;
                            if ((flags & AI_NUMERICSERV) && service && !(service[0] >= '0' && service[0] <= '9')) continue;
                            if ((flags & AI_CANONNAME) && !node) continue;
                            const Question q{node, service, flags, family, type, protocol};
                            const std::string w = wanted(q), g = given(q);
                            ++cases;
                            if (w == g) continue;
                            if (++failures && ++shown > (print ? 100000 : 40)) continue;
                            printf("FAILED %s\n   gives %s\n   wanted%s\n", q.text().c_str(), g.empty() ? " nothing" : g.c_str(), w.empty() ? " nothing" : w.c_str());
                        }
}

int run_test(bool print) {
    glibc = given({nullptr, "0", AI_PASSIVE, 0, SOCK_STREAM, 0}).starts_with(" [2 ");
    test_all(print);
    printf("address info test: %d failures in %d cases\n", failures, cases);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_address_info_test(int argc, const char** argv) {
    return run_test(argc > 1 && !strcmp(argv[argc - 1], "--all"));
}

int main(int argc, const char** argv) { return axrb_address_info_test(argc, argv); }
