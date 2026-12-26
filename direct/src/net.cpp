#include "platform/sockets.h"  // before windows.h

#include "net.h"

#include "cpu.h"
#include "linux_sockets.h"
#include "log.h"
#include "memory.h"
#include "time_math.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>

namespace axrb {
using namespace linux_abi;

namespace {

constexpr uint16_t kLinuxAfInet6 = 10;

// Linux sockaddr (guest bytes) -> the host's. Families differ in the
// AF_INET6 value; the structures are laid out alike behind them.
int64_t to_host_address(const uint8_t* bytes, size_t len, sockaddr_storage& out, os::AddressLength& out_len) {
    if (len < 2) return -EINVAL_;
    uint16_t family;
    std::memcpy(&family, bytes, 2);
    std::memset(&out, 0, sizeof out);
    if (family == AF_INET_) {
        if (len < sizeof(sockaddr_in)) return -EINVAL_;
        auto* in = reinterpret_cast<sockaddr_in*>(&out);
        std::memcpy(in, bytes, sizeof(sockaddr_in));
        os::set_address_family(out, AF_INET);
        // The emulator's alias for the host machine.
        uint8_t* a = reinterpret_cast<uint8_t*>(&in->sin_addr);
        if (a[0] == 10 && a[1] == 0 && a[2] == 2 && (a[3] == 2 || a[3] == 15)) {
            a[0] = 127;
            a[1] = 0;
            a[2] = 0;
            a[3] = 1;
        }
        out_len = sizeof(sockaddr_in);
        return 0;
    }
    if (family == kLinuxAfInet6) {
        if (len < 24) return -EINVAL_;
        auto* in6 = reinterpret_cast<sockaddr_in6*>(&out);
        std::memcpy(in6, bytes, std::min(len, sizeof(sockaddr_in6)));
        os::set_address_family(out, AF_INET6);
        out_len = sizeof(sockaddr_in6);
        return 0;
    }
    return -EAFNOSUPPORT_;
}

std::string to_guest_address(const sockaddr* address, size_t len) {
    std::string out;
    if (!address || len < 2) return out;
    out.assign(reinterpret_cast<const char*>(address), len);
    uint16_t family = address->sa_family == AF_INET6 ? kLinuxAfInet6 : static_cast<uint16_t>(address->sa_family);
    std::memcpy(out.data(), &family, 2);
    return out;
}

// Writes a sockaddr to (addr, addrlen*) the way the kernel does: truncated to
// the buffer, the full length reported.
int64_t put_address(uint64_t addr, uint64_t len_addr, const std::string& bytes) {
    if (!addr || !len_addr) return 0;
    uint32_t room = 0;
    if (!guest_read(len_addr, &room, 4)) return -EFAULT_;
    if (!guest_write(addr, bytes.data(), std::min<size_t>(room, bytes.size()))) return -EFAULT_;
    uint32_t actual = static_cast<uint32_t>(bytes.size());
    return guest_write(len_addr, &actual, 4) ? 0 : -EFAULT_;
}

int host_msg_flags(int flags) {
    int out = 0;
    if (flags & MSG_OOB_) out |= MSG_OOB;
    if (flags & MSG_PEEK_) out |= MSG_PEEK;
    if (flags & MSG_DONTROUTE_) out |= MSG_DONTROUTE;
    return out;
}

// Network interfaces as SIOCGIF* reports them: loopback plus a "wlan0"
// carrying the host's primary IPv4 address. Online SDKs consult this before
// they try to connect at all.
struct NetInterface {
    const char* name;
    int index;
    uint32_t address;  // network byte order
    uint32_t netmask;
    uint16_t flags;
    uint16_t hw_type;
    uint8_t mac[6];
};

uint32_t primary_ipv4() {
    static const uint32_t address = [] {
        uint32_t found = htonl(0x0A00020F);  // 10.0.2.15, as in the emulator
        os::Socket probe;
        if (os::socket_open(AF_INET, SOCK_DGRAM, IPPROTO_UDP, probe) != 0) return found;
        sockaddr_storage target{};
        os::set_address_family(target, AF_INET);
        reinterpret_cast<sockaddr_in&>(target).sin_port = htons(53);
        reinterpret_cast<sockaddr_in&>(target).sin_addr.s_addr = htonl(0x08080808);
        sockaddr_in local{};
        os::AddressLength len = sizeof local;
        // A connected datagram socket sends nothing; it only selects a route.
        if (::connect(probe, reinterpret_cast<sockaddr*>(&target), sizeof(sockaddr_in)) == 0 &&
            getsockname(probe, reinterpret_cast<sockaddr*>(&local), &len) == 0 && local.sin_addr.s_addr)
            found = local.sin_addr.s_addr;
        os::socket_close(probe);
        return found;
    }();
    return address;
}

const std::vector<NetInterface>& net_interfaces() {
    constexpr uint16_t kUp = 0x1, kBroadcast = 0x2, kLoopback = 0x8, kRunning = 0x40, kMulticast = 0x1000;
    static const std::vector<NetInterface> list = {
        {"lo", 1, htonl(0x7F000001), htonl(0xFF000000), kUp | kLoopback | kRunning, 772, {}},
        {"wlan0", 2, primary_ipv4(), htonl(0xFFFFFF00), kUp | kBroadcast | kRunning | kMulticast, 1,
         {0x02, 0x15, 0xB2, 0x00, 0x00, 0x00}},
    };
    return list;
}

// struct ifreq on arm64: 16-byte name, then a 24-byte union.
struct LinuxIfreq {
    char name[16];
    uint8_t data[24];
};
static_assert(sizeof(LinuxIfreq) == 40);

void put_ifreq_ipv4(LinuxIfreq& req, uint32_t address) {
    std::memset(req.data, 0, sizeof req.data);
    uint16_t family = AF_INET_;
    std::memcpy(req.data, &family, 2);
    std::memcpy(req.data + 4, &address, 4);
}

int64_t interface_ioctl(uint64_t request, uint64_t arg) {
    constexpr uint64_t kGifName = 0x8910, kGifConf = 0x8912, kGifFlags = 0x8913, kGifAddr = 0x8915,
                       kGifBrdAddr = 0x8919, kGifNetmask = 0x891b, kGifMtu = 0x8921, kGifHwAddr = 0x8927,
                       kGifIndex = 0x8933;
    const auto& list = net_interfaces();
    if (request == kGifConf) {
        struct { int32_t len; int32_t pad; uint64_t buf; } conf{};
        if (!guest_read(arg, &conf, sizeof conf)) return -EFAULT_;
        const int32_t needed = static_cast<int32_t>(list.size() * sizeof(LinuxIfreq));
        if (conf.buf == 0) {
            conf.len = needed;
        } else {
            int32_t written = 0;
            for (const auto& item : list) {
                if (written + static_cast<int32_t>(sizeof(LinuxIfreq)) > conf.len) break;
                LinuxIfreq req{};
                std::strncpy(req.name, item.name, sizeof req.name - 1);
                put_ifreq_ipv4(req, item.address);
                if (!guest_write(conf.buf + written, &req, sizeof req)) return -EFAULT_;
                written += sizeof(LinuxIfreq);
            }
            conf.len = written;
        }
        return guest_write(arg, &conf, sizeof conf) ? 0 : -EFAULT_;
    }
    if (request != kGifName && request != kGifFlags && request != kGifAddr && request != kGifBrdAddr &&
        request != kGifNetmask && request != kGifMtu && request != kGifHwAddr && request != kGifIndex)
        return -ENOTTY_;
    LinuxIfreq req{};
    if (!guest_read(arg, &req, sizeof req)) return -EFAULT_;
    const NetInterface* found = nullptr;
    if (request == kGifName) {
        int32_t index;
        std::memcpy(&index, req.data, 4);
        for (const auto& item : list)
            if (item.index == index) found = &item;
        if (!found) return -ENODEV_;
        std::memset(req.name, 0, sizeof req.name);
        std::strncpy(req.name, found->name, sizeof req.name - 1);
        return guest_write(arg, &req, sizeof req) ? 0 : -EFAULT_;
    }
    req.name[sizeof req.name - 1] = 0;
    for (const auto& item : list)
        if (std::strcmp(item.name, req.name) == 0) found = &item;
    if (!found) return -ENODEV_;
    std::memset(req.data, 0, sizeof req.data);
    switch (request) {
        case kGifFlags: std::memcpy(req.data, &found->flags, 2); break;
        case kGifAddr: put_ifreq_ipv4(req, found->address); break;
        case kGifNetmask: put_ifreq_ipv4(req, found->netmask); break;
        case kGifBrdAddr: put_ifreq_ipv4(req, found->address | ~found->netmask); break;
        case kGifMtu: {
            int32_t mtu = found->hw_type == 772 ? 65536 : 1500;
            std::memcpy(req.data, &mtu, 4);
            break;
        }
        case kGifHwAddr:
            std::memcpy(req.data, &found->hw_type, 2);
            std::memcpy(req.data + 2, found->mac, 6);
            break;
        case kGifIndex: std::memcpy(req.data, &found->index, 4); break;
    }
    return guest_write(arg, &req, sizeof req) ? 0 : -EFAULT_;
}

void raise_sigpipe(GuestThread& t) {
    ksiginfo info{};
    info.si_signo = SIGPIPE_;
    info.si_code = SI_USER_;
    send_signal(t, SIGPIPE_, info);
}

}  // namespace

// ---------------------------------------------------------------------------
// Internet sockets on the host's. The host socket is always non-blocking;
// blocking calls wait the guest way, interruptibly.

// SO_RCVTIMEO or SO_SNDTIMEO in nanoseconds. Too many are as many as fit.
int64_t timeout_ns(const ktimeval& tv) {
    if (!linux_sockets) return tv.tv_sec * 1000000000 + tv.tv_usec * 1000;
    if (tv.tv_sec < 0) return -1;  // Linux: does not wait at all
    return add_time(scale_time(tv.tv_sec, 1000000000, 1), tv.tv_usec * 1000);
}

// When a wait with such a timeout ends, for block_until (0: never, also where
// the timeout has never counted).
int64_t linux_deadline(int64_t ns) {
    return linux_sockets && ns ? add_time(ticks_now(), scale_time(ns, ticks_per_second(), 1000000000)) : 0;
}

class SocketFile : public OpenFile {
public:
    SocketFile(os::Socket socket, int family, int type, int protocol)
        : socket_(socket), family_(family), type_(type), protocol_(protocol) {
        watch_.emplace(socket_, [this](int connect_error, uint32_t events) {
            if (connect_error) connect_error_ = connect_error;
            static const bool lose = std::getenv("AXRB_TEST_LOSE_SOCKET_SIGNALS") != nullptr;  // see epoll_random_test.cpp
            if (edge_watched_ && lose) return;
            waiters_.wake_all(edge_watched_ ? told(events) : events);
        });
        assign_inode("socket:" + std::to_string(static_cast<uint64_t>(socket_)));
    }
    ~SocketFile() override {
        watch_.reset();
        os::socket_close(socket_);
    }

