#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace axrb::linux_host {

// Set by SIGINT/SIGTERM (or a frame limit); every blocking loop polls it.
std::atomic<bool>& stop_requested();

// Bound TCP listener. Prints nothing; callers own the diagnostics.
class TcpListener {
public:
    TcpListener() = default;
    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;
    ~TcpListener();

    bool open(const std::string& address, uint16_t port, std::string* error);
    // Waits for a client until one connects (returns its descriptor) or a
    // stop is requested (returns -1). Never blocks longer than ~200 ms at once.
    int accept_client();
    void close();
    uint16_t port() const { return port_; }
    const std::string& address() const { return address_; }

private:
    int fd_ = -1;
    uint16_t port_ = 0;
    std::string address_;
};

// Blocking full-length I/O that gives up when the peer goes away, the socket
// is shut down, or a stop is requested.
bool recv_exact(int fd, void* data, size_t size);
bool send_exact(int fd, const void* data, size_t size);
// Reads and discards bytes (keeps the stream in sync after a rejected frame).
bool discard_exact(int fd, uint64_t size);
void close_fd(int fd);

} // namespace axrb::linux_host
