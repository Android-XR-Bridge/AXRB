// IPv6 sockets also speak IPv4 (as ::ffff:a.b.c.d) unless IPV6_V6ONLY is set:
// which client reaches which server, for every kind of address on both sides,
// and what they are told about each other. Runs as an arm64 library in the
// runtime and, for the reference, on Linux itself:
//   g++ -std=c++20 -O2 dual_stack_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0, cases = 0;
std::string about;
#define CHECK_IS(got, wanted)                                                                                          \
    do {                                                                                                               \
        const auto g = (got);                                                                                          \
        const decltype(g) w = (wanted);                                                                                \
        if (g != w) fail(__LINE__, #got, text(g), text(w));                                                            \
    } while (0)

std::string text(long v) { return std::to_string(v); }
std::string text(const std::string& v) { return "\"" + v + "\""; }
void fail(int line, const char* what, const std::string& got, const std::string& wanted) {
    if (++failures <= 60) printf("FAILED line %d (%s): %s is %s instead of %s\n", line, about.c_str(), what, got.c_str(), wanted.c_str());
}
long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }

struct Address {
    sockaddr_storage storage{};
    socklen_t length = sizeof storage;
    Address() = default;
    Address(const char* ip, int port) {
        if (strchr(ip, ':')) {
            auto& a = reinterpret_cast<sockaddr_in6&>(storage);
            a.sin6_family = AF_INET6;
            a.sin6_port = htons(static_cast<uint16_t>(port));
            inet_pton(AF_INET6, ip, &a.sin6_addr);
            length = sizeof a;
        } else {
            auto& a = reinterpret_cast<sockaddr_in&>(storage);
            a.sin_family = AF_INET;
            a.sin_port = htons(static_cast<uint16_t>(port));
            inet_pton(AF_INET, ip, &a.sin_addr);
            length = sizeof a;
        }
    }
    sockaddr* get() { return reinterpret_cast<sockaddr*>(&storage); }
    int port() const { return ntohs(reinterpret_cast<const sockaddr_in&>(storage).sin_port); }  // (the same place in both)
    std::string ip() const {
        char b[INET6_ADDRSTRLEN] = "?";
        if (storage.ss_family == AF_INET6 && length == sizeof(sockaddr_in6)) inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6&>(storage).sin6_addr, b, sizeof b);
        if (storage.ss_family == AF_INET && length == sizeof(sockaddr_in)) inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in&>(storage).sin_addr, b, sizeof b);
        return b;
    }
};

struct Socket {
    int fd;
    explicit Socket(int f) : fd(f) {}
    Socket(int family, int type, int only = -1) : fd(socket(family, type, 0)) {
        if (only >= 0) CHECK_IS(set_only(only), 0);
    }
    ~Socket() {
        if (fd >= 0) close(fd);
    }
    Socket(const Socket&) = delete;
    long set_only(int value) { return result(setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &value, sizeof value)); }
    int only() {
        int value = -7;
        socklen_t n = sizeof value;
        getsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &value, &n);
        return value;
    }
    Address own() {
        Address a;
        getsockname(fd, a.get(), &a.length);
        return a;
    }
    std::string peer() {
        Address a;
        return getpeername(fd, a.get(), &a.length) ? "none" : a.ip();
    }
    long listen_at(const char* ip, int port, int type) {
        Address a(ip, port);
        if (bind(fd, a.get(), a.length)) return result(-1);
        return type == SOCK_STREAM ? result(listen(fd, 32)) : 0;
    }
    bool readable(int ms) {
        pollfd p{fd, POLLIN, 0};
        return poll(&p, 1, ms) == 1 && (p.revents & POLLIN);
    }
};

bool is_six(const std::string& ip) { return ip.find(':') != std::string::npos; }
bool is_mapped(const std::string& ip) { return ip.starts_with("::ffff:"); }
std::string bare(const std::string& ip) { return is_mapped(ip) ? ip.substr(7) : ip; }
// How a socket of the family of `ip` names the address `other`.
std::string as_seen_by(const std::string& ip, const std::string& other) { return is_six(ip) && !is_six(other) ? "::ffff:" + other : other; }

