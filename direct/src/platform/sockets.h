#pragma once
// The host's internet sockets under the guest's (net.cpp). A socket with a
// SocketWatch never blocks (without one, it does on Windows); the watch says
// when its readiness may have changed.
// Addresses are the host's sockaddr, options the host's numbers.

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace axrb::os {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
using AddressLength = int;
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
using AddressLength = socklen_t;
#endif

void sockets_init();
// Linux's negative errno: of the calling thread's last failed socket call, and
// of the host's error number (as SO_ERROR gives it).
int64_t socket_errno();
int64_t socket_errno(int host_error);

// Results are 0 (or a count) or Linux's negative errno.
int64_t socket_open(int host_family, int host_type, int protocol, Socket& out);
int64_t socket_accept(Socket listener, Socket& out, sockaddr_storage& from, AddressLength& from_length);
void socket_close(Socket socket);
int64_t socket_connect(Socket socket, const sockaddr* to, AddressLength length);  // -EINPROGRESS: poll it
// Where a connect's outcome is told: Windows sends it (SocketWatch's `changed`),
// elsewhere the socket itself has it, as SO_ERROR.
#ifdef _WIN32
inline constexpr bool kSocketKeepsOutcome = false;
#else
inline constexpr bool kSocketKeepsOutcome = true;
#endif
// After a connect that failed later on and whose error was read: the next one is
// a new attempt. (Linux itself answers it with ECONNABORTED, once.)
void socket_connect_failed(Socket socket);
// For the HLE runtime, before its first connect: SocketWatch::connect to any
// loopback address behaves as on Linux, which refuses it at once when nobody
// listens, and waits when the listener's queue is full. Without this, on
// Windows, only 127.0.0.1 refuses at once, and there a full queue does so, too.
// (Its getaddrinfo("localhost") depends on it as well.)
inline bool g_linux_loopback = false;
inline void use_linux_loopback() { g_linux_loopback = true; }
struct SocketBuffer {
    void* data;
    size_t bytes;
};
// `from` may be null. `truncated`: the datagram was longer than the buffers.
int64_t socket_receive(Socket socket, const SocketBuffer* buffers, size_t count, int host_flags, sockaddr_storage* from,
                       AddressLength* from_length, bool* truncated);
int64_t socket_send(Socket socket, const SocketBuffer* buffers, size_t count, int host_flags, const sockaddr* to, AddressLength to_length);
int64_t socket_available(Socket socket);  // bytes to read
struct SocketState {
    bool readable = false, writable = false, hung_up = false, failed = false;
};
SocketState socket_state(Socket socket);
int64_t socket_shutdown(Socket socket, bool receiving, bool sending);
// Sets the family of a zeroed address (and its length byte, on macOS).
void set_address_family(sockaddr_storage& address, int host_family);
// The first IPv4 address of a network interface that is up, not the loopback's. Network byte order.
bool primary_interface(uint32_t& address, uint32_t& mask);

// Calls `changed` from a thread of its own after the socket's readiness may
// have changed. When a connect failed, with the host's error number on Windows;
// elsewhere always with 0, and SO_ERROR has the number.
class SocketWatch {
public:
    SocketWatch(Socket socket, std::function<void(int connect_error)> changed);
    ~SocketWatch();  // no call after this; before the socket is closed
    SocketWatch(const SocketWatch&) = delete;
    SocketWatch& operator=(const SocketWatch&) = delete;

    // socket_connect() for the watched socket. Until the outcome is known,
    // connecting() may be set: then what the socket itself says is about an
    // attempt that failed and is repeated (use_linux_loopback).
    int64_t connect(const sockaddr* to, AddressLength length);
#ifdef _WIN32
    bool connecting() const { return connecting_ != kIdle; }
    // Whether the last connect was one that may be repeated: only `changed`
    // tells its outcome, and SO_ERROR keeps what the attempts have left.
    bool repeats() const { return repeats_; }
#else
    bool connecting() const { return false; }
    bool repeats() const { return false; }
#endif
    // Gives up while connecting(): `changed` is told that the connection was
    // reset, and no attempt follows. False: there is nothing to give up.
    bool stop_connecting();

private:
    Socket socket_;
    std::function<void(int)> changed_;
#ifdef _WIN32
    static void CALLBACK on_event(void* self, BOOLEAN);
    static void CALLBACK on_timer(PTP_CALLBACK_INSTANCE, void* self, PTP_TIMER);
    void on_connect();
    int refused();
    bool connected(int error);
    HANDLE event_ = nullptr;
    HANDLE wait_ = nullptr;
    enum { kIdle, kConnecting, kTelling };  // (the outcome, to `changed`)
    std::atomic<int> connecting_{kIdle};
    std::atomic<bool> repeats_{false};   // the last connect was one that may be repeated
    std::atomic<bool> given_up_{false};  // ... and stop_connecting() ended it
    PTP_TIMER again_ = nullptr;          // the next attempt
    sockaddr_storage to_{};
    AddressLength to_length_ = 0;
    uint64_t connect_start_ms_ = 0;
    uint32_t pause_ms_ = 0;
#else
    uint64_t id_ = 0;
#endif
};

}  // namespace axrb::os
