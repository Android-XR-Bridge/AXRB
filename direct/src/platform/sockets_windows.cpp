// sockets.h on Winsock. Event select makes the sockets non-blocking.

#include "sockets.h"

#include "../linux.h"
#include "../linux_sockets.h"
#include "../log.h"

#include <iphlpapi.h>
#include <mstcpip.h>
#include <mswsock.h>

#include <algorithm>
#include <cstring>
#include <mutex>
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

// The peer has not read all that was sent, or this side has not: close() of a
// socket that does not block needs help then to end as on Linux.
void socket_close(Socket socket) {
    char unread[16384];
    linger how{};
    int length = sizeof how;
    if (linux_sockets && recv(socket, unread, 1, MSG_PEEK) > 0 &&
        getsockopt(socket, SOL_SOCKET, SO_LINGER, reinterpret_cast<char*>(&how), &length) == 0 && (!how.l_onoff || how.l_linger)) {
        // Windows resets the connection for what was not read, and a peer on
        // Windows loses the answer that it has not read yet. It keeps what
        // comes with a regular end. (Up to 1 MB; a peer may go on sending.)
        ::shutdown(socket, SD_SEND);
        for (int i = 0; i < 64 && recv(socket, unread, sizeof unread, 0) > 0; ++i) {
        }
    }
    if (closesocket(socket) == 0 || !linux_sockets || WSAGetLastError() != WSAEWOULDBLOCK) return;
    // SO_LINGER, and data that the peer has no room for: the socket is still
    // open. Without the option Windows closes it and sends the rest by itself,
    // as Linux does when the seconds are over.
    how = {};
    setsockopt(socket, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&how), sizeof how);
    closesocket(socket);
}

// Fail fast on a closed local port, as Linux does, instead of Windows' two
// seconds of SYN retries.
static void refuse_at_once(Socket socket) {
    TCP_INITIAL_RTO_PARAMETERS rto{TCP_INITIAL_RTO_UNSPECIFIED_RTT, TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS};
    DWORD unused = 0;
    WSAIoctl(socket, SIO_TCP_INITIAL_RTO, &rto, sizeof rto, nullptr, 0, &unused, nullptr, nullptr);
}

void socket_connect_failed(Socket) {}

int64_t socket_connect(Socket socket, const sockaddr* to, AddressLength length) {
    if (to->sa_family == AF_INET && reinterpret_cast<const sockaddr_in*>(to)->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) refuse_at_once(socket);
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
    const int error = WSAGetLastError();
    // The peer has closed the connection. (recv() says the end of the data.)
    if (error == WSAECONNABORTED && linux_sockets) return -EPIPE_;
    return socket_errno(error);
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
    state.failed = (p.revents & POLLERR) != 0;
    // Windows says POLLHUP already when the peer has only finished sending.
    (linux_sockets && !state.failed ? state.peer_finished : state.hung_up) = (p.revents & POLLHUP) != 0;
    return state;
}

int64_t socket_shutdown(Socket socket, bool receiving, bool sending) {
    return ::shutdown(socket, receiving && sending ? SD_BOTH : receiving ? SD_RECEIVE : SD_SEND) != 0 ? socket_errno() : 0;
}