    os::Socket socket() const { return socket_; }
    int family() const { return family_; }
    int type() const { return type_; }
    int protocol() const { return protocol_; }

    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override {
        kiovec iov{buf, len};
        return receive(t, &iov, 1, 0, 0, 0);
    }
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override {
        kiovec iov{buf, len};
        return send(t, &iov, 1, 0, nullptr, 0);
    }
    int64_t writev(GuestThread& t, const std::vector<kiovec>& vecs) override {
        return send(t, vecs.data(), vecs.size(), 0, nullptr, 0);
    }
    int64_t readv(GuestThread& t, const std::vector<kiovec>& vecs) override {
        if (!linux_sockets) return OpenFile::readv(t, vecs);
        return receive(t, vecs.data(), vecs.size(), 0, 0, 0);
    }
    int64_t stat(kstat& st) override {
        std::memset(&st, 0, sizeof st);
        st.st_mode = S_IFSOCK_ | 0777;
        st.st_nlink = 1;
        st.st_ino = inode();
        st.st_blksize = 4096;
        return 0;
    }
    int64_t ioctl(GuestThread& t, uint64_t request, uint64_t arg) override {
        if (request == FIONREAD_) {
            const int64_t available = os::socket_available(socket_);
            if (available < 0) return available;
            int32_t value = static_cast<int32_t>(available);
            return guest_write(arg, &value, 4) ? 0 : -EFAULT_;
        }
        if ((request & 0xFF00) == 0x8900) {
            int64_t r = interface_ioctl(request, arg);
            TRACE("net", "ioctl(%llx) = %lld", static_cast<unsigned long long>(request), static_cast<long long>(r));
            return r;
        }
        return OpenFile::ioctl(t, request, arg);
    }
    uint32_t poll_mask() override {
        const bool connecting = watch_->connecting();  // first: its error is told before it is over
        if (int error = connect_error_.load()) {
            (void)error;
            return POLLERR_ | POLLHUP_ | POLLOUT_ | POLLIN_;
        }
        if (connecting) return 0;
        if (type_ == SOCK_STREAM_ && state_ == State::Fresh) return POLLOUT_ | POLLHUP_;
        const os::SocketState now = os::socket_state(socket_);
        uint32_t mask = 0;
        if (now.readable) mask |= POLLIN_;
        if (now.writable) {
            mask |= POLLOUT_;
            if (state_ == State::Connecting && !now.failed) state_ = State::Connected;
        }
        // Full: the watch has to tell when there is room again.
        if (linux_sockets && !now.writable && type_ == SOCK_STREAM_ && state_ == State::Connected && os::socket_await_room(socket_))
            mask |= POLLOUT_;
        if (now.hung_up) mask |= POLLHUP_ | POLLIN_ | POLLRDHUP_;
        if (now.failed) mask |= POLLERR_;
        const int shut = shut_ | (now.peer_finished ? kShutReceive : 0);
        if (shut & kShutReceive) mask |= POLLIN_ | POLLRDHUP_;
        if (shut & kShutSend) mask |= POLLOUT_;
        if (shut == (kShutReceive | kShutSend)) mask |= POLLHUP_;
        if (linux_sockets) mask |= (mask & POLLIN_ ? POLLRDNORM_ : 0) | (mask & POLLOUT_ ? POLLWRNORM_ : 0);
        return mask;
    }
    WaitQueue* wait_queue() override { return &waiters_; }
    bool tells() const override { return true; }
    uint64_t edges(uint32_t events) override {
        if (!edge_watched_) {
            std::lock_guard<std::mutex> held(receive_lock_);
            edge_watched_ = true;
            untold_ = ~poll_mask();
            if (counts_data()) new_data(false);
        }
        return waiters_.edges(events);
    }
    void look(bool thorough) override {
        if (!edge_watched_ || (type_ == SOCK_STREAM_ && state_ == State::Fresh)) return;
        uint32_t found = 0;
        {
            std::lock_guard<std::mutex> held(receive_lock_);
            // POLLRDNORM and POLLWRNORM say the same as POLLIN and POLLOUT, of which
            // the watch tells.
            uint32_t ask = untold_ & (thorough ? ~0u : kReadEvents | kWriteEvents) & ~(POLLRDNORM_ | POLLWRNORM_);
            if (counts_data()) {
                if (new_data(false)) found = POLLIN_;
                if (!thorough || arrived_ > received_) ask &= ~kReadEvents;  // otherwise it is the end of the data
            }
            if (ask) found |= poll_mask() & ask;
            untold_ &= ~found;
            // Once can be chance: the signal may just be on its way, and Windows
            // takes it back when the data is read before.
            if (found && thorough && ++found_alone_ == 3) {
                static std::atomic<bool> logged{false};
                if (!logged.exchange(true)) LOGW("net", "a socket's signals are missing; epoll found event %x by looking", found);
            }
        }
        if (found) waiters_.wake_all(found);
    }

    // Before connect(): the watch owes a signal for everything.
    void expect_signals() { untold_ = ~0u; }

    int64_t receive(GuestThread& t, const kiovec* iov, size_t count, int flags, uint64_t from, uint64_t from_len,
                    int* out_flags = nullptr) {
        std::vector<os::SocketBuffer> buffers;
        if (int64_t e = host_buffers(iov, count, buffers)) return e;
        return block(t, (flags & MSG_DONTWAIT_) != 0, rcvtimeo_ns_, POLLIN_, [&]() -> int64_t {
            if (watch_->connecting()) return -EAGAIN_;
            sockaddr_storage address{};
            os::AddressLength address_len = 0;
            bool truncated = false;
            std::unique_lock<std::mutex> held(receive_lock_, std::defer_lock);
            if (linux_epoll()) held.lock();
            const int64_t got = os::socket_receive(socket_, buffers.data(), buffers.size(), host_msg_flags(flags), from ? &address : nullptr,
                                                   &address_len, &truncated);
            if (held) {
                if (got > 0 && !(flags & MSG_PEEK_)) received_ += static_cast<uint64_t>(got);
                if (got == -EAGAIN_) untold_ |= POLLIN_;
                held.unlock();
            }
            if (got < 0) return got;
            if (truncated && out_flags) *out_flags |= MSG_TRUNC_;
            if (from && !truncated)
                if (int64_t e = put_address(from, from_len, to_guest_address(reinterpret_cast<sockaddr*>(&address), address_len))) return e;
            return got;
        });
    }

    int64_t send(GuestThread& t, const kiovec* iov, size_t count, int flags, const sockaddr* to, os::AddressLength to_len) {
        const bool told = edge_watched_ && !(untold_.fetch_or(POLLOUT_) & POLLOUT_);  // before the signal can come
        std::vector<os::SocketBuffer> buffers;
        if (int64_t e = host_buffers(iov, count, buffers)) return e;
        sockaddr_storage mapped;
        to = in_own_family(to, to_len, mapped);
        const int64_t r = block(t, (flags & MSG_DONTWAIT_) != 0, sndtimeo_ns_, POLLOUT_, [&]() -> int64_t {
            if (watch_->connecting()) return -EAGAIN_;
            return os::socket_send(socket_, buffers.data(), buffers.size(), host_msg_flags(flags), to, to_len);
        });
        if (told && r != -EAGAIN_) untold_ &= ~POLLOUT_;
        if (r == -EPIPE_ && type_ == SOCK_STREAM_ && !(flags & MSG_NOSIGNAL_)) raise_sigpipe(t);
        return r;
    }

    int64_t connect(GuestThread& t, const sockaddr* address, os::AddressLength len) {
        // A client that waits at a full queue here (SocketWatch::connecting)
        // waits as on Linux: SO_SNDTIMEO counts, and a second connect() that
        // may wait joins the first.
        const bool again = watch_->connecting() && !nonblocking();
        if (!again) connect_error_ = 0;
        sockaddr_storage mapped;
        address = in_own_family(address, len, mapped);
        // The host may tell of the connection before its connect() returns: who
        // looks then must not find a socket that never tried, which reports
        // POLLHUP.
        const bool begins = !again && type_ == SOCK_STREAM_ && state_ == State::Fresh;
        if (begins) state_ = State::Connecting;
        const int64_t r = again ? -EINPROGRESS_ : watch_->connect(address, len);
        if (r == 0) {
            state_ = State::Connected;
            return 0;
        }
        if (r != -EINPROGRESS_) {
            if (begins) state_ = State::Fresh;
            // The second connect() may be the one that is told of the failure.
            if (os::kSocketKeepsOutcome && state_ == State::Connecting && r != -EALREADY_ && r != -EISCONN_) state_ = State::Fresh;
            return r;
        }
        state_ = State::Connecting;
        if (nonblocking() || type_ != SOCK_STREAM_) return type_ == SOCK_STREAM_ ? -EINPROGRESS_ : 0;
        const int64_t deadline = !linux_sockets && watch_->connecting() && sndtimeo_ns_ > 0
                                     ? add_time(ticks_now(), scale_time(sndtimeo_ns_, ticks_per_second(), 1000000000))
                                     : linux_deadline(sndtimeo_ns_);
        waiters_.add(&t);
        int64_t w = block_until(t, [&] { return (poll_mask() & (POLLOUT_ | POLLERR_)) != 0; }, deadline, "connect");
        waiters_.remove(&t);
        if (w == -EINTR_) return -EINTR_;
        if (w == -ETIMEDOUT_) return again ? -EALREADY_ : -EINPROGRESS_;  // it goes on nevertheless
        const int64_t error = take_error();
        if (error) os::socket_connect_failed(socket_);
        return error;
    }

