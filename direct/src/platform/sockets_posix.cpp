// sockets.h on macOS and Linux. One thread watches all sockets, with kqueue
// or epoll, edge-triggered: a guest thread that waits has looked at the
// socket after it asked to be woken, so only changes matter.

#include "sockets.h"

#include "../linux.h"
#include "../linux_sockets.h"
#include "../log.h"
#include "os.h"

#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/event.h>
#else
#include <sys/epoll.h>
#endif

#include <algorithm>
#include <map>
#include <mutex>
#include <vector>

namespace axrb::os {
using namespace linux_abi;

void sockets_init() {}

int64_t socket_errno() { return socket_errno(errno); }

int64_t socket_errno(int error) {
    if (error == EWOULDBLOCK) return -EAGAIN_;
    switch (error) {
        case EAGAIN: return -EAGAIN_;
        case EINPROGRESS: return -EINPROGRESS_;
        case EALREADY: return -EALREADY_;
        case ENOTSOCK: return -ENOTSOCK_;
        case EDESTADDRREQ: return -EDESTADDRREQ_;
        case EMSGSIZE: return -EMSGSIZE_;
        case EPROTOTYPE: return -EPROTOTYPE_;
        case ENOPROTOOPT: return -ENOPROTOOPT_;
        case EPROTONOSUPPORT: return -EPROTONOSUPPORT_;
        case EOPNOTSUPP: return -EOPNOTSUPP_;
        case EAFNOSUPPORT: return -EAFNOSUPPORT_;
        case EADDRINUSE: return -EADDRINUSE_;
        case EADDRNOTAVAIL: return -EADDRNOTAVAIL_;
        case ENETDOWN: return -ENETDOWN_;
        case ENETUNREACH: return -ENETUNREACH_;
        case ECONNABORTED: return -ECONNABORTED_;
        case ECONNRESET: return -ECONNRESET_;
        case ENOBUFS: return -ENOBUFS_;
        case EISCONN: return -EISCONN_;
        case ENOTCONN: return -ENOTCONN_;
        case EPIPE: return -EPIPE_;
        case ETIMEDOUT: return -ETIMEDOUT_;
        case ECONNREFUSED: return -ECONNREFUSED_;
        case EHOSTDOWN:
        case EHOSTUNREACH: return -EHOSTUNREACH_;
        case EINVAL: return -EINVAL_;
        case EFAULT: return -EFAULT_;
        case EINTR: return -EINTR_;
        case EPERM:
        case EACCES: return -EACCES_;
        case EMFILE:
        case ENFILE: return -EMFILE_;
        default: return -EIO_;
    }
}

namespace {

int prepare(int fd) {
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
#ifdef __APPLE__
    // EPIPE instead of the signal; Linux has a flag for each send.
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    return fd;
}

std::vector<iovec> vectors_of(const SocketBuffer* buffers, size_t count) {
    std::vector<iovec> out;
    for (size_t i = 0; i < count; ++i) out.push_back({buffers[i].data, std::min<size_t>(buffers[i].bytes, 0x7fffffff)});
    return out;
}

}  // namespace

int64_t socket_open(int family, int type, int protocol, Socket& out) {
    out = ::socket(family, type, protocol);
    if (out < 0) return socket_errno();
    prepare(out);
    return 0;
}

int64_t socket_accept(Socket listener, Socket& out, sockaddr_storage& from, AddressLength& from_length) {
    do {
        from_length = sizeof from;
        out = ::accept(listener, reinterpret_cast<sockaddr*>(&from), &from_length);
    } while (out < 0 && errno == EINTR);
    if (out < 0) return socket_errno();
    prepare(out);
    return 0;
}

void socket_close(Socket socket) { ::close(socket); }

int64_t socket_disconnect(Socket socket, int) {
    sockaddr nobody{};
    nobody.sa_family = AF_UNSPEC;
    // (macOS does it, and complains.)
    return ::connect(socket, &nobody, sizeof nobody) == 0 || errno == EAFNOSUPPORT ? 0 : socket_errno();
}
void socket_connect_failed([[maybe_unused]] Socket socket) {
#ifndef __APPLE__
    sockaddr nobody{};
    nobody.sa_family = AF_UNSPEC;
    ::connect(socket, &nobody, sizeof nobody);
#endif
}

int64_t socket_connect(Socket socket, const sockaddr* to, AddressLength length) {
    if (::connect(socket, to, length) == 0) return 0;
    return errno == EINTR ? -EINPROGRESS_ : socket_errno();  // interrupted: it goes on by itself
}

int64_t socket_receive(Socket socket, const SocketBuffer* buffers, size_t count, int flags, sockaddr_storage* from,
                       AddressLength* from_length, bool* truncated) {
    std::vector<iovec> list = vectors_of(buffers, count);
    msghdr message{};
    message.msg_name = from;
    message.msg_namelen = from ? sizeof *from : 0;
    message.msg_iov = list.data();
    message.msg_iovlen = static_cast<decltype(message.msg_iovlen)>(list.size());
    ssize_t got;
    do got = recvmsg(socket, &message, flags);
    while (got < 0 && errno == EINTR);
    if (got < 0) return socket_errno();
    if (from) *from_length = message.msg_namelen;
    if ((message.msg_flags & MSG_TRUNC) && truncated) *truncated = true;
    return got;
}

int64_t socket_send(Socket socket, const SocketBuffer* buffers, size_t count, int flags, const sockaddr* to, AddressLength to_length) {
#ifndef __APPLE__
    flags |= MSG_NOSIGNAL;
#endif
    std::vector<iovec> list = vectors_of(buffers, count);
    msghdr message{};
    message.msg_name = const_cast<sockaddr*>(to);
    message.msg_namelen = to ? to_length : 0;
    message.msg_iov = list.data();
    message.msg_iovlen = static_cast<decltype(message.msg_iovlen)>(list.size());
    ssize_t sent;
    do sent = sendmsg(socket, &message, flags);
    while (sent < 0 && errno == EINTR);
    return sent < 0 ? socket_errno() : sent;
}

int64_t socket_available(Socket socket) {
    int available = 0;
    return ioctl(socket, FIONREAD, &available) != 0 ? socket_errno() : available;
}

SocketState socket_state(Socket socket) {
#ifdef __APPLE__
    pollfd p{socket, POLLIN | POLLOUT, 0};
#else
    pollfd p{socket, POLLIN | POLLOUT | POLLRDHUP, 0};
#endif
    SocketState state;
    if (poll(&p, 1, 0) < 0) {
        state.failed = errno != EINTR;
        return state;
    }
    state.readable = (p.revents & POLLIN) != 0;
    state.writable = (p.revents & POLLOUT) != 0;
    state.hung_up = (p.revents & POLLHUP) != 0;
    state.failed = (p.revents & (POLLERR | POLLNVAL)) != 0;
#ifndef __APPLE__
    state.peer_finished = linux_sockets && (p.revents & POLLRDHUP) != 0;
#else
    // Darwin reports a refused connect as POLLHUP without POLLERR. SO_ERROR is
    // left unread here: reading it would clear the pending error.
    if (!state.failed && state.hung_up && !state.writable) state.failed = true;
#endif
    return state;
}

int64_t socket_shutdown(Socket socket, bool receiving, bool sending) {
    return ::shutdown(socket, receiving && sending ? SHUT_RDWR : receiving ? SHUT_RD : SHUT_WR) != 0 ? socket_errno() : 0;
}

bool socket_await_room(Socket) { return false; }  // the watch tells anyway

void set_address_family(sockaddr_storage& address, int family) {
    address.ss_family = static_cast<sa_family_t>(family);
#ifdef __APPLE__
    address.ss_len = family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
#endif
}

bool primary_interface(uint32_t& address, uint32_t& mask) {
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return false;
    bool found = false;
    for (ifaddrs* a = list; a && !found; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) continue;
        address = reinterpret_cast<sockaddr_in*>(a->ifa_addr)->sin_addr.s_addr;
        mask = a->ifa_netmask ? reinterpret_cast<sockaddr_in*>(a->ifa_netmask)->sin_addr.s_addr : 0;
        found = true;
    }
    freeifaddrs(list);
    return found;
}

