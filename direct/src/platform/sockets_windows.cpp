// sockets.h on Winsock. Event select makes the sockets non-blocking.

#include "sockets.h"

#include "../linux.h"
#include "../linux_sockets.h"
#include "../log.h"

#include <iphlpapi.h>
#include <mstcpip.h>
#include <mswsock.h>

#include <algorithm>
#include <vector>

namespace axrb::os {
using namespace linux_abi;

void sockets_init() {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) LOGE("net", "WSAStartup failed");
}

int64_t socket_errno() { return socket_errno(WSAGetLastError()); }

int64_t socket_errno(int error) {
    switch (error) {
        case WSAEWOULDBLOCK: return -EAGAIN_;
        case WSAEINPROGRESS: return -EINPROGRESS_;
        case WSAEALREADY: return -EALREADY_;
        case WSAENOTSOCK: return -ENOTSOCK_;
        case WSAEDESTADDRREQ: return -EDESTADDRREQ_;
        case WSAEMSGSIZE: return -EMSGSIZE_;
        case WSAEPROTOTYPE: return -EPROTOTYPE_;
        case WSAENOPROTOOPT: return -ENOPROTOOPT_;
        case WSAEPROTONOSUPPORT: return -EPROTONOSUPPORT_;
        case WSAEOPNOTSUPP: return -EOPNOTSUPP_;
        case WSAEAFNOSUPPORT: return -EAFNOSUPPORT_;
        case WSAEADDRINUSE: return -EADDRINUSE_;
        case WSAEADDRNOTAVAIL: return -EADDRNOTAVAIL_;
        case WSAENETDOWN: return -ENETDOWN_;
        case WSAENETUNREACH: return -ENETUNREACH_;
        case WSAECONNABORTED: return -ECONNABORTED_;
        case WSAECONNRESET: return -ECONNRESET_;
        case WSAENOBUFS: return -ENOBUFS_;
        case WSAEISCONN: return -EISCONN_;
        case WSAENOTCONN: return -ENOTCONN_;
        case WSAESHUTDOWN: return -EPIPE_;
        case WSAETIMEDOUT: return -ETIMEDOUT_;
        case WSAECONNREFUSED: return -ECONNREFUSED_;
        case WSAEHOSTDOWN:
        case WSAEHOSTUNREACH: return -EHOSTUNREACH_;
        case WSAEINVAL: return -EINVAL_;
        case WSAEFAULT: return -EFAULT_;
        case WSAEINTR: return -EINTR_;
        case WSAEACCES: return -EACCES_;
        case WSAEMFILE: return -EMFILE_;
        default: return -EIO_;
    }
}

// Whether a UDP socket is told that nobody listens where it has sent to. Windows
// tells each of them, Linux only one that is connected. (Fails for TCP.)
static void tell_refused(Socket socket, bool tell) {
    BOOL on = tell;
    DWORD unused = 0;
    WSAIoctl(socket, SIO_UDP_CONNRESET, &on, sizeof on, nullptr, 0, &unused, nullptr, nullptr);
}

static bool is_datagram(Socket socket) {
    int type = 0, size = sizeof type;
    return getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &size) == 0 && type == SOCK_DGRAM;
}

int64_t socket_open(int family, int type, int protocol, Socket& out) {
    out = ::socket(family, type, protocol);
    if (out == INVALID_SOCKET) return socket_errno();
    if (linux_sockets && type == SOCK_DGRAM) tell_refused(out, false);
    return 0;
}

int64_t socket_accept(Socket listener, Socket& out, sockaddr_storage& from, AddressLength& from_length) {
    from_length = sizeof from;
    out = ::accept(listener, reinterpret_cast<sockaddr*>(&from), &from_length);
    return out == INVALID_SOCKET ? socket_errno() : 0;
}

void socket_close(Socket socket) { closesocket(socket); }

int64_t socket_connect(Socket socket, const sockaddr* to, AddressLength length) {
    if (to->sa_family == AF_INET && reinterpret_cast<const sockaddr_in*>(to)->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
        // Fail fast on a closed local port, as Linux does, instead of
        // Windows' two seconds of SYN retries.
        TCP_INITIAL_RTO_PARAMETERS rto{TCP_INITIAL_RTO_UNSPECIFIED_RTT, TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS};
        DWORD unused = 0;
        WSAIoctl(socket, SIO_TCP_INITIAL_RTO, &rto, sizeof rto, nullptr, 0, &unused, nullptr, nullptr);
    }
    if (::connect(socket, to, length) == 0) {
        if (linux_sockets && is_datagram(socket)) tell_refused(socket, true);
        return 0;
    }
    const int error = WSAGetLastError();
    return error == WSAEWOULDBLOCK ? -EINPROGRESS_ : socket_errno(error);
}