    // shutdown() of a socket that waits at a full queue here: that ends it.
    bool stop_connecting() { return watch_->stop_connecting(); }

    // SO_ERROR: the pending asynchronous error, cleared by reading it.
    int64_t take_error() {
        const bool connecting = watch_->connecting();  // (first, as in poll_mask)
        int error = connect_error_.exchange(0);
        if (error) {
            state_ = State::Fresh;
            return os::socket_errno(error);
        }
        if (connecting || (watch_->repeats() && state_ == State::Fresh)) return 0;
        int value = 0;
        os::AddressLength len = sizeof value;
        getsockopt(socket_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&value), &len);
        if (value) {
            if (state_ == State::Connecting) state_ = State::Fresh;
            return os::socket_errno(value);
        }
        // No error may also mean that it is not over yet.
        if (state_ == State::Connecting && (!os::kSocketKeepsOutcome || os::socket_state(socket_).writable)) state_ = State::Connected;
        return 0;
    }

    // shutdown() as on Linux (use_linux_shutdown). That a direction is shut is
    // remembered here, where the threads that wait look: Winsock wakes nobody.
    int64_t shutdown(int how) {
        if (how < SHUT_RD_ || how > SHUT_RDWR_) return -EINVAL_;
        const bool receiving = how != SHUT_WR_, sending = how != SHUT_RD_;
        int64_t result = 0;
        if (type_ != SOCK_STREAM_) {
            // Linux says so, but shuts it nevertheless.
            sockaddr_storage address;
            os::AddressLength len = sizeof address;
            if (getpeername(socket_, reinterpret_cast<sockaddr*>(&address), &len) != 0) result = -ENOTCONN_;
            if (sending) os::socket_shutdown(socket_, false, true);
        } else if (state_ == State::Fresh) {
            return -ENOTCONN_;
        } else if (state_ == State::Listening) {
            if (!receiving) return 0;
            // (The host's goes on listening, for a listen() that follows:
            // clients still enter its queue until it is closed.)
            state_ = State::Fresh;
            waiters_.wake_all();
            return 0;
        } else if (state_ == State::Connecting && !(poll_mask() & (POLLOUT_ | POLLERR_))) {
            connect_error_ = os::kConnectionReset;  // for the thread in connect(), or SO_ERROR
            waiters_.wake_all();
            return 0;
        } else if (sending) {
            // The host learns of the receiving side only together with the other
            // one and when all is read: Winsock drops unread data then and
            // resets the connection, where Linux still delivers it. (After
            // SHUT_RD alone Linux even delivers what comes later.)
            result = os::socket_shutdown(socket_, receiving && os::socket_available(socket_) == 0, true);
            if (result < 0) return result;
        }
        shut_ |= (receiving ? kShutReceive : 0) | (sending ? kShutSend : 0);
        waiters_.wake_all();
        return result;
    }

    void mark_connected() { state_ = State::Connected; }
    void mark_listening() { state_ = State::Listening; }
    bool listening() const { return state_ == State::Listening; }
    void mark_bound() {
        if (state_ == State::Fresh && type_ != SOCK_STREAM_) state_ = State::Connected;
    }
    int64_t accept(os::Socket& out, sockaddr_storage& from, os::AddressLength& from_length) {
        std::unique_lock<std::mutex> held(receive_lock_, std::defer_lock);
        if (linux_epoll()) held.lock();
        const int64_t r = os::socket_accept(socket_, out, from, from_length);
        if (r == -EAGAIN_) untold_ |= POLLIN_;
        return r;
    }

    int64_t rcvtimeo_ns_ = 0;
    int64_t sndtimeo_ns_ = 0;

private:
    enum class State { Fresh, Connecting, Connected, Listening };
    static constexpr int kShutReceive = 1, kShutSend = 2;

    template <class F>
    int64_t block(GuestThread& t, bool dont_wait, int64_t timeout_ns, uint32_t want, F&& attempt) {
        const int64_t deadline = linux_sockets ? linux_deadline(timeout_ns)
                                 : timeout_ns  ? ticks_now() + timeout_ns * ticks_per_second() / 1000000000
                                               : 0;
        for (;;) {
            // Looked at before the attempt: what came before the shutdown is still read.
            const bool ended = want == POLLIN_ && (shut_ & kShutReceive);
            int64_t r = attempt();
            if (r != -EAGAIN_) return r;
            // (Linux: a datagram socket that does not wait is told EAGAIN.)
            if (ended && (type_ == SOCK_STREAM_ || !(nonblocking() || dont_wait))) return 0;
            if (nonblocking() || dont_wait) return -EAGAIN_;
            waiters_.add(&t);
            int64_t w = block_until(t, [&] { return (poll_mask() & (want | POLLERR_ | POLLHUP_)) != 0; }, deadline, "socket");
            waiters_.remove(&t);
            if (w == -EINTR_) return -EINTR_;
            if (w == -ETIMEDOUT_) return -EAGAIN_;
        }
    }

    // For a socket that is in an epoll with EPOLLET, under receive_lock_:

    // The watch alone does not say whether data is new (kWatchFollowsReceive).
    bool counts_data() const { return os::kWatchFollowsReceive && type_ == SOCK_STREAM_; }
    // Whether there is unread data that was not there at the last call;
    // `unknown` if the host does not say.
    bool new_data(bool unknown) {
        const int64_t available = os::socket_available(socket_);
        const uint64_t before = arrived_;
        arrived_ = received_ + static_cast<uint64_t>(std::max<int64_t>(0, available));
        return available < 0 ? unknown : available > 0 && arrived_ > before;
    }
    // The watch told of `events`; returns those that are new.
    uint32_t told(uint32_t events) {
        std::lock_guard<std::mutex> held(receive_lock_);
        found_alone_ = 0;
        if (events == ~0u) untold_ = ~poll_mask();
        else untold_ &= ~events;
        const bool data = !counts_data() || !(events & POLLIN_) || new_data(true);
        return data || events == ~0u ? events : events & ~POLLIN_;
    }
    // A UDP socket of IPv6 takes a plain IPv4 address on Linux. Windows wants
    // it in the socket's own family, as ::ffff:a.b.c.d, which is the same peer.
    const sockaddr* in_own_family(const sockaddr* address, os::AddressLength& length, sockaddr_storage& mapped) const {
        if (!linux_sockets || !address || type_ != SOCK_DGRAM_ || family_ != AF_INET6_ || address->sa_family != AF_INET) return address;
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
        std::memset(&mapped, 0, sizeof mapped);
        os::set_address_family(mapped, AF_INET6);
        auto* v6 = reinterpret_cast<sockaddr_in6*>(&mapped);
        v6->sin6_port = v4->sin_port;
        uint8_t* bytes = reinterpret_cast<uint8_t*>(&v6->sin6_addr);
        bytes[10] = bytes[11] = 0xff;
        std::memcpy(bytes + 12, &v4->sin_addr, 4);
        length = sizeof(sockaddr_in6);
        return reinterpret_cast<const sockaddr*>(&mapped);
    }

    static int64_t host_buffers(const kiovec* iov, size_t count, std::vector<os::SocketBuffer>& out) {
        for (size_t i = 0; i < count; ++i) {
            if (!iov[i].len) continue;
            if (!address_space().populate(iov[i].base, iov[i].len)) return -EFAULT_;
            out.push_back({reinterpret_cast<void*>(iov[i].base), static_cast<size_t>(iov[i].len)});
        }
        return 0;
    }

    os::Socket socket_;
    int family_, type_, protocol_;
    std::optional<os::SocketWatch> watch_;
    WaitQueue waiters_;
    std::mutex receive_lock_;  // around a receive and its count
    uint64_t received_ = 0;    // bytes, by the guest
    uint64_t arrived_ = 0;     // received_ and what was unread, at the last new_data()
    std::atomic<bool> edge_watched_{false};
    // What was not ready when the guest or told() saw it last: the watch owes a
    // signal for it, see look().
    std::atomic<uint32_t> untold_{~0u};
    int found_alone_ = 0;  // how often look() found something since the watch told of anything
    std::atomic<int> connect_error_{0};
    std::atomic<State> state_{State::Fresh};
    std::atomic<int> shut_{0};  // kShut...
};

// ---------------------------------------------------------------------------
// Host services behind AF_UNIX paths.

int64_t ServiceSocket::read(GuestThread& t, uint64_t buf, uint64_t len) {
    auto ready = [&] {
        std::lock_guard<std::mutex> held(lock_);
        return !pending_.empty() || finished_;
    };
    if (!ready()) {
        if (nonblocking()) return -EAGAIN_;
        waiters_.add(&t);
        int64_t w = block_until(t, ready, 0, "service");
        waiters_.remove(&t);
        if (w) return w;
    }
    std::lock_guard<std::mutex> held(lock_);
    size_t n = std::min<size_t>(pending_.size(), static_cast<size_t>(len));
    if (n && !guest_write(buf, pending_.data(), n)) return -EFAULT_;
    pending_.erase(0, n);
    return static_cast<int64_t>(n);
}