// --- the watcher ----------------------------------------------------------------

namespace {

struct Watcher {
    int queue = -1;
    std::mutex lock;  // held during the calls, so none is running once an entry is gone
    std::map<uint64_t, const std::function<void(int, uint32_t)>*> watched;
    uint64_t next = 1;

    Watcher() {
#ifdef __APPLE__
        queue = kqueue();
#else
        queue = epoll_create1(EPOLL_CLOEXEC);
#endif
        thread_close(thread_start([](void* self) { static_cast<Watcher*>(self)->run(); }, this, 256 << 10, false, nullptr));
    }

    void changed(uint64_t id, int error, uint32_t ready) {
        std::lock_guard<std::mutex> held(lock);
        // A failed connect shows in socket_state and SO_ERROR. Darwin also
        // reports that error in a kqueue EV_EOF event's fflags.
        if (auto it = watched.find(id); it != watched.end()) (*it->second)(error, ready);
    }

    [[noreturn]] void run() {
        set_this_thread_name("AXRB sockets");
        for (;;) {
#ifdef __APPLE__
            struct kevent events[32];
            const int n = kevent(queue, nullptr, 0, events, 32, nullptr);
            for (int i = 0; i < n; ++i) {
                int error = 0;
                if (events[i].flags & EV_ERROR) error = static_cast<int>(events[i].data);
                else if (events[i].flags & EV_EOF) error = static_cast<int>(events[i].fflags);
                const uint32_t ready = events[i].flags & (EV_ERROR | EV_EOF) ? ~0u : events[i].filter == EVFILT_READ ? POLLIN_ : POLLOUT_;
                changed(reinterpret_cast<uint64_t>(events[i].udata), error, ready);
            }
#else
            epoll_event events[32];
            const int n = epoll_wait(queue, events, 32, -1);
            for (int i = 0; i < n; ++i) {
                const uint32_t bits = events[i].events;
                const uint32_t ready = bits & ~(EPOLLIN | EPOLLOUT) ? ~0u : (bits & EPOLLIN ? POLLIN_ : 0) | (bits & EPOLLOUT ? POLLOUT_ : 0);
                changed(events[i].data.u64, 0, ready);
            }
#endif
        }
    }
};

Watcher& watcher() {
    static Watcher* instance = new Watcher;  // its thread outlives everything
    return *instance;
}

}  // namespace

