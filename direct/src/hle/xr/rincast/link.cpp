#include "link.h"

#include "clock.h"

#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <afunix.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace axrb::hle::rincast {

namespace {

#if defined(_WIN32)
bool sockets_ready() {
    static const bool ok = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ok;
}
int last_error() { return WSAGetLastError(); }
bool would_block(int e) { return e == WSAEWOULDBLOCK; }
int poll_one(uintptr_t s, bool write, int milliseconds) {
    WSAPOLLFD p{s, static_cast<SHORT>(POLLRDNORM | (write ? POLLWRNORM : 0)), 0};
    return WSAPoll(&p, 1, milliseconds);
}
void close_it(uintptr_t s) { closesocket(s); }
void end_sending(uintptr_t s) { shutdown(s, SD_SEND); }
constexpr int kSendFlags = 0;
using Length = int;
#else
bool sockets_ready() { return true; }
int last_error() { return errno; }
bool would_block(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR; }
int poll_one(int s, bool write, int milliseconds) {
    pollfd p{s, static_cast<short>(POLLIN | (write ? POLLOUT : 0)), 0};
    return ::poll(&p, 1, milliseconds);
}
void close_it(int s) { ::close(s); }
void end_sending(int s) { ::shutdown(s, SHUT_WR); }
// A server that went away is an error of send(), not a SIGPIPE that ends the
// process. macOS has a socket option for that instead of the flag.
#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
using Length = size_t;
#endif

constexpr auto kRetry = std::chrono::milliseconds(250);
constexpr auto kRetryRefused = std::chrono::milliseconds(2000);
constexpr int64_t kParting = 200'000'000;  // ns

}  // namespace

std::string socket_path() {
    const char* given = std::getenv(RCAX_SOCKET_ENV);
    return given && *given ? given : RCAX_DEFAULT_SOCKET_PATH;
}

Link::Link(std::string path, Log log) : path_(std::move(path)), log_(std::move(log)) {}

Link::~Link() { stop(); }

void Link::start(Client& client) {
    if (thread_.joinable()) return;
    client_ = &client;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void Link::stop() {
    if (!thread_.joinable()) return;
    client_->bye();
    {
        std::lock_guard<std::mutex> held(out_lock_);
        stop_ = true;
        if (socket_ != kNone) flush();
    }
    wake_.notify_all();
    thread_.join();
}

void Link::run() {
    bool told = false;
    while (!stop_) {
        if (open()) {
            told = false;
            client_->connected();
            serve();
            close_socket();
            client_->disconnected();
            if (!stop_ && log_) log_(Level::Warn, "the connection to RinCast ended");
        } else if (!told) {
            told = true;
            if (log_) log_(Level::Info, "waiting for RinCast at " + path_);
        }
        // Asked without the lock: the client sends with its own lock held.
        const auto pause = client_->refused_with() ? kRetryRefused : kRetry;
        std::unique_lock<std::mutex> held(out_lock_);
        wake_.wait_for(held, pause, [&] { return stop_.load(); });
    }
}

bool Link::open() {
    if (!sockets_ready()) return false;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path_.size() >= sizeof address.sun_path) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true) && log_) log_(Level::Error, "the socket path is too long: " + path_);
        return false;
    }
    std::memcpy(address.sun_path, path_.c_str(), path_.size() + 1);
    const Socket s = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == kNone) return false;
#if defined(SO_NOSIGPIPE)
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
#if !defined(_WIN32)
    fcntl(s, F_SETFD, FD_CLOEXEC);
#endif
    // Connecting to a local socket does not wait: the server listens or not.
    if (::connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        close_it(s);
        return false;
    }
#if defined(_WIN32)
    u_long nonblocking = 1;
    const bool ok = ioctlsocket(s, FIONBIO, &nonblocking) == 0;
#else
    const bool ok = fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK) == 0;
#endif
    if (!ok) {
        close_it(s);
        return false;
    }
    std::lock_guard<std::mutex> held(out_lock_);
    socket_ = s;
    waiting_.clear();
    sent_ = 0;
    sequence_ = 0;
    broken_ = false;
    return true;
}

void Link::close_socket() {
    bool parting;
    {
        std::lock_guard<std::mutex> held(out_lock_);
        parting = !broken_ && flush();
        broken_ = true;  // for those who still want to send
        waiting_.clear();
        sent_ = 0;
    }
    // The last words are BYE or what is wrong with the server, and should
    // arrive. Windows resets a connection that is closed with something unread
    // in it, and the server loses what it has not read yet. So this end only
    // stops sending, and reads on until the server closes its own, for a moment.
    if (parting) {
        end_sending(socket_);
        char rest[4096];
        const int64_t end = now_ns() + kParting;
        for (int64_t left = kParting; left > 0; left = end - now_ns())
            if (poll_one(socket_, false, static_cast<int>(left / 1'000'000) + 1) <= 0 || ::recv(socket_, rest, sizeof rest, 0) <= 0) break;
    }
    std::lock_guard<std::mutex> held(out_lock_);
    close_it(socket_);
    socket_ = kNone;
}

// Writes as much as the socket takes. False: the connection is broken.
bool Link::flush() {
    while (sent_ < waiting_.size()) {
        const auto n = ::send(socket_, reinterpret_cast<const char*>(waiting_.data() + sent_), static_cast<Length>(waiting_.size() - sent_), kSendFlags);
        if (n > 0) {
            sent_ += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && would_block(last_error())) break;
        broken_ = true;
        return false;
    }
    if (sent_ == waiting_.size()) {
        waiting_.clear();
        sent_ = 0;
    } else if (sent_ > 65536) {
        waiting_.erase(waiting_.begin(), waiting_.begin() + static_cast<std::ptrdiff_t>(sent_));
        sent_ = 0;
    }
    return true;
}

void Link::send(uint16_t type, const void* payload, uint32_t size) {
    std::lock_guard<std::mutex> held(out_lock_);
    if (socket_ == kNone || broken_) return;
    append_message(&waiting_, type, payload, size, sequence_++);
    if (waiting_.size() - sent_ > kMostWaiting) broken_ = true;
    else flush();
}

void Link::serve() {
    MessageReader reader;
    std::vector<uint8_t> buffer(65536);
    const auto handler = [this](uint16_t type, const uint8_t* payload, uint32_t size) { return client_->handle(type, payload, size); };
    while (!stop_) {
        bool more;
        {
            std::lock_guard<std::mutex> held(out_lock_);
            if (broken_ || !flush()) return;
            more = !waiting_.empty();
        }
        // The timeout is for what other threads left to send, and for stop().
        const int ready = poll_one(socket_, more, 10);
        if (ready < 0) {
            if (would_block(last_error())) continue;
            return;
        }
        if (!ready) continue;
        const auto n = ::recv(socket_, reinterpret_cast<char*>(buffer.data()), static_cast<Length>(buffer.size()), 0);
        if (n < 0) {
            if (would_block(last_error())) continue;
            return;
        }
        if (n == 0) return;
        if (reader.push(buffer.data(), static_cast<size_t>(n), handler)) continue;
        if (reader.error() != RCAX_HEADER_OK)
            client_->complain(reader.error() == RCAX_HEADER_BAD_VERSION ? RCAX_ERROR_VERSION : RCAX_ERROR_BAD_MESSAGE, header_error(reader.error()));
        return;
    }
}

}  // namespace axrb::hle::rincast