// Whether a server (bound to `server`, IPV6_V6ONLY `only`) gets a client that
// goes to `to`.
bool reaches(const std::string& server, bool only, const std::string& to) {
    const bool client_v4 = !is_six(bare(to));
    if (server == "::") return !client_v4 || !only;
    if (server == "0.0.0.0") return client_v4;
    return bare(server) == bare(to);
}

const char* const kClients[] = {"127.0.0.1", "::ffff:127.0.0.1", "::1"};

void test_reach(const char* at, int type, int only) {
    about = std::string(type == SOCK_STREAM ? "TCP" : "UDP") + " server at " + at + (only < 0 ? "" : only ? " with V6ONLY" : " without V6ONLY");
    ++cases;
    Socket server(is_six(at) ? AF_INET6 : AF_INET, type, only);
    if (only > 0 && is_mapped(at)) return;
    CHECK_IS(server.listen_at(at, 0, type), 0);
    const Address own = server.own();
    CHECK_IS(own.ip(), std::string(at));
    if (at == std::string("::") || only > 0) CHECK_IS(server.only(), only > 0 ? 1 : 0);
    const std::string server_name = about;
    for (const std::string to : kClients) {
        about = server_name + ", client goes to " + to;
        ++cases;
        const bool wanted = reaches(at, only > 0, to);
        Address address(to.c_str(), own.port());
        Socket client(is_six(to) ? AF_INET6 : AF_INET, type);
        fcntl(client.fd, F_SETFL, O_NONBLOCK);
        const long r = result(connect(client.fd, address.get(), address.length));
        if (type == SOCK_DGRAM) CHECK_IS(r, 0);
        else if (r && r != -EINPROGRESS) CHECK_IS(r, wanted ? 0 : -ECONNREFUSED);
        if (type == SOCK_DGRAM) CHECK_IS(result(send(client.fd, "question", 8, MSG_NOSIGNAL)), 8);
        CHECK_IS(server.readable(wanted ? 2000 : 30), wanted);
        if (!wanted || !server.readable(0)) continue;
        const std::string seen = as_seen_by(at, bare(to));
        char b[16];
        Address from;
        if (type == SOCK_DGRAM) {
            CHECK_IS(result(recvfrom(server.fd, b, sizeof b, 0, from.get(), &from.length)), 8);
            CHECK_IS(from.ip(), seen);
            CHECK_IS(from.port(), client.own().port());
            CHECK_IS(result(sendto(server.fd, "answer", 6, 0, from.get(), from.length)), 6);
        } else {
            Socket connection(accept(server.fd, from.get(), &from.length));
            CHECK_IS(from.ip(), seen);
            CHECK_IS(from.port(), client.own().port());
            CHECK_IS(connection.own().ip(), seen);
            CHECK_IS(connection.peer(), seen);
            CHECK_IS(result(send(connection.fd, "answer", 6, 0)), 6);
            pollfd p{client.fd, POLLOUT, 0};
            CHECK_IS(poll(&p, 1, 2000), 1);
        }
        CHECK_IS(client.readable(2000), true);
        CHECK_IS(result(recv(client.fd, b, sizeof b, 0)), 6);
        CHECK_IS(client.peer(), to);
        CHECK_IS(client.own().ip(), to);
    }
}

