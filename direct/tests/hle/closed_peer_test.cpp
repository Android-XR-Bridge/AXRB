// Writing to a socket or pipe whose other side is gone: EPIPE, and an app lives
// on, because ART blocks SIGPIPE in the main thread and so in all of them. Runs
// as an arm64 library in the runtime and, for the reference, on Linux itself:
//   g++ -std=c++20 -O2 -pthread closed_peer_test.cpp && ./a.out

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include <initializer_list>

namespace {

int failures = 0, checks = 0;
const char* what = "";
#define CHECK_IS(got, wanted)                                                                             \
    do {                                                                                                  \
        const long g = (got), w = (wanted);                                                               \
        ++checks;                                                                                         \
        if (g != w && ++failures <= 40) printf("FAILED line %d: %s: %s is %ld instead of %ld\n", __LINE__, what, #got, g, w); \
    } while (0)

long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }

int events(int fd, int wanted, int ms) {
    pollfd p{fd, static_cast<short>(wanted), 0};
    return poll(&p, 1, ms) == 1 ? p.revents : 0;
}

bool blocked() {
    sigset_t now;
    sigemptyset(&now);
    pthread_sigmask(SIG_SETMASK, nullptr, &now);
    return sigismember(&now, SIGPIPE) == 1;
}
bool waiting() {
    sigset_t now;
    sigemptyset(&now);
    sigpending(&now);
    return sigismember(&now, SIGPIPE) == 1;
}

// Takes a waiting SIGPIPE away; how many there were.
int take_signal() {
    sigset_t pipe;
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    const timespec at_once{};
    int count = 0;
    while (sigtimedwait(&pipe, nullptr, &at_once) == SIGPIPE) ++count;
    return count;
}

// A connection over 127.0.0.1.
void connection(int& mine, int& peer) {
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    socklen_t length = sizeof at;
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK_IS(bind(server, reinterpret_cast<sockaddr*>(&at), length), 0);
    CHECK_IS(listen(server, 1), 0);
    getsockname(server, reinterpret_cast<sockaddr*>(&at), &length);
    mine = socket(AF_INET, SOCK_STREAM, 0);
    CHECK_IS(result(connect(mine, reinterpret_cast<sockaddr*>(&at), length)), 0);
    peer = accept(server, nullptr, nullptr);
    close(server);
}

enum Call { kSend, kSendto, kSendmsg, kWrite, kWritev, kCalls };
constexpr const char* kNames[] = {"send", "sendto", "sendmsg", "write", "writev"};
bool takes_flags(int call) { return call <= kSendmsg; }

long put(int fd, int call, int flags) {
    char byte = 'x';
    iovec part{&byte, 1};
    msghdr message{};
    message.msg_iov = &part;
    message.msg_iovlen = 1;
    switch (call) {
        case kSend: return result(send(fd, &byte, 1, flags));
        case kSendto: return result(sendto(fd, &byte, 1, flags, nullptr, 0));
        case kSendmsg: return result(sendmsg(fd, &message, flags));
        case kWrite: return result(write(fd, &byte, 1));
        default: return result(writev(fd, &part, 1));
    }
}

// The peer has closed: the first byte is still sent, and answered with a reset.
void test_closed(int call, bool blocks, bool silent) {
    char name[80];
    snprintf(name, sizeof name, "%s after the peer's close, %s%s", kNames[call], blocks ? "blocking" : "non-blocking", silent ? ", MSG_NOSIGNAL" : "");
    what = name;
    int mine, peer;
    connection(mine, peer);
    if (!blocks) fcntl(mine, F_SETFL, O_NONBLOCK);
    close(peer);
    CHECK_IS(events(mine, POLLIN, 5000) & POLLIN, POLLIN);
    CHECK_IS(put(mine, call, silent ? MSG_NOSIGNAL : 0), 1);
    CHECK_IS(events(mine, 0, 5000) & POLLHUP, POLLHUP);  // the reset
    CHECK_IS(waiting(), false);
    for (int i = 0; i < 3; ++i) CHECK_IS(put(mine, call, silent ? MSG_NOSIGNAL : 0), -EPIPE);
    CHECK_IS(take_signal(), silent ? 0 : 1);  // one, however often it was sent
    char byte;
    CHECK_IS(result(recv(mine, &byte, 1, 0)), 0);
    CHECK_IS(put(mine, call, silent ? MSG_NOSIGNAL : 0), -EPIPE);
    CHECK_IS(take_signal(), silent ? 0 : 1);
    close(mine);
}

// A reset out of the blue is another error.
void test_reset() {
    what = "reset";
    int mine, peer;
    connection(mine, peer);
    const linger now{1, 0};
    setsockopt(peer, SOL_SOCKET, SO_LINGER, &now, sizeof now);
    close(peer);
    CHECK_IS(events(mine, 0, 5000) & POLLHUP, POLLHUP);
    CHECK_IS(put(mine, kSend, 0), -ECONNRESET);
    CHECK_IS(take_signal(), 0);
    close(mine);
}

// `fd`: something whose other side is gone for certain.
void test_gone(const char* name, int fd, bool socket) {
    what = name;
    for (int call = socket ? kSend : kWrite; call < kCalls; ++call) {
        CHECK_IS(put(fd, call, 0), -EPIPE);
        CHECK_IS(take_signal(), 1);
        if (!socket || !takes_flags(call)) continue;
        CHECK_IS(put(fd, call, MSG_NOSIGNAL), -EPIPE);
        CHECK_IS(take_signal(), 0);
    }
    close(fd);
}

void test_all() {
    what = "the thread's mask";
    CHECK_IS(blocked(), true);
    for (int call = 0; call < kCalls; ++call)
        for (const bool blocks : {true, false})
            for (const bool silent : {false, true})
                if (!silent || takes_flags(call)) test_closed(call, blocks, silent);
    test_reset();
    int mine, peer, ends[2];
    connection(mine, peer);
    shutdown(mine, SHUT_WR);
    test_gone("the socket's own shutdown", mine, true);
    close(peer);
    CHECK_IS(pipe(ends), 0);
    close(ends[0]);
    test_gone("a pipe without a reader", ends[1], false);
}

int run_test() {
    test_all();
    pthread_t thread;
    pthread_create(&thread, nullptr, [](void*) -> void* {
        test_all();
        return nullptr;
    }, nullptr);
    pthread_join(thread, nullptr);
    printf("closed peer test: %d failures in %d checks\n", failures, checks);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_closed_peer_test() { return run_test(); }

#ifndef __ANDROID__
int main() {
    sigset_t pipe;  // as ART's Runtime::BlockSignals()
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe, nullptr);
    return run_test();
}
#endif
