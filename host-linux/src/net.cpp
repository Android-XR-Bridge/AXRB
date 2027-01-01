#include "net.h"

#include <arpa/inet.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <vector>

namespace axrb::linux_host {

std::atomic<bool>& stop_requested()
{
    static std::atomic<bool> flag{false};
    return flag;
}

TcpListener::~TcpListener() { close(); }

bool TcpListener::open(const std::string& address, uint16_t port, std::string* error)
{
    close();
    sockaddr_in bindAddress{};
    bindAddress.sin_family = AF_INET;
    bindAddress.sin_port = htons(port);
    if (inet_pton(AF_INET, address.c_str(), &bindAddress.sin_addr) != 1) {
        if (error) *error = "not an IPv4 address: " + address;
        return false;
    }
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) {
        if (error) *error = std::string("socket: ") + std::strerror(errno);
        return false;
    }
    int reuse = 1;
    setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    if (::bind(fd_, reinterpret_cast<const sockaddr*>(&bindAddress), sizeof(bindAddress)) != 0) {
        if (error) *error = std::string("bind failed on ") + address + ":" + std::to_string(port) + ": " + std::strerror(errno);
        close();
        return false;
    }
    if (::listen(fd_, 4) != 0) {
        if (error) *error = std::string("listen: ") + std::strerror(errno);
        close();
        return false;
    }
    port_ = port;
    address_ = address;
    return true;
}

int TcpListener::accept_client()
{
    while (fd_ >= 0 && !stop_requested().load()) {
        pollfd descriptor{fd_, POLLIN, 0};
        const int ready = ::poll(&descriptor, 1, 200);
        if (ready < 0 && errno != EINTR) return -1;
        if (ready <= 0) continue;
        const int client = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (client >= 0) return client;
        if (errno != EINTR && errno != ECONNABORTED && errno != EAGAIN) return -1;
    }
    return -1;
}

void TcpListener::close()
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

namespace {
bool wait_ready(int fd, short events)
{
    for (;;) {
        if (stop_requested().load()) return false;
        pollfd descriptor{fd, events, 0};
        const int ready = ::poll(&descriptor, 1, 200);
        if (ready < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (ready == 0) continue;
        if (descriptor.revents & (events | POLLHUP | POLLERR)) return true;
    }
}
} // namespace

bool recv_exact(int fd, void* data, size_t size)
{
    auto* cursor = static_cast<unsigned char*>(data);
    while (size > 0) {
        if (!wait_ready(fd, POLLIN)) return false;
        const ssize_t received = ::recv(fd, cursor, size, MSG_DONTWAIT);
        if (received > 0) {
            cursor += received;
            size -= static_cast<size_t>(received);
            continue;
        }
        if (received < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return false; // Orderly close (0) or a socket error.
    }
    return true;
}

bool send_exact(int fd, const void* data, size_t size)
{
    const auto* cursor = static_cast<const unsigned char*>(data);
    while (size > 0) {
        if (!wait_ready(fd, POLLOUT)) return false;
        const ssize_t sent = ::send(fd, cursor, size, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent > 0) {
            cursor += sent;
            size -= static_cast<size_t>(sent);
            continue;
        }
        if (sent < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return false;
    }
    return true;
}

bool discard_exact(int fd, uint64_t size)
{
    std::vector<unsigned char> scratch(64 * 1024);
    while (size > 0) {
        const size_t chunk = static_cast<size_t>(std::min<uint64_t>(size, scratch.size()));
        if (!recv_exact(fd, scratch.data(), chunk)) return false;
        size -= chunk;
    }
    return true;
}

void close_fd(int fd)
{
    if (fd >= 0) ::close(fd);
}

} // namespace axrb::linux_host