int64_t ServiceSocket::write(GuestThread&, uint64_t buf, uint64_t len) {
    std::string message(static_cast<size_t>(len), '\0');
    if (len && !guest_read(buf, message.data(), message.size())) return -EFAULT_;
    return send_message(message);
}

int64_t ServiceSocket::writev(GuestThread&, const std::vector<kiovec>& vecs) {
    std::string message;
    for (auto& v : vecs) {
        size_t at = message.size();
        message.resize(at + static_cast<size_t>(v.len));
        if (v.len && !guest_read(v.base, message.data() + at, static_cast<size_t>(v.len))) return -EFAULT_;
    }
    return send_message(message);
}

int64_t ServiceSocket::send_message(std::string_view message) {
    {
        std::lock_guard<std::mutex> held(lock_);
        if (finished_) return -EPIPE_;
    }
    if (handler_) handler_(*this, message);
    return static_cast<int64_t>(message.size());
}

void ServiceSocket::reply(const void* data, size_t len) {
    {
        std::lock_guard<std::mutex> held(lock_);
        pending_.append(static_cast<const char*>(data), len);
    }
    waiters_.wake_all();
}

void ServiceSocket::finish() {
    {
        std::lock_guard<std::mutex> held(lock_);
        finished_ = true;
    }
    waiters_.wake_all();
}

int64_t ServiceSocket::stat(kstat& st) {
    std::memset(&st, 0, sizeof st);
    st.st_mode = S_IFSOCK_ | 0777;
    st.st_nlink = 1;
    st.st_blksize = 4096;
    return 0;
}

uint32_t ServiceSocket::poll_mask() {
    std::lock_guard<std::mutex> held(lock_);
    uint32_t mask = finished_ ? 0 : POLLOUT_;
    if (!pending_.empty()) mask |= POLLIN_;
    if (finished_) mask |= POLLIN_ | POLLHUP_;
    return mask;
}

// ---------------------------------------------------------------------------
// AF_UNIX sockets between guest threads (and to host services).

class UnixSocketFile;

namespace {
std::mutex g_unix_lock;
std::map<std::string, std::weak_ptr<UnixSocketFile>> g_listeners;
std::map<std::string, std::function<ServiceSocket::Handler()>> g_services;
}  // namespace

class UnixSocketFile : public OpenFile {
public:
    explicit UnixSocketFile(int type) : type_(type) { assign_inode("unix:" + std::to_string(reinterpret_cast<uint64_t>(this))); }
    ~UnixSocketFile() override {
        if (!bound_.empty()) {
            std::lock_guard<std::mutex> held(g_unix_lock);
            auto it = g_listeners.find(bound_);
            if (it != g_listeners.end() && it->second.expired()) g_listeners.erase(it);
        }
    }

    int type() const { return type_; }
    std::shared_ptr<OpenFile> peer() {
        std::lock_guard<std::mutex> held(lock_);
        return peer_;
    }
    void set_peer(std::shared_ptr<OpenFile> peer, std::string peer_path) {
        std::lock_guard<std::mutex> held(lock_);
        peer_ = std::move(peer);
        pass_timeouts();
        peer_path_ = std::move(peer_path);
    }
    // The connection's data and space wake who waited for this socket before.
    void share_queues(PipeBuffer& in, PipeBuffer& out) {
        in.waiters = waiters_;
        out.waiters = space_waiters_;
    }
    const std::string& bound() const { return bound_; }
    std::string peer_path() {
        std::lock_guard<std::mutex> held(lock_);
        return peer_path_;
    }

    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override {
        auto p = peer();
        if (!p) return -ENOTCONN_;
        p->status_flags = (p->status_flags & ~O_NONBLOCK_) | (status_flags & O_NONBLOCK_);
        return p->read(t, buf, len);
    }
    int64_t readv(GuestThread& t, const std::vector<kiovec>& vecs) override {
        auto p = peer();
        if (!p) return -ENOTCONN_;
        p->status_flags = (p->status_flags & ~O_NONBLOCK_) | (status_flags & O_NONBLOCK_);
        return p->readv(t, vecs);
    }
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override {
        auto p = peer();
        if (!p) return type_ == SOCK_STREAM_ ? -ENOTCONN_ : -EDESTADDRREQ_;
        p->status_flags = (p->status_flags & ~O_NONBLOCK_) | (status_flags & O_NONBLOCK_);
        return p->write(t, buf, len);
    }
    int64_t writev(GuestThread& t, const std::vector<kiovec>& vecs) override {
        auto p = peer();
        if (!p) return type_ == SOCK_STREAM_ ? -ENOTCONN_ : -EDESTADDRREQ_;
        return p->writev(t, vecs);
    }
    int64_t stat(kstat& st) override {
        std::memset(&st, 0, sizeof st);
        st.st_mode = S_IFSOCK_ | 0777;
        st.st_nlink = 1;
        st.st_ino = inode();
        st.st_blksize = 4096;
        return 0;
    }
    void wait_queues(uint32_t events, std::vector<WaitQueue>& out) override {
        if (auto p = peer()) return p->wait_queues(events, out);
        out.push_back(waiters_);
        if (events & kWriteEvents) out.push_back(space_waiters_);
    }
    uint64_t edges(uint32_t events) override {
        if (auto p = peer()) return p->edges(events);
        return waiters_.edges(events);
    }
    int64_t ioctl(GuestThread& t, uint64_t request, uint64_t arg) override {
        if (auto p = peer()) return p->ioctl(t, request, arg);
        return OpenFile::ioctl(t, request, arg);
    }
    uint32_t poll_mask() override {
        if (auto p = peer()) return p->poll_mask();
        std::lock_guard<std::mutex> held(lock_);
        const uint32_t ended = (receive_shut_ ? POLLIN_ | POLLRDHUP_ : 0) | (receive_shut_ && send_shut_ ? POLLHUP_ : 0);
        if (listening_) return (backlog_.empty() ? 0 : POLLIN_) | ended;
        return POLLOUT_ | POLLHUP_ | ended;
    }
    WaitQueue* wait_queue() override {
        if (auto p = peer()) return p->wait_queue();
        return &waiters_;
    }
    WaitQueue* write_queue() override {
        auto p = peer();
        return p ? p->write_queue() : nullptr;
    }

    int64_t bind(const std::string& path, const std::shared_ptr<UnixSocketFile>& self) {
        std::lock_guard<std::mutex> held(g_unix_lock);
        auto it = g_listeners.find(path);
        if (it != g_listeners.end() && !it->second.expired()) return -EADDRINUSE_;
        g_listeners[path] = self;
        bound_ = path;
        return 0;
    }
    int64_t listen() {
        if (bound_.empty()) return -EINVAL_;
        std::lock_guard<std::mutex> held(lock_);
        listening_ = true;
        return 0;
    }
    void enqueue(std::shared_ptr<UnixSocketFile> connection) {
        {
            std::lock_guard<std::mutex> held(lock_);
            backlog_.push_back(std::move(connection));
        }
        waiters_.wake_all();
    }
    bool is_listening() {
        std::lock_guard<std::mutex> held(lock_);
        return listening_;
    }
    // shutdown() of a socket that is not connected (use_linux_shutdown).
    void shutdown(int how) {
        {
            std::lock_guard<std::mutex> held(lock_);
            receive_shut_ |= how != SHUT_WR_;
            send_shut_ |= how != SHUT_RD_;
        }
        waiters_.wake_all();
    }
    bool refuses_clients() {
        std::lock_guard<std::mutex> held(lock_);
        return receive_shut_;
    }
    // SO_RCVTIMEO and SO_SNDTIMEO.
    void set_timeout(bool receiving, int64_t ns) {
        std::lock_guard<std::mutex> held(lock_);
        (receiving ? rcvtimeo_ns_ : sndtimeo_ns_) = ns;
        pass_timeouts();
    }
    int64_t timeout(bool receiving) {
        std::lock_guard<std::mutex> held(lock_);
        return receiving ? rcvtimeo_ns_ : sndtimeo_ns_;
    }
    int64_t accept(GuestThread& t, std::shared_ptr<UnixSocketFile>& out) {
        auto take = [&] {
            std::lock_guard<std::mutex> held(lock_);
            if (backlog_.empty()) return receive_shut_;
            out = backlog_.front();
            backlog_.pop_front();
            return true;
        };
        if (!is_listening()) return -EINVAL_;
        if (take()) return out ? 0 : -EINVAL_;
        if (nonblocking()) return -EAGAIN_;
        waiters_.add(&t);
        int64_t w = block_until(t, take, linux_deadline(timeout(true)), "accept");
        waiters_.remove(&t);
        if (w == -ETIMEDOUT_) return -EAGAIN_;
        return w || out ? w : -EINVAL_;
    }

private:
    void pass_timeouts() {
        if (auto* p = dynamic_cast<PipeFile*>(peer_.get())) {
            p->rcvtimeo_ns_ = rcvtimeo_ns_;
            p->sndtimeo_ns_ = sndtimeo_ns_;
        }
    }

    int type_;
    std::mutex lock_;
    std::shared_ptr<OpenFile> peer_;
    std::string peer_path_;
    std::string bound_;
    bool listening_ = false;
    bool receive_shut_ = false, send_shut_ = false;
    int64_t rcvtimeo_ns_ = 0, sndtimeo_ns_ = 0;
    std::deque<std::shared_ptr<UnixSocketFile>> backlog_;
    WaitQueue waiters_, space_waiters_;
};

void register_unix_service(const std::string& path, std::function<ServiceSocket::Handler()> make) {
    std::lock_guard<std::mutex> held(g_unix_lock);
    g_services[path] = std::move(make);
}