SocketWatch::SocketWatch(Socket socket, std::function<void(int, uint32_t)> changed) : socket_(socket), changed_{std::move(changed)} {
    Watcher& w = watcher();
    std::lock_guard<std::mutex> held(w.lock);
    id_ = w.next++;
    w.watched[id_] = &changed_.call;
#ifdef __APPLE__
    struct kevent changes[2];
    EV_SET(&changes[0], socket_, EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, reinterpret_cast<void*>(id_));
    EV_SET(&changes[1], socket_, EVFILT_WRITE, EV_ADD | EV_CLEAR, 0, 0, reinterpret_cast<void*>(id_));
    const bool ok = kevent(w.queue, changes, 2, nullptr, 0, nullptr) == 0;
#else
    epoll_event event{};
    event.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLPRI | EPOLLET;
    event.data.u64 = id_;
    const bool ok = epoll_ctl(w.queue, EPOLL_CTL_ADD, socket_, &event) == 0;
#endif
    if (!ok) LOGE("net", "cannot watch a socket: error %d", errno);
}

SocketWatch::~SocketWatch() {
    Watcher& w = watcher();
#ifdef __APPLE__
    struct kevent changes[2];
    EV_SET(&changes[0], socket_, EVFILT_READ, EV_DELETE, 0, 0, nullptr);
    EV_SET(&changes[1], socket_, EVFILT_WRITE, EV_DELETE, 0, 0, nullptr);
    kevent(w.queue, changes, 2, nullptr, 0, nullptr);
#else
    epoll_ctl(w.queue, EPOLL_CTL_DEL, socket_, nullptr);
#endif
    std::lock_guard<std::mutex> held(w.lock);
    w.watched.erase(id_);
}

int64_t SocketWatch::connect(const sockaddr* to, AddressLength length) { return socket_connect(socket_, to, length); }
bool SocketWatch::stop_connecting() { return false; }

}  // namespace axrb::os
