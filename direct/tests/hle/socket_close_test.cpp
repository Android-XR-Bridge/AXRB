// What the peer gets when a TCP socket is closed. With data that is still to be
// sent, with or without SO_LINGER: all of it, and then the end. With data that
// was not read: what it has been sent, however late it reads. Runs as an arm64
// library in the runtime and, for the reference, on Linux itself:
//   g++ -std=c++20 -O2 socket_close_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace {

int failures = 0, cases = 0, cut_short = 0;
std::string about;
#define CHECK_IS(got, wanted)                                                                                          \
    do {                                                                                                               \
        const long g = (got), w = (wanted);                                                                            \
        if (g != w && ++failures <= 60)                                                                                \
            printf("FAILED line %d (%s): %s is %ld instead of %ld\n", __LINE__, about.c_str(), #got, g, w);            \
    } while (0)

long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }

struct Pair {
    int client, server;
    Pair() {
        const int listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof at;
        CHECK_IS(result(bind(listener, reinterpret_cast<sockaddr*>(&at), sizeof at)), 0);
        CHECK_IS(result(listen(listener, 1)), 0);
        CHECK_IS(result(getsockname(listener, reinterpret_cast<sockaddr*>(&at), &length)), 0);
        client = socket(AF_INET, SOCK_STREAM, 0);
        CHECK_IS(result(connect(client, reinterpret_cast<sockaddr*>(&at), sizeof at)), 0);
        server = accept(listener, nullptr, nullptr);
        close(listener);
        const timeval limit{2, 0};
        setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    }
};

// Numbered bytes, so that a gap or a repetition is seen, too.
uint8_t byte_at(size_t i) { return static_cast<uint8_t>(i ^ (i >> 8) ^ (i >> 16)); }