// Two servers with one port, each for a family: each gets its own clients.
void test_two(int type, bool six_first) {
    about = std::string(type == SOCK_STREAM ? "TCP" : "UDP") + " servers of both families, " + (six_first ? "IPv6" : "IPv4") + " first";
    ++cases;
    Socket six(AF_INET6, type, 1), four(AF_INET, type);
    Socket &first = six_first ? six : four, &second = six_first ? four : six;
    CHECK_IS(first.listen_at(six_first ? "::" : "0.0.0.0", 0, type), 0);
    const int port = first.own().port();
    CHECK_IS(second.listen_at(six_first ? "0.0.0.0" : "::", port, type), 0);
    for (const std::string to : kClients) {
        Address address(to.c_str(), port);
        Socket client(is_six(to) ? AF_INET6 : AF_INET, type);
        CHECK_IS(result(connect(client.fd, address.get(), address.length)), 0);
        if (type == SOCK_DGRAM) CHECK_IS(result(send(client.fd, "x", 1, 0)), 1);
        Socket &right = to == "::1" ? six : four, &wrong = to == "::1" ? four : six;
        CHECK_IS(right.readable(2000), true);
        CHECK_IS(wrong.readable(0), false);
        char b[4];
        if (type == SOCK_DGRAM) recv(right.fd, b, sizeof b, MSG_DONTWAIT);
        else if (right.readable(0)) Socket(accept(right.fd, nullptr, nullptr));
    }
}

// An unconnected IPv6 socket that sends to both families.
void test_sendto() {
    about = "sendto()";
    ++cases;
    Socket four(AF_INET, SOCK_DGRAM), six(AF_INET6, SOCK_DGRAM), sender(AF_INET6, SOCK_DGRAM), narrow(AF_INET6, SOCK_DGRAM, 1);
    CHECK_IS(four.listen_at("127.0.0.1", 0, SOCK_DGRAM), 0);
    CHECK_IS(six.listen_at("::1", 0, SOCK_DGRAM), 0);
    Address to_four("::ffff:127.0.0.1", four.own().port()), to_six("::1", six.own().port());
    char b[8];
    for (int i = 0; i < 3; ++i) {
        CHECK_IS(result(sendto(sender.fd, "four", 4, 0, to_four.get(), to_four.length)), 4);
        CHECK_IS(result(sendto(sender.fd, "six", 3, 0, to_six.get(), to_six.length)), 3);
        CHECK_IS(four.readable(2000), true);
        CHECK_IS(result(recv(four.fd, b, sizeof b, MSG_DONTWAIT)), 4);
        CHECK_IS(six.readable(2000), true);
        CHECK_IS(result(recv(six.fd, b, sizeof b, MSG_DONTWAIT)), 3);
    }
    CHECK_IS(result(sendto(narrow.fd, "four", 4, 0, to_four.get(), to_four.length)) < 0, true);
}

void test_option() {
    for (const int type : {SOCK_STREAM, SOCK_DGRAM}) {
        about = "the option";
        ++cases;
        Socket s(AF_INET6, type);
        CHECK_IS(s.only(), 0);
        for (const int value : {1, 0, 1, 1, 0}) {
            CHECK_IS(s.set_only(value), 0);
            CHECK_IS(s.only(), value);
        }
        CHECK_IS(s.listen_at("::", 0, type), 0);
        CHECK_IS(s.set_only(1), -EINVAL);  // too late
        CHECK_IS(s.only(), 0);
    }
}

int run_test() {
    {
        Socket six(AF_INET6, SOCK_STREAM);
        if (six.fd < 0 || six.listen_at("::1", 0, SOCK_STREAM)) {
            printf("dual stack test: 0 failures (this machine has no IPv6)\n");
            return 0;
        }
    }
    test_option();
    for (const int type : {SOCK_STREAM, SOCK_DGRAM}) {
        for (const char* at : {"::", "::1", "::ffff:127.0.0.1", "0.0.0.0", "127.0.0.1"})
            for (const int only : {-1, 0, 1})
                if (only < 0 || is_six(at)) test_reach(at, type, only);
        test_two(type, true);
        test_two(type, false);
    }
    test_sendto();
    printf("dual stack test: %d failures in %d cases\n", failures, cases);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_dual_stack_test() { return run_test(); }

#ifndef __ANDROID__
int main() { return run_test(); }
#endif