namespace {

// sockaddr_un -> a registry key: a path, or '@' + an abstract name.
int64_t unix_path(uint64_t addr, uint32_t len, std::string& out) {
    if (len < 2 || len > 110) return -EINVAL_;
    char bytes[110] = {};
    if (!guest_read(addr, bytes, len)) return -EFAULT_;
    uint16_t family;
    std::memcpy(&family, bytes, 2);
    if (family != AF_UNIX_) return -EAFNOSUPPORT_;
    if (len == 2) return -EINVAL_;
    if (bytes[2] == 0) {
        out = "@" + std::string(bytes + 3, len - 3);
        while (!out.empty() && out.back() == 0) out.pop_back();
        return 0;
    }
    out.assign(bytes + 2, strnlen(bytes + 2, len - 2));
    out = Vfs::normalize(process().cwd, out);
    return 0;
}

std::string unix_address(const std::string& path) {
    std::string out(2, '\0');
    uint16_t family = AF_UNIX_;
    std::memcpy(out.data(), &family, 2);
    if (path.empty()) return out;
    if (path[0] == '@') {
        out.push_back('\0');
        out += path.substr(1);
    } else {
        out += path;
        out.push_back('\0');
    }
    return out;
}

// One direction of a local connection.
std::shared_ptr<PipeBuffer> make_buffer(int type) {
    auto buffer = std::make_shared<PipeBuffer>();
    if (linux_sockets && type != SOCK_STREAM_) {
        buffer->type = type == SOCK_SEQPACKET_ ? SOCK_SEQPACKET_ : SOCK_DGRAM_;
        buffer->capacity = 212992;  // Linux's net.core.wmem_default: the longest message, too
    }
    return buffer;
}

int64_t unix_connect(GuestThread&, const std::shared_ptr<UnixSocketFile>& self, const std::string& path) {
    if (self->peer()) return -EISCONN_;
    std::function<ServiceSocket::Handler()> service;
    std::shared_ptr<UnixSocketFile> listener;
    {
        std::lock_guard<std::mutex> held(g_unix_lock);
        if (auto it = g_services.find(path); it != g_services.end()) service = it->second;
        else if (auto at = g_listeners.find(path); at != g_listeners.end()) listener = at->second.lock();
    }
    if (service) {
        self->set_peer(std::make_shared<ServiceSocket>(service()), path);
        TRACE("net", "unix connect %s -> host service", path.c_str());
        return 0;
    }
    if (!listener || !listener->is_listening()) {
        TRACE("net", "unix connect %s refused", path.c_str());
        return path[0] == '@' ? -ECONNREFUSED_ : -ENOENT_;
    }
    if (listener->type() != self->type()) return -EPROTOTYPE_;
    if (listener->refuses_clients()) return -ECONNREFUSED_;
    auto a = make_buffer(self->type());
    auto b = make_buffer(self->type());
    auto client_end = std::make_shared<PipeFile>(b, a, true);
    auto server_end = std::make_shared<PipeFile>(a, b, true);
    auto accepted = std::make_shared<UnixSocketFile>(self->type());
    if (linux_epoll()) self->share_queues(*b, *a);
    accepted->set_peer(server_end, self->bound());
    self->set_peer(client_end, path);
    listener->enqueue(accepted);
    TRACE("net", "unix connect %s", path.c_str());
    return 0;
}

// ---------------------------------------------------------------------------
// Built-in services.

// /dev/socket/logdw: liblog's datagrams become log lines.
ServiceSocket::Handler logd_writer() {
    return [](ServiceSocket&, std::string_view message) {
        // android_log_header_t: id u8, tid u16, realtime {sec u32, nsec u32}
        if (message.size() < 11) return;
        uint8_t id = static_cast<uint8_t>(message[0]);
        uint16_t tid;
        std::memcpy(&tid, message.data() + 1, 2);
        std::string_view body = message.substr(11);
        if (id == 2 || id == 5 || id == 6 || body.size() < 2) return;  // binary event/stats/security buffers
        static const char kLevels[] = "??VDIWEFS";
        uint8_t priority = static_cast<uint8_t>(body[0]);
        std::string_view rest = body.substr(1);
        size_t tag_end = rest.find('\0');
        if (tag_end == std::string_view::npos) return;
        std::string_view tag = rest.substr(0, tag_end);
        std::string_view text = rest.substr(tag_end + 1);
        while (!text.empty() && (text.back() == '\0' || text.back() == '\n')) text.remove_suffix(1);
        char prefix[96];
        int n = std::snprintf(prefix, sizeof prefix, "%c/%.*s(%5u): ", priority < 9 ? kLevels[priority] : '?',
                              static_cast<int>(std::min<size_t>(tag.size(), 48)), tag.data(), tid);
        // One log line per text line, like logcat.
        size_t at = 0;
        do {
            size_t nl = text.find('\n', at);
            std::string_view line = text.substr(at, nl == std::string_view::npos ? std::string_view::npos : nl - at);
            std::string out(prefix, static_cast<size_t>(n));
            out.append(line);
            out.push_back('\n');
            log_raw(out.data(), out.size());
            at = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        } while (at <= text.size());
    };
}

void put_be32(std::string& out, uint32_t value) {
    uint32_t be = htonl(value);
    out.append(reinterpret_cast<const char*>(&be), 4);
}

// /dev/socket/dnsproxyd: netd's resolver protocol, answered by the host
// resolver. Only getaddrinfo is served; other requests fail cleanly.
ServiceSocket::Handler dns_proxy() {
    auto buffer = std::make_shared<std::string>();
    return [buffer](ServiceSocket& socket, std::string_view message) {
        buffer->append(message);
        size_t end = buffer->find('\0');
        if (end == std::string::npos) return;
        std::string command = buffer->substr(0, end);
        buffer->erase(0, end + 1);
        char host[1025] = {}, service[256] = {};
        int flags = 0, family = 0, socktype = 0, protocol = 0;
        unsigned netid = 0;
        std::string response;
        if (std::sscanf(command.c_str(), "getaddrinfo %1024s %255s %d %d %d %d %u", host, service, &flags, &family,
                        &socktype, &protocol, &netid) >= 6) {
            addrinfo hints{};
            hints.ai_flags = flags == -1 ? 0 : (flags & (AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST));
            hints.ai_family = family == -1 ? AF_UNSPEC : (family == kLinuxAfInet6 ? AF_INET6 : family);
            hints.ai_socktype = socktype == -1 ? 0 : socktype;
            hints.ai_protocol = protocol == -1 ? 0 : protocol;
            addrinfo* result = nullptr;
            const char* node = std::strcmp(host, "^") == 0 ? nullptr : host;
            const char* serv = std::strcmp(service, "^") == 0 ? nullptr : service;
            int rc = getaddrinfo(node, serv, &hints, &result);
            LOGD("net", "dns %s -> %d", node ? node : "(null)", rc);
            if (rc != 0) {
                response.assign("401", 4);
                put_be32(response, 4);
                put_be32(response, 7);  // EAI_NODATA
            } else {
                response.assign("222", 4);
                for (addrinfo* ai = result; ai; ai = ai->ai_next) {
                    std::string address = to_guest_address(ai->ai_addr, ai->ai_addrlen);
                    put_be32(response, 1);
                    put_be32(response, static_cast<uint32_t>(ai->ai_flags));
                    put_be32(response, ai->ai_family == AF_INET6 ? kLinuxAfInet6 : static_cast<uint32_t>(ai->ai_family));
                    put_be32(response, static_cast<uint32_t>(ai->ai_socktype));
                    put_be32(response, static_cast<uint32_t>(ai->ai_protocol));
                    put_be32(response, static_cast<uint32_t>(address.size()));
                    response += address;
                    if (ai->ai_canonname) {
                        put_be32(response, static_cast<uint32_t>(std::strlen(ai->ai_canonname) + 1));
                        response.append(ai->ai_canonname, std::strlen(ai->ai_canonname) + 1);
                    } else {
                        put_be32(response, 0);
                    }
                }
                put_be32(response, 0);
                freeaddrinfo(result);
            }
        } else {
            LOGD("net", "dnsproxyd: unsupported request '%s'", command.c_str());
            response.assign("500", 4);
            put_be32(response, 4);
            put_be32(response, 7);
        }
        socket.reply(response.data(), response.size());
        socket.finish();
    };
}

// ---------------------------------------------------------------------------
// Socket options.

int64_t set_option(SocketFile& s, int level, int name, uint64_t value_addr, uint32_t len) {
    int32_t value = 0;
    if (len >= 4) guest_read(value_addr, &value, 4);
    auto host_set = [&](int host_level, int host_name, const void* data, os::AddressLength size) -> int64_t {
        if (setsockopt(s.socket(), host_level, host_name, static_cast<const char*>(data), size) != 0)
            return os::socket_errno();
        return 0;
    };
    if (level == SOL_SOCKET_) {
        switch (name) {
            case SO_KEEPALIVE_: return host_set(SOL_SOCKET, SO_KEEPALIVE, &value, 4);
            case SO_BROADCAST_: return host_set(SOL_SOCKET, SO_BROADCAST, &value, 4);
            case SO_SNDBUF_: return host_set(SOL_SOCKET, SO_SNDBUF, &value, 4);
            case SO_RCVBUF_: return host_set(SOL_SOCKET, SO_RCVBUF, &value, 4);
            case SO_OOBINLINE_: return host_set(SOL_SOCKET, SO_OOBINLINE, &value, 4);
            case SO_LINGER_: {
                klinger l{};
                if (!guest_read(value_addr, &l, sizeof l)) return -EFAULT_;
                linger host{};
                host.l_onoff = static_cast<decltype(host.l_onoff)>(l.l_onoff);
                host.l_linger = static_cast<decltype(host.l_linger)>(l.l_linger);
#ifdef __APPLE__
                return host_set(SOL_SOCKET, SO_LINGER_SEC, &host, sizeof host);  // SO_LINGER counts clock ticks
#else
                return host_set(SOL_SOCKET, SO_LINGER, &host, sizeof host);
#endif
            }
            case SO_RCVTIMEO_:
            case SO_SNDTIMEO_: {
                ktimeval tv{};
                if (!guest_read(value_addr, &tv, sizeof tv)) return -EFAULT_;
                int64_t ns = timeout_ns(tv);
                (name == SO_RCVTIMEO_ ? s.rcvtimeo_ns_ : s.sndtimeo_ns_) = ns;
                return 0;
            }
#ifndef _WIN32
            case SO_REUSEADDR_: return host_set(SOL_SOCKET, SO_REUSEADDR, &value, 4);
#endif
            default:
                // SO_REUSEADDR (Windows' version would allow port stealing),
                // SO_REUSEPORT, SO_PASSCRED, priorities: accepted.
                return 0;
        }
    }
    if (level == IPPROTO_TCP_) {
        switch (name) {
            case TCP_NODELAY_: return host_set(IPPROTO_TCP, TCP_NODELAY, &value, 4);
#ifdef __APPLE__
            case TCP_KEEPIDLE_: return host_set(IPPROTO_TCP, TCP_KEEPALIVE, &value, 4);
#else
            case TCP_KEEPIDLE_: return host_set(IPPROTO_TCP, TCP_KEEPIDLE, &value, 4);
#endif
            case TCP_KEEPINTVL_: return host_set(IPPROTO_TCP, TCP_KEEPINTVL, &value, 4);
            case TCP_KEEPCNT_: return host_set(IPPROTO_TCP, TCP_KEEPCNT, &value, 4);
            default: return 0;
        }
    }
    if (level == IPPROTO_IPV6_ && name == 26) return host_set(IPPROTO_IPV6, IPV6_V6ONLY, &value, 4);
    return 0;
}

int64_t get_option(SocketFile& s, int level, int name, uint64_t value_addr, uint64_t len_addr) {
    uint32_t room = 0;
    if (!guest_read(len_addr, &room, 4)) return -EFAULT_;
    auto put = [&](const void* data, uint32_t size) -> int64_t {
        if (!guest_write(value_addr, data, std::min(room, size))) return -EFAULT_;
        uint32_t actual = std::min(room, size);
        return guest_write(len_addr, &actual, 4) ? 0 : -EFAULT_;
    };
    auto host_int = [&](int host_level, int host_name) -> int64_t {
        int value = 0;
        os::AddressLength size = sizeof value;
        if (getsockopt(s.socket(), host_level, host_name, reinterpret_cast<char*>(&value), &size) != 0)
            return os::socket_errno();
        // macOS returns a switch's own bit where Linux returns 1.
        const bool amount = host_level == SOL_SOCKET && (host_name == SO_SNDBUF || host_name == SO_RCVBUF);
        int32_t v = amount ? value : value != 0;
        return put(&v, 4);
    };
    if (level == SOL_SOCKET_) {
        switch (name) {
            case SO_ERROR_: {
                int32_t error = static_cast<int32_t>(-s.take_error());
                return put(&error, 4);
            }
            case SO_TYPE_: {
                int32_t v = s.type();
                return put(&v, 4);
            }
            case SO_DOMAIN_: {
                int32_t v = s.family();
                return put(&v, 4);
            }
            case SO_PROTOCOL_: {
                int32_t v = s.protocol() ? s.protocol() : (s.type() == SOCK_STREAM_ ? IPPROTO_TCP_ : IPPROTO_UDP_);
                return put(&v, 4);
            }
            case SO_ACCEPTCONN_: {
                int32_t v = s.listening() ? 1 : 0;
                return put(&v, 4);
            }
            case SO_SNDBUF_: return host_int(SOL_SOCKET, SO_SNDBUF);
            case SO_RCVBUF_: return host_int(SOL_SOCKET, SO_RCVBUF);
            case SO_KEEPALIVE_: return host_int(SOL_SOCKET, SO_KEEPALIVE);
            case SO_RCVTIMEO_:
            case SO_SNDTIMEO_: {
                int64_t ns = name == SO_RCVTIMEO_ ? s.rcvtimeo_ns_ : s.sndtimeo_ns_;
                ktimeval tv{ns / 1000000000, (ns % 1000000000) / 1000};
                return put(&tv, sizeof tv);
            }
            default: {
                int32_t zero = 0;
                return put(&zero, 4);
            }
        }
    }
    if (level == IPPROTO_TCP_ && name == TCP_NODELAY_) return host_int(IPPROTO_TCP, TCP_NODELAY);
    if (linux_sockets && level == IPPROTO_IPV6_ && name == 26 && s.family() == AF_INET6_) return host_int(IPPROTO_IPV6, IPV6_V6ONLY);
    int32_t zero = 0;
    return put(&zero, 4);
}

int64_t read_iovecs(uint64_t addr, uint64_t count, std::vector<kiovec>& out) {
    if (count > 1024) return -EINVAL_;
    out.resize(static_cast<size_t>(count));
    if (count && !guest_read(addr, out.data(), out.size() * sizeof(kiovec))) return -EFAULT_;
    return 0;
}

// The open files behind the descriptors in a message's SCM_RIGHTS (Linux's
// __scm_send). They stay open until somebody has received them.
int64_t files_to_pass(const kmsghdr& msg, OpenFiles& files) {
    if (msg.msg_controllen > 131072) return -ENOBUFS_;  // net.core.optmem_max
    std::vector<uint8_t> control(static_cast<size_t>(msg.msg_controllen));
    if (!guest_read(msg.msg_control, control.data(), control.size())) return -EFAULT_;
    for (size_t at = 0; at + sizeof(kcmsghdr) <= control.size();) {
        kcmsghdr head;
        std::memcpy(&head, control.data() + at, sizeof head);
        if (head.cmsg_len < sizeof head || head.cmsg_len > control.size() - at) return -EINVAL_;
        if (head.cmsg_level == SOL_SOCKET_ && head.cmsg_type == SCM_RIGHTS_) {
            std::vector<int32_t> list(static_cast<size_t>(head.cmsg_len - sizeof head) / sizeof(int32_t));
            if (files.size() + list.size() > 253) return -EINVAL_;  // SCM_MAX_FD
            std::memcpy(list.data(), control.data() + at + sizeof head, list.size() * sizeof(int32_t));
            for (const int32_t fd : list) {
                auto file = fds().get(fd);
                if (!file) return -EBADF_;
                files.push_back(std::move(file));
            }
        }
        at += static_cast<size_t>(head.cmsg_len + 7) & ~size_t{7};
    }
    // As many as may be open (RLIMIT_NOFILE, kernel.cpp).
    return !files.empty() && PipeBuffer::on_way > 32768 ? -ETOOMANYREFS_ : 0;
}

// Opens the files that came with a message as descriptors, as many as
// msg_control has room for (Linux's scm_detach_fds). Returns the new msg_controllen.
uint64_t receive_files(const OpenFiles& files, const kmsghdr& msg, int flags, int& out_flags) {
    const uint64_t room = msg.msg_control && msg.msg_controllen > sizeof(kcmsghdr) ? (msg.msg_controllen - sizeof(kcmsghdr)) / sizeof(int32_t) : 0;
    kcmsghdr head{sizeof(kcmsghdr), SOL_SOCKET_, SCM_RIGHTS_};
    size_t n = 0;
    for (; n < files.size() && n < room; ++n) {
        const int32_t fd = fds().install(files[n], (flags & MSG_CMSG_CLOEXEC_) != 0);
        if (fd < 0) break;
        if (!guest_write(msg.msg_control + head.cmsg_len, &fd, sizeof fd)) {
            fds().close(fd);
            break;
        }
        head.cmsg_len += sizeof fd;
    }
    if (n < files.size()) out_flags |= MSG_CTRUNC_;
    if (!n) return 0;
    guest_write(msg.msg_control, &head, sizeof head);
    return std::min<uint64_t>(msg.msg_controllen, (head.cmsg_len + 7) & ~uint64_t{7});
}

int64_t send_message(GuestThread& t, int fd, const kmsghdr& msg, const std::vector<kiovec>& iov, int flags) {
    auto file = fds().get(fd);
    if (!file) return -EBADF_;
    if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
        sockaddr_storage to{};
        os::AddressLength to_len = 0;
        if (msg.msg_name && msg.msg_namelen) {
            std::vector<uint8_t> bytes(msg.msg_namelen);
            if (!guest_read(msg.msg_name, bytes.data(), bytes.size())) return -EFAULT_;
            if (int64_t e = to_host_address(bytes.data(), bytes.size(), to, to_len)) return e;
        }
        return s->send(t, iov.data(), iov.size(), flags, to_len ? reinterpret_cast<sockaddr*>(&to) : nullptr, to_len);
    }
    OpenFiles files;
    if (linux_sockets && msg.msg_controllen)
        if (int64_t e = files_to_pass(msg, files)) return e;
    std::shared_ptr<OpenFile> target = file;
    if (auto* u = dynamic_cast<UnixSocketFile*>(file.get())) {
        target = u->peer();
        if (!target && msg.msg_name && msg.msg_namelen) {
            // An unconnected datagram socket sending to a path.
            std::string path;
            if (int64_t e = unix_path(msg.msg_name, msg.msg_namelen, path)) return e;
            auto temp = std::make_shared<UnixSocketFile>(u->type());
            if (int64_t e = unix_connect(t, temp, path)) return e;
            target = temp->peer();
        }
        if (!target) return -ENOTCONN_;
    }
    if (linux_sockets && file->nonblocking()) flags |= MSG_DONTWAIT_;
    if (auto* p = linux_shutdown() || !files.empty() ? dynamic_cast<PipeFile*>(target.get()) : nullptr; p && p->is_socket())
        return p->send(t, iov, flags, std::move(files));
    return target->writev(t, iov);
}