bool socket_await_room(Socket socket) {
    // Nothing is sent, but it fails like a send() when there is no room.
    WSABUF nothing{0, nullptr};
    DWORD sent = 0;
    return WSASend(socket, &nothing, 1, &sent, 0, nullptr, nullptr) == 0;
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

SocketWatch::SocketWatch(Socket socket, std::function<void(int, uint32_t)> changed) : socket_(socket), changed_{std::move(changed)} {
    event_ = WSACreateEvent();
    WSAEventSelect(socket_, event_, FD_READ | FD_WRITE | FD_ACCEPT | FD_CONNECT | FD_CLOSE | FD_OOB);
    RegisterWaitForSingleObject(&wait_, event_, &SocketWatch::on_event, this, INFINITE, WT_EXECUTEINWAITTHREAD);
}

SocketWatch::~SocketWatch() {
    if (wait_) UnregisterWaitEx(wait_, INVALID_HANDLE_VALUE);
    if (again_) {
        SetThreadpoolTimer(again_, nullptr, 0, 0);
        WaitForThreadpoolTimerCallbacks(again_, TRUE);
        CloseThreadpoolTimer(again_);
    }
    if (event_) WSACloseEvent(event_);
}

// 127.0.0.0/8, also as ::ffff:127.0.0.0/104, and ::1.
static bool is_loopback(const sockaddr* to) {
    if (to->sa_family == AF_INET) return reinterpret_cast<const sockaddr_in*>(to)->sin_addr.S_un.S_un_b.s_b1 == 127;
    if (to->sa_family != AF_INET6) return false;
    const in6_addr& a = reinterpret_cast<const sockaddr_in6*>(to)->sin6_addr;
    return IN6_IS_ADDR_LOOPBACK(&a) || (IN6_IS_ADDR_V4MAPPED(&a) && a.u.Byte[12] == 127);
}

// Why a full queue refuses clients after all, once.
static void cannot_wait(const char* what, DWORD error) {
    static std::atomic<bool> told{false};
    if (!told.exchange(true)) LOGW("net", "%s failed (%lu): a listener whose queue is full refuses its clients", what, error);
}

// Whether a socket of any process listens at this loopback address.
static bool has_listener(const sockaddr_storage& to) {
    const auto& v4 = reinterpret_cast<const sockaddr_in&>(to);
    const auto& v6 = reinterpret_cast<const sockaddr_in6&>(to);
    const bool ipv6 = to.ss_family == AF_INET6 && !IN6_IS_ADDR_V4MAPPED(&v6.sin6_addr);
    std::vector<uint64_t> table(1024);
    DWORD bytes, error;
    do {
        bytes = static_cast<DWORD>(table.size() * sizeof table[0]);
        error = GetExtendedTcpTable(table.data(), &bytes, FALSE, ipv6 ? AF_INET6 : AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
        if (error == ERROR_INSUFFICIENT_BUFFER) table.resize(bytes / sizeof table[0] + 64);
    } while (error == ERROR_INSUFFICIENT_BUFFER);
    if (error != NO_ERROR) {
        cannot_wait("GetExtendedTcpTable", error);
        return false;
    }
    if (ipv6) {
        const auto& list = *reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(table.data());
        return std::any_of(list.table, list.table + list.dwNumEntries, [&](const MIB_TCP6ROW_OWNER_PID& row) {
            const auto& at = reinterpret_cast<const in6_addr&>(row.ucLocalAddr);
            return static_cast<u_short>(row.dwLocalPort) == v6.sin6_port && (IN6_IS_ADDR_UNSPECIFIED(&at) || IN6_IS_ADDR_LOOPBACK(&at));
        });
    }
    // (A listener for both families is in this table, too.)
    DWORD address = v4.sin_addr.s_addr;
    if (to.ss_family == AF_INET6) std::memcpy(&address, &v6.sin6_addr.u.Byte[12], sizeof address);
    const auto& list = *reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(table.data());
    return std::any_of(list.table, list.table + list.dwNumEntries, [&](const MIB_TCPROW_OWNER_PID& row) {
        return static_cast<u_short>(row.dwLocalPort) == v4.sin_port && (row.dwLocalAddr == INADDR_ANY || row.dwLocalAddr == address);
    });
}

// One thread for all repeated connects, however many clients wait.
static TP_CALLBACK_ENVIRON* one_thread() {
    static TP_CALLBACK_ENVIRON environment = [] {
        TP_CALLBACK_ENVIRON e;
        InitializeThreadpoolEnvironment(&e);
        if (const PTP_POOL pool = CreateThreadpool(nullptr)) {
            SetThreadpoolThreadMaximum(pool, 1);
            SetThreadpoolCallbackPool(&e, pool);
        }
        return e;
    }();
    return &environment;
}

int64_t SocketWatch::connect(const sockaddr* to, AddressLength length) {
    int type = 0, size = sizeof type;
    if (!g_linux_loopback || !is_loopback(to) || length > static_cast<AddressLength>(sizeof to_) ||
        getsockopt(socket_, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &size) != 0 || type != SOCK_STREAM) {
        repeats_ = false;
        return socket_connect(socket_, to, length);
    }
    for (int idle = kIdle; !connecting_.compare_exchange_strong(idle, kConnecting); idle = kIdle) {
        if (idle == kConnecting) return -EALREADY_;
        SwitchToThread();  // the last one is just being told
    }
    given_up_ = false;
    repeats_ = true;
    std::memcpy(&to_, to, length);
    to_length_ = length;
    connect_start_ms_ = GetTickCount64();
    pause_ms_ = 10;
    refuse_at_once(socket_);
    const int error = ::connect(socket_, to, length) == 0 ? 0 : WSAGetLastError();
    if (error == WSAEWOULDBLOCK) return -EINPROGRESS_;
    connected(0);  // for who saw connecting() meanwhile
    return error ? socket_errno(error) : 0;
}

// Windows refuses a client both when nobody listens and when the listener's
// queue is full, where Linux lets it wait. So with a listener it tries again
// (0), as long as Linux does; without one the refusal stands. (Windows' own
// SYN retries do not help: clients get connected and then reset.)
int SocketWatch::refused() {
    if (!has_listener(to_)) return WSAECONNREFUSED;
    const uint64_t waited = GetTickCount64() - connect_start_ms_;
    if (waited > 127'000) return WSAETIMEDOUT;
    if (!again_) again_ = CreateThreadpoolTimer(&SocketWatch::on_timer, this, one_thread());
    if (!again_) {
        cannot_wait("CreateThreadpoolTimer", GetLastError());
        return WSAECONNREFUSED;
    }
    ULARGE_INTEGER due;
    due.QuadPart = static_cast<ULONGLONG>(-10'000ll * pause_ms_);  // from now
    FILETIME when{due.LowPart, due.HighPart};
    // Always sooner than Linux, whose pauses are 1, 2, 4 ... seconds.
    pause_ms_ = std::min(pause_ms_ * 2, waited < 5'000 ? 320u : 1'000u);
    SetThreadpoolTimer(again_, &when, 0, 0);
    return 0;
}

void CALLBACK SocketWatch::on_timer(PTP_CALLBACK_INSTANCE, void* param, PTP_TIMER) {
    auto* self = static_cast<SocketWatch*>(param);
    int error;
    {
        // One at a time: when several reach a small queue at the same moment,
        // Windows connects some of them that it resets right after.
        static std::mutex turn;
        std::lock_guard<std::mutex> held(turn);
        if (self->connecting_ != kConnecting) return;  // given up meanwhile
        error = ::connect(self->socket_, reinterpret_cast<const sockaddr*>(&self->to_), self->to_length_) == 0 ? 0 : WSAGetLastError();
    }
    if (error != WSAEWOULDBLOCK) self->connected(error);
}

// on_event for a socket whose connect may be repeated.
void SocketWatch::on_connect() {
    WSANETWORKEVENTS events{};
    const bool outcome = WSAEnumNetworkEvents(socket_, event_, &events) == 0 && (events.lNetworkEvents & FD_CONNECT);
    int error = outcome ? events.iErrorCode[FD_CONNECT_BIT] : 0;
    if (connecting_ == kConnecting) {
        if (!outcome || (error == WSAECONNREFUSED && (error = refused()) == 0) || connected(error)) return;
    }
    // An attempt that was under way when the guest gave up: the server sees
    // the end at once, as when Linux is told in the same moment.
    if (outcome && !error && given_up_) ::shutdown(socket_, SD_BOTH);
    const long told = events.lNetworkEvents;
    changed_(0, told & ~(FD_READ | FD_WRITE) ? ~0u : (told & FD_READ ? POLLIN_ : 0) | (told & FD_WRITE ? POLLOUT_ : 0));
}

// The outcome: 0 or Winsock's error. False: another one was told already.
bool SocketWatch::connected(int error) {
    int connecting = kConnecting;
    if (!connecting_.compare_exchange_strong(connecting, kTelling)) return false;
    // Whoever looks meanwhile sees the failure, or the connected socket.
    if (!error) connecting_ = kIdle;
    changed_(error, ~0u);
    if (error) connecting_ = kIdle;
    return true;
}

bool SocketWatch::stop_connecting() {
    if (connecting_ != kConnecting) return false;
    given_up_ = true;
    if (connected(WSAECONNRESET)) return true;
    given_up_ = false;
    return false;
}

void CALLBACK SocketWatch::on_event(void* param, BOOLEAN) {
    auto* self = static_cast<SocketWatch*>(param);
    if (self->repeats_) return self->on_connect();
    WSANETWORKEVENTS events{};
    int error = 0;
    uint32_t ready = ~0u;
    if (WSAEnumNetworkEvents(self->socket_, self->event_, &events) == 0) {
        if (events.lNetworkEvents & FD_CONNECT) error = events.iErrorCode[FD_CONNECT_BIT];
        if (!(events.lNetworkEvents & ~(FD_READ | FD_WRITE)))
            ready = (events.lNetworkEvents & FD_READ ? POLLIN_ : 0) | (events.lNetworkEvents & FD_WRITE ? POLLOUT_ : 0);
    }
    self->changed_(error, ready);
}

}  // namespace axrb::os