int64_t socket_disconnect(Socket socket, int family) {
    sockaddr_storage peer, nobody{};
    int length = sizeof peer;
    if (getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &length) != 0) return 0;  // it has none
    // Windows wants a whole address of the socket's own family, of zeros.
    set_address_family(nobody, family);
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&nobody), family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in)) != 0)
        return socket_errno();
    tell_refused(socket, false);
    return 0;
}

static std::vector<WSABUF> buffers_of(const SocketBuffer* buffers, size_t count) {
    std::vector<WSABUF> out;
    for (size_t i = 0; i < count; ++i)
        out.push_back({static_cast<ULONG>(std::min<size_t>(buffers[i].bytes, 0x7fffffff)), static_cast<char*>(buffers[i].data)});
    if (out.empty()) out.push_back({0, nullptr});
    return out;
}

int64_t socket_receive(Socket socket, const SocketBuffer* buffers, size_t count, int flags, sockaddr_storage* from,
                       AddressLength* from_length, bool* truncated) {
    std::vector<WSABUF> list = buffers_of(buffers, count);
    DWORD got = 0, host_flags = static_cast<DWORD>(flags);
    if (from) *from_length = sizeof *from;
    if (WSARecvFrom(socket, list.data(), static_cast<DWORD>(list.size()), &got, &host_flags, reinterpret_cast<sockaddr*>(from),
                    from ? from_length : nullptr, nullptr, nullptr) == 0)
        return static_cast<int64_t>(got);
    const int error = WSAGetLastError();
    if (error == WSAEMSGSIZE) {
        if (truncated) *truncated = true;
        return static_cast<int64_t>(got);
    }
    if (error == WSAESHUTDOWN || error == WSAECONNABORTED) return 0;
    if (error == WSAECONNRESET && linux_sockets && is_datagram(socket)) return -ECONNREFUSED_;
    return socket_errno(error);
}

int64_t socket_send(Socket socket, const SocketBuffer* buffers, size_t count, int flags, const sockaddr* to, AddressLength to_length) {
    std::vector<WSABUF> list = buffers_of(buffers, count);
    DWORD sent = 0;
    if (WSASendTo(socket, list.data(), static_cast<DWORD>(list.size()), &sent, static_cast<DWORD>(flags), to, to_length, nullptr, nullptr) == 0)
        return static_cast<int64_t>(sent);
    return socket_errno();
}

int64_t socket_available(Socket socket) {
    u_long available = 0;
    return ioctlsocket(socket, FIONREAD, &available) != 0 ? socket_errno() : static_cast<int64_t>(available);
}

SocketState socket_state(Socket socket) {
    WSAPOLLFD p{socket, POLLRDNORM | POLLWRNORM, 0};
    SocketState state;
    if (WSAPoll(&p, 1, 0) < 0) {
        state.failed = true;
        return state;
    }
    state.readable = (p.revents & (POLLRDNORM | POLLRDBAND)) != 0;
    state.writable = (p.revents & POLLWRNORM) != 0;
    state.hung_up = (p.revents & POLLHUP) != 0;
    state.failed = (p.revents & POLLERR) != 0;
    return state;
}

int64_t socket_shutdown(Socket socket, bool receiving, bool sending) {
    return ::shutdown(socket, receiving && sending ? SD_BOTH : receiving ? SD_RECEIVE : SD_SEND) != 0 ? socket_errno() : 0;
}

void set_address_family(sockaddr_storage& address, int family) { address.ss_family = static_cast<ADDRESS_FAMILY>(family); }

bool primary_interface(uint32_t& address, uint32_t& mask) {
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buffer(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size) != NO_ERROR)
        return false;
    for (auto* a = adapters; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
            address = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr;
            mask = u->OnLinkPrefixLength ? htonl(~0u << (32 - u->OnLinkPrefixLength)) : 0;
            return true;
        }
    }
    return false;
}

SocketWatch::SocketWatch(Socket socket, std::function<void(int)> changed) : socket_(socket), changed_(std::move(changed)) {
    event_ = WSACreateEvent();
    WSAEventSelect(socket_, event_, FD_READ | FD_WRITE | FD_ACCEPT | FD_CONNECT | FD_CLOSE | FD_OOB);
    RegisterWaitForSingleObject(&wait_, event_, &SocketWatch::on_event, this, INFINITE, WT_EXECUTEINWAITTHREAD);
}

SocketWatch::~SocketWatch() {
    if (wait_) UnregisterWaitEx(wait_, INVALID_HANDLE_VALUE);
    if (event_) WSACloseEvent(event_);
}

void CALLBACK SocketWatch::on_event(void* param, BOOLEAN) {
    auto* self = static_cast<SocketWatch*>(param);
    WSANETWORKEVENTS events{};
    int error = 0;
    if (WSAEnumNetworkEvents(self->socket_, self->event_, &events) == 0 && (events.lNetworkEvents & FD_CONNECT))
        error = events.iErrorCode[FD_CONNECT_BIT];
    self->changed_(error);
}

}  // namespace axrb::os