// SO_RCVTIMEO and SO_SNDTIMEO of a local socket.
void set_local_timeout(OpenFile& file, bool receiving, int64_t ns) {
    if (auto* u = dynamic_cast<UnixSocketFile*>(&file)) u->set_timeout(receiving, ns);
    else if (auto* p = dynamic_cast<PipeFile*>(&file)) (receiving ? p->rcvtimeo_ns_ : p->sndtimeo_ns_) = ns;
}
int64_t local_timeout(OpenFile& file, bool receiving) {
    if (auto* u = dynamic_cast<UnixSocketFile*>(&file)) return u->timeout(receiving);
    if (auto* p = dynamic_cast<PipeFile*>(&file)) return receiving ? p->rcvtimeo_ns_ : p->sndtimeo_ns_;
    return 0;
}

// Receives into `iov`; the source address goes to (name, name_len_addr) when
// both are given (zero length for AF_UNIX peers).
int64_t receive_message(GuestThread& t, int fd, std::vector<kiovec>& iov, int flags, uint64_t name,
                        uint64_t name_len_addr, int& out_flags, OpenFiles* files = nullptr) {
    auto file = fds().get(fd);
    if (!file) return -EBADF_;
    int64_t r;
    if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
        r = s->receive(t, iov.data(), iov.size(), flags, name, name ? name_len_addr : 0, &out_flags);
    } else {
        std::shared_ptr<OpenFile> source = file;
        if (auto* u = dynamic_cast<UnixSocketFile*>(file.get())) {
            source = u->peer();
            if (!source) return -ENOTCONN_;
        }
        if (auto* p = linux_sockets ? dynamic_cast<PipeFile*>(source.get()) : nullptr; p && p->is_socket()) {
            r = p->receive(t, iov, flags | (file->nonblocking() ? MSG_DONTWAIT_ : 0), out_flags, files);
            uint32_t none = 0;
            if (r >= 0 && name && name_len_addr) guest_write(name_len_addr, &none, 4);
            return r;
        }
        uint32_t saved = source->status_flags;
        if (flags & MSG_DONTWAIT_) source->status_flags |= O_NONBLOCK_;
        r = 0;
        for (size_t i = 0; i < iov.size(); ++i) {
            if (!iov[i].len) continue;
            if (r > 0 && !(source->poll_mask() & POLLIN_)) break;
            int64_t got = source->read(t, iov[i].base, iov[i].len);
            if (got < 0) {
                if (!r) r = got;
                break;
            }
            r += got;
            if (static_cast<uint64_t>(got) < iov[i].len) break;
        }
        source->status_flags = saved;
        uint32_t zero = 0;
        if (name && name_len_addr) guest_write(name_len_addr, &zero, 4);
    }
    return r;
}