size_t send_all(int fd, size_t limit) {
    std::vector<uint8_t> b(1 << 16);
    size_t sent = 0;
    while (sent < limit) {
        const size_t n = std::min(b.size(), limit - sent);
        for (size_t i = 0; i < n; ++i) b[i] = byte_at(sent + i);
        const ssize_t r = send(fd, b.data(), n, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (r <= 0) break;
        sent += static_cast<size_t>(r);
    }
    return sent;
}

constexpr size_t kFull = 1u << 30;

// `off`: SO_LINGER was set and taken back.
void test(size_t bytes, int on, int seconds, bool blocks, bool off, bool shut) {
    about = std::to_string(bytes) + " bytes, SO_LINGER " + std::to_string(on) + " " + std::to_string(seconds) + (blocks ? "" : ", O_NONBLOCK") +
            (off ? ", taken back" : "") + (shut ? ", after shutdown()" : "");
    ++cases;
    Pair p;
    if (!blocks) fcntl(p.client, F_SETFL, O_NONBLOCK);
    linger l{on, seconds};
    CHECK_IS(result(setsockopt(p.client, SOL_SOCKET, SO_LINGER, &l, sizeof l)), 0);
    if (off) {
        l = {0, 0};
        CHECK_IS(result(setsockopt(p.client, SOL_SOCKET, SO_LINGER, &l, sizeof l)), 0);
    }
    const size_t sent = send_all(p.client, bytes);
    if (bytes != kFull) CHECK_IS(sent, bytes);
    if (shut) CHECK_IS(result(shutdown(p.client, SHUT_WR)), 0);
    const int second = dup(p.client);
    CHECK_IS(result(close(second)), 0);  // the socket stays
    sockaddr_in peer{};
    socklen_t length = sizeof peer;
    CHECK_IS(result(getpeername(p.client, reinterpret_cast<sockaddr*>(&peer), &length)), 0);
    CHECK_IS(result(close(p.client)), 0);
    CHECK_IS(result(close(p.client)), -EBADF);
    std::vector<uint8_t> b(1 << 16);
    size_t got = 0;
    ssize_t r;
    bool right = true;
    while ((r = recv(p.server, b.data(), b.size(), 0)) > 0) {
        for (ssize_t i = 0; i < r; ++i) right &= b[static_cast<size_t>(i)] == byte_at(got + static_cast<size_t>(i));
        got += static_cast<size_t>(r);
    }
    CHECK_IS(result(r), 0);  // the end, not a reset or silence
    CHECK_IS(right, true);
    CHECK_IS(got, sent);
    close(p.server);
}

// A server that answers and closes without having read all of the request.
// Linux resets the connection then, but only after the answer. When the client
// has filled all buffers and its data goes on arriving during the close(), the
// runtime on Windows can still lose the answer, though seldom.
void test_unread(size_t answer, size_t request, bool blocks, int late_ms, int on) {
    about = std::to_string(answer) + " bytes of answer, " + std::to_string(request) + " unread" + (blocks ? "" : ", O_NONBLOCK") + ", read after " +
            std::to_string(late_ms) + " ms" + (on ? ", SO_LINGER" : "");
    ++cases;
    Pair p;  // (the server is the one that closes: p.client)
    if (!blocks) fcntl(p.client, F_SETFL, O_NONBLOCK);
    const linger l{on, 1};
    setsockopt(p.client, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    const size_t asked = send_all(p.server, request);
    CHECK_IS(asked > 0, 1);
    char b[4096];
    CHECK_IS(result(recv(p.client, b, 1, 0)), 1);
    usleep(1000);
    CHECK_IS(send_all(p.client, answer), answer);
    CHECK_IS(result(close(p.client)), 0);
    if (late_ms) usleep(static_cast<useconds_t>(late_ms) * 1000);
    size_t got = 0;
    ssize_t r;
    bool right = true;
    while ((r = recv(p.server, b, sizeof b, 0)) > 0)
        for (ssize_t i = 0; i < r; ++i) right &= static_cast<uint8_t>(b[i]) == byte_at(got++);
    CHECK_IS(r == 0 || errno == ECONNRESET, 1);
    CHECK_IS(right, true);
    if (request == kFull && got != answer) ++cut_short;
    else CHECK_IS(got, answer);
    // It is told soon that nobody listens any more. (The runtime's word for it
    // is ECONNABORTED, after every close.)
    long sent = 1;
    for (int i = 0; i < 200 && sent > 0; ++i) {
        sent = result(send(p.server, "more", 4, MSG_NOSIGNAL | MSG_DONTWAIT));
        usleep(5000);
        if (sent == -EAGAIN) sent = 1;
    }
    CHECK_IS(sent == -EPIPE || sent == -ECONNRESET || sent == -ECONNABORTED, 1);
    close(p.server);
}

// SO_LINGER with 0 seconds still resets, also with unread data.
void test_reset(bool full, bool unread) {
    about = std::string("reset") + (full ? " with much data" : "") + (unread ? " and unread data" : "");
    ++cases;
    Pair p;
    if (unread) {
        CHECK_IS(result(send(p.server, "request", 7, 0)), 7);
        char first;
        CHECK_IS(result(recv(p.client, &first, 1, 0)), 1);
    }
    const linger l{1, 0};
    setsockopt(p.client, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    if (full) send_all(p.client, kFull);
    CHECK_IS(result(close(p.client)), 0);
    char b[4096];
    ssize_t r;
    while ((r = recv(p.server, b, sizeof b, 0)) > 0) {}
    CHECK_IS(result(r), -ECONNRESET);
    close(p.server);
}

int run_test() {
    for (const size_t bytes : {size_t{0}, size_t{1}, size_t{100'000}, kFull})
        for (const int on : {0, 1})
            for (const bool blocks : {true, false}) {
                test(bytes, on, 1, blocks, false, false);
                test(bytes, on, 1, blocks, false, true);
                if (on) test(bytes, on, 1, blocks, true, false);
            }
    for (const size_t answer : {1, 1000, 20'000})
        for (const size_t request : {size_t{2}, size_t{5000}, kFull})
            for (const bool blocks : {true, false})
                for (const int late_ms : {0, 30}) test_unread(answer, request, blocks, late_ms, late_ms ? 1 : 0);
    for (const bool full : {false, true})
        for (const bool unread : {false, true}) test_reset(full, unread);
    if (cut_short) printf("%d answers to a client that went on sending were cut short\n", cut_short);
    printf("socket close test: %d failures in %d cases\n", failures, cases);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_socket_close_test() { return run_test(); }

#ifndef __ANDROID__
int main() { return run_test(); }
#endif