int64_t do_sendmsg(GuestThread& t, int fd, uint64_t msg_addr, int flags) {
    kmsghdr msg{};
    if (!guest_read(msg_addr, &msg, sizeof msg)) return -EFAULT_;
    std::vector<kiovec> iov;
    if (int64_t e = read_iovecs(msg.msg_iov, msg.msg_iovlen, iov)) return e;
    return send_message(t, fd, msg, iov, flags);
}

int64_t do_recvmsg(GuestThread& t, int fd, uint64_t msg_addr, int flags) {
    kmsghdr msg{};
    if (!guest_read(msg_addr, &msg, sizeof msg)) return -EFAULT_;
    std::vector<kiovec> iov;
    if (int64_t e = read_iovecs(msg.msg_iov, msg.msg_iovlen, iov)) return e;
    int out_flags = 0;
    OpenFiles files;
    int64_t r = receive_message(t, fd, iov, flags, msg.msg_name, msg_addr + offsetof(kmsghdr, msg_namelen), out_flags, &files);
    if (r < 0) return r;
    const uint64_t control = files.empty() ? 0 : receive_files(files, msg, flags, out_flags);
    if (linux_sockets) out_flags |= flags & MSG_CMSG_CLOEXEC_;
    guest_write(msg_addr + offsetof(kmsghdr, msg_controllen), &control, 8);
    guest_write(msg_addr + offsetof(kmsghdr, msg_flags), &out_flags, 4);
    return r;
}

}  // namespace

void net_init() {
    os::sockets_init();
    register_unix_service("/dev/socket/logdw", logd_writer);
    register_unix_service("/dev/socket/dnsproxyd", dns_proxy);
}

int64_t sys_net(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled) {
    handled = true;
    int fd = static_cast<int>(static_cast<int32_t>(a[0]));
    switch (nr) {
        case 198: {  // socket(domain, type, protocol)
            int domain = static_cast<int>(a[0]);
            int type = static_cast<int>(a[1]) & 0xf;
            bool nonblock = (a[1] & SOCK_NONBLOCK_) != 0, cloexec = (a[1] & SOCK_CLOEXEC_) != 0;
            int protocol = static_cast<int>(a[2]);
            std::shared_ptr<OpenFile> file;
            if (domain == AF_UNIX_) {
                if (type != SOCK_STREAM_ && type != SOCK_DGRAM_ && type != SOCK_SEQPACKET_) return -EINVAL_;
                file = std::make_shared<UnixSocketFile>(type);
            } else if (domain == AF_INET_ || domain == AF_INET6_) {
                if (type != SOCK_STREAM_ && type != SOCK_DGRAM_) return -EPROTONOSUPPORT_;
                os::Socket s;
                if (int64_t e = os::socket_open(domain == AF_INET6_ ? AF_INET6 : AF_INET, type == SOCK_STREAM_ ? SOCK_STREAM : SOCK_DGRAM,
                                                protocol, s))
                    return e;
                // Linux' IPv6 sockets speak IPv4, too (::ffff:a.b.c.d), until
                // they are told not to. Windows' have to be asked to.
                const int only = 0;
                if (linux_sockets && domain == AF_INET6_) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&only), sizeof only);
                file = std::make_shared<SocketFile>(s, domain, type, protocol);
            } else {
                TRACE("net", "socket(%d, %d) unsupported", domain, type);
                return -EAFNOSUPPORT_;
            }
            file->status_flags = O_RDWR_ | (nonblock ? O_NONBLOCK_ : 0);
            int r = fds().install(file, cloexec);
            TRACE("net", "socket(%d, %d, %d) = %d", domain, type, protocol, r);
            return r;
        }
        case 199: {  // socketpair
            if (a[0] != AF_UNIX_) return -EAFNOSUPPORT_;
            auto x = make_buffer(static_cast<int>(a[1]) & 0xf);
            auto y = make_buffer(static_cast<int>(a[1]) & 0xf);
            auto one = std::make_shared<PipeFile>(x, y, true);
            auto two = std::make_shared<PipeFile>(y, x, true);
            uint32_t flags = (a[1] & SOCK_NONBLOCK_) ? O_NONBLOCK_ : 0;
            one->status_flags = two->status_flags = O_RDWR_ | flags;
            bool cloexec = (a[1] & SOCK_CLOEXEC_) != 0;
            int32_t pair[2] = {fds().install(one, cloexec), fds().install(two, cloexec)};
            if (!guest_write(a[3], pair, sizeof pair)) return -EFAULT_;
            return 0;
        }
        case 200:    // bind
        case 203: {  // connect
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
                uint32_t len = static_cast<uint32_t>(std::min<uint64_t>(a[2], 128));
                std::vector<uint8_t> bytes(len);
                if (!guest_read(a[1], bytes.data(), len)) return -EFAULT_;
                if (linux_sockets && nr == 203 && s->type() == SOCK_DGRAM_ && len >= 2 && !bytes[0] && !bytes[1])  // AF_UNSPEC
                    return os::socket_disconnect(s->socket(), s->family() == AF_INET6_ ? AF_INET6 : AF_INET);
                sockaddr_storage address{};
                os::AddressLength address_len = 0;
                if (int64_t e = to_host_address(bytes.data(), len, address, address_len)) return e;
                if (nr == 200) {
                    if (::bind(s->socket(), reinterpret_cast<sockaddr*>(&address), address_len) != 0)
                        return os::socket_errno();
                    s->mark_bound();
                    return 0;
                }
                s->expect_signals();
                int64_t r = s->connect(t, reinterpret_cast<sockaddr*>(&address), address_len);
                TRACE("net", "connect(%d) = %lld", fd, (long long)r);
                return r;
            }
            auto unix_file = std::dynamic_pointer_cast<UnixSocketFile>(file);
            if (!unix_file) return -ENOTSOCK_;
            std::string path;
            if (int64_t e = unix_path(a[1], static_cast<uint32_t>(a[2]), path)) return e;
            if (nr == 200) return unix_file->bind(path, unix_file);
            return unix_connect(t, unix_file, path);
        }
        case 201: {  // listen
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
                if (::listen(s->socket(), static_cast<int>(a[1]) > 0 ? static_cast<int>(a[1]) : SOMAXCONN) != 0)
                    return os::socket_errno();
                s->mark_listening();
                return 0;
            }
            if (auto* u = dynamic_cast<UnixSocketFile*>(file.get())) return u->listen();
            return -ENOTSOCK_;
        }
        case 202:    // accept
        case 242: {  // accept4
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            int flags = nr == 242 ? static_cast<int>(a[3]) : 0;
            std::shared_ptr<OpenFile> accepted;
            std::string peer_address;
            if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
                if (!s->listening()) return -EINVAL_;
                const int64_t deadline = linux_deadline(s->rcvtimeo_ns_);
                for (;;) {
                    sockaddr_storage address{};
                    os::AddressLength len = 0;
                    os::Socket c;
                    const int64_t error = s->accept(c, address, len);
                    if (error == 0) {
                        auto connection = std::make_shared<SocketFile>(c, s->family(), s->type(), s->protocol());
                        connection->mark_connected();
                        accepted = connection;
                        peer_address = to_guest_address(reinterpret_cast<sockaddr*>(&address), len);
                        break;
                    }
                    if (error != -EAGAIN_) return error;
                    if (s->nonblocking()) return -EAGAIN_;
                    s->wait_queue()->add(&t);
                    int64_t w = block_until(t, [&] { return (s->poll_mask() & POLLIN_) != 0 || !s->listening(); }, deadline, "accept");
                    s->wait_queue()->remove(&t);
                    if (w == -ETIMEDOUT_) return -EAGAIN_;
                    if (w) return w;
                    if (!s->listening()) return -EINVAL_;  // shut down meanwhile
                }
            } else if (auto* u = dynamic_cast<UnixSocketFile*>(file.get())) {
                std::shared_ptr<UnixSocketFile> connection;
                if (int64_t e = u->accept(t, connection)) return e;
                peer_address = unix_address(connection->peer_path());
                accepted = connection;
            } else {
                return -ENOTSOCK_;
            }
            accepted->status_flags = O_RDWR_ | ((flags & SOCK_NONBLOCK_) ? O_NONBLOCK_ : 0);
            if (a[1]) put_address(a[1], a[2], peer_address);
            return fds().install(accepted, (flags & SOCK_CLOEXEC_) != 0);
        }
        case 204:    // getsockname
        case 205: {  // getpeername
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
                sockaddr_storage address{};
                os::AddressLength len = sizeof address;
                int rc = nr == 204 ? getsockname(s->socket(), reinterpret_cast<sockaddr*>(&address), &len)
                                   : getpeername(s->socket(), reinterpret_cast<sockaddr*>(&address), &len);
                if (rc != 0) {
                    const int64_t error = os::socket_errno();
                    // Without a port yet: Windows has no name for it, Linux one of zeros.
                    if (!linux_sockets || nr != 204 || error != -EINVAL_) return error;
                    std::memset(&address, 0, sizeof address);
                    os::set_address_family(address, s->family() == AF_INET6_ ? AF_INET6 : AF_INET);
                    len = s->family() == AF_INET6_ ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
                }
                return put_address(a[1], a[2], to_guest_address(reinterpret_cast<sockaddr*>(&address), len));
            }
            if (auto* u = dynamic_cast<UnixSocketFile*>(file.get())) {
                if (nr == 205 && !u->peer()) return -ENOTCONN_;
                return put_address(a[1], a[2], unix_address(nr == 204 ? u->bound() : u->peer_path()));
            }
            if (auto* p = dynamic_cast<PipeFile*>(file.get()); p && p->is_socket()) return put_address(a[1], a[2], unix_address(""));
            return -ENOTSOCK_;
        }
        case 206: {  // sendto(fd, buf, len, flags, addr, addrlen)
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            kiovec iov{a[1], a[2]};
            int flags = static_cast<int>(a[3]);
            if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
                sockaddr_storage to{};
                os::AddressLength to_len = 0;
                if (a[4] && a[5]) {
                    std::vector<uint8_t> bytes(static_cast<size_t>(std::min<uint64_t>(a[5], 128)));
                    if (!guest_read(a[4], bytes.data(), bytes.size())) return -EFAULT_;
                    if (int64_t e = to_host_address(bytes.data(), bytes.size(), to, to_len)) return e;
                }
                return s->send(t, &iov, 1, flags, to_len ? reinterpret_cast<sockaddr*>(&to) : nullptr, to_len);
            }
            // Everything else through the sendmsg path.
            kmsghdr msg{};
            msg.msg_name = a[4];
            msg.msg_namelen = static_cast<uint32_t>(a[5]);
            return send_message(t, fd, msg, {iov}, flags);
        }
        case 207: {  // recvfrom(fd, buf, len, flags, addr, addrlen)
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            kiovec iov{a[1], a[2]};
            int flags = static_cast<int>(a[3]);
            if (auto* s = dynamic_cast<SocketFile*>(file.get())) return s->receive(t, &iov, 1, flags, a[4], a[5]);
            std::vector<kiovec> vec{iov};
            int out_flags = 0;
            return receive_message(t, fd, vec, flags, a[4], a[5], out_flags);
        }
        case 211: return do_sendmsg(t, fd, a[1], static_cast<int>(a[2]));  // sendmsg
        case 212: return do_recvmsg(t, fd, a[1], static_cast<int>(a[2]));  // recvmsg
        case 269: {  // sendmmsg(fd, msgvec, vlen, flags): struct mmsghdr { msghdr; u32 len; pad }
            uint64_t count = std::min<uint64_t>(a[2], 1024);
            for (uint64_t i = 0; i < count; ++i) {
                uint64_t entry = a[1] + i * 64;
                int64_t r = do_sendmsg(t, fd, entry, static_cast<int>(a[3]));
                if (r < 0) return i ? static_cast<int64_t>(i) : r;
                uint32_t len = static_cast<uint32_t>(r);
                guest_write(entry + 56, &len, 4);
            }
            return static_cast<int64_t>(count);
        }
        case 243: {  // recvmmsg
            uint64_t count = std::min<uint64_t>(a[2], 1024);
            for (uint64_t i = 0; i < count; ++i) {
                uint64_t entry = a[1] + i * 64;
                int64_t r = do_recvmsg(t, fd, entry, static_cast<int>(a[3]) | (i ? MSG_DONTWAIT_ : 0));
                if (r < 0) return i ? static_cast<int64_t>(i) : r;
                uint32_t len = static_cast<uint32_t>(r);
                guest_write(entry + 56, &len, 4);
            }
            return static_cast<int64_t>(count);
        }
        case 208: {  // setsockopt(fd, level, name, value, len)
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            if (auto* s = dynamic_cast<SocketFile*>(file.get()))
                return set_option(*s, static_cast<int>(a[1]), static_cast<int>(a[2]), a[3], static_cast<uint32_t>(a[4]));
            if (linux_shutdown() && a[1] == SOL_SOCKET_ && (a[2] == SO_RCVTIMEO_ || a[2] == SO_SNDTIMEO_)) {
                ktimeval tv{};
                if (!guest_read(a[3], &tv, sizeof tv)) return -EFAULT_;
                set_local_timeout(*file, a[2] == SO_RCVTIMEO_, timeout_ns(tv));
            }
            return 0;
        }
        case 209: {  // getsockopt(fd, level, name, value, len*)
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            if (auto* s = dynamic_cast<SocketFile*>(file.get()))
                return get_option(*s, static_cast<int>(a[1]), static_cast<int>(a[2]), a[3], a[4]);
            uint32_t room = 0;
            if (!guest_read(a[4], &room, 4)) return -EFAULT_;
            if (a[1] == SOL_SOCKET_ && a[2] == SO_PEERCRED_) {
                int32_t cred[3] = {process().pid, static_cast<int32_t>(process().uid), static_cast<int32_t>(process().gid)};
                uint32_t n = std::min<uint32_t>(room, sizeof cred);
                guest_write(a[3], cred, n);
                return guest_write(a[4], &n, 4) ? 0 : -EFAULT_;
            }
            if (linux_shutdown() && a[1] == SOL_SOCKET_ && (a[2] == SO_RCVTIMEO_ || a[2] == SO_SNDTIMEO_)) {
                const int64_t ns = local_timeout(*file, a[2] == SO_RCVTIMEO_);
                const ktimeval tv{ns / 1000000000, (ns % 1000000000) / 1000};
                const uint32_t n = std::min<uint32_t>(room, sizeof tv);
                guest_write(a[3], &tv, n);
                return guest_write(a[4], &n, 4) ? 0 : -EFAULT_;
            }
            int32_t value = 0;
            if (a[1] == SOL_SOCKET_ && a[2] == SO_TYPE_) {
                if (auto* u = dynamic_cast<UnixSocketFile*>(file.get())) value = u->type();
                else if (auto* p = dynamic_cast<PipeFile*>(file.get()); p && p->is_socket()) value = p->type();
                else value = SOCK_STREAM_;
            } else if (a[1] == SOL_SOCKET_ && (a[2] == SO_SNDBUF_ || a[2] == SO_RCVBUF_)) {
                value = 65536;
            } else if (a[1] == SOL_SOCKET_ && a[2] == SO_DOMAIN_) {
                value = AF_UNIX_;
            }
            uint32_t n = std::min<uint32_t>(room, 4);
            guest_write(a[3], &value, n);
            return guest_write(a[4], &n, 4) ? 0 : -EFAULT_;
        }
        case 210: {  // shutdown
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            int how = static_cast<int>(a[1]);
            if (auto* s = dynamic_cast<SocketFile*>(file.get()); s && how >= SHUT_RD_ && how <= SHUT_RDWR_ && s->stop_connecting()) return 0;
            if (auto* s = dynamic_cast<SocketFile*>(file.get())) {
                if (linux_shutdown()) return s->shutdown(how);
                return os::socket_shutdown(s->socket(), how != SHUT_WR_, how != SHUT_RD_);
            }
            std::shared_ptr<OpenFile> target = file;
            if (linux_shutdown() && (how < SHUT_RD_ || how > SHUT_RDWR_)) return -EINVAL_;
            if (auto* u = dynamic_cast<UnixSocketFile*>(file.get())) {
                target = u->peer();
                if (!target && linux_shutdown()) {
                    u->shutdown(how);
                    return 0;
                }
            }
            if (auto* p = dynamic_cast<PipeFile*>(target.get())) {
                p->shutdown(how);
                return 0;
            }
            if (auto* service = dynamic_cast<ServiceSocket*>(target.get())) {
                (void)service;
                return 0;
            }
            return -ENOTCONN_;
        }
        default:
            handled = false;
            return 0;
    }
}

}  // namespace axrb
