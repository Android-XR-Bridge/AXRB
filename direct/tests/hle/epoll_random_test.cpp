// Random sequences of epoll_ctl, epoll_wait and what happens to files, checked
// against a model of Linux: its ready list (fs/eventpoll.c) and what each kind
// of file wakes. On Linux the program checks the model itself, exactly:
//   g++ -std=c++20 -O2 -pthread epoll_random_test.cpp && ./a.out 5000
// In the runtime it checks the runtime, where a few differences are allowed,
// each with its reason ("loose" and "unsure" below).
// Arguments: how many sequences, and the first one's number; "-v" as the third
// prints every step of one sequence; "lost" is for a runtime that throws the
// signals of the host's sockets away (AXRB_TEST_LOSE_SOCKET_SIGNALS): then an
// epoll finds what they were for by looking, later.

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

#ifdef __ANDROID__
constexpr bool kLinux = false;  // the runtime, whose libc is bionic's
#else
constexpr bool kLinux = true;
#endif

constexpr uint32_t kIn = EPOLLIN, kOut = EPOLLOUT, kErr = EPOLLERR, kHup = EPOLLHUP, kPeerHup = EPOLLRDHUP;
constexpr uint32_t kPrivate = EPOLLWAKEUP | EPOLLONESHOT | EPOLLET | EPOLLEXCLUSIVE;
constexpr int kLong = 20000;  // ms, for what must come
bool lost = false;

std::atomic<int> failures{0};
std::atomic<long> steps{0}, looks{0}, events_seen{0}, sleeps{0}, repeats{0}, slow{0};

double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

struct Random {
    uint64_t state;
    uint32_t operator()(uint32_t limit) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(state >> 33) % limit;
    }
    bool one_in(uint32_t n) { return (*this)(n) == 0; }
};

// ---------------------------------------------------------------------------
// The model

enum class Kind { Event, Timer, PipeRead, PipeWrite, Unix, Tcp, Listener, Udp, Epoll };
constexpr const char* kNames[] = {"eventfd", "timerfd", "pipe read", "pipe write", "unix", "tcp", "listener", "udp", "epoll"};

struct File;

// An entry of an epoll. `linked`: its place in the ready list, 0 when it is not
// there. `unsure`: it may be there.
struct Item {
    File* epoll;
    File* file;
    int fd;
    uint32_t events;
    uint32_t data;
    uint64_t linked = 0;
    bool unsure = false;
};

struct Mask {
    uint32_t bits;   // Linux's
    uint32_t loose;  // which of all bits the runtime may have otherwise
};

struct File {
    Kind kind;
    int references = 0;  // open descriptors
    std::vector<Item*> watchers;
    int last_step = -1000;  // of the last thing the network had to carry
    double last_ms = -1e9;  // and when that was

    uint64_t count = 0;                       // Event; Timer: has expired
    bool interval = false;                    // Timer
    File* peer = nullptr;                     // the other end
    std::deque<uint32_t> unread;              // messages
    bool full = false;                        // PipeWrite, Unix: nothing more fits
    bool no_receive = false, no_send = false;  // shut down
    bool stopped = false;                      // Unix: receiving, by itself
    bool peer_gone = false, error = false;
    int unanswered = 0;                // Tcp: messages sent since one came back
    bool fresh = false;                // Tcp: never connected
    uint16_t port = 0;                 // Listener
    std::deque<File*> pending;         // Listener: connected, not accepted
    std::vector<std::unique_ptr<Item>> items;  // Epoll
    bool plain = !kLinux;  // Epoll: the runtime waits in the way of its other mode, see LinuxEpollFile

    size_t bytes() const {
        size_t n = 0;
        for (uint32_t m : unread) n += m;
        return n;
    }
    bool network() const { return kind == Kind::Tcp || kind == Kind::Listener || kind == Kind::Udp; }
};

// What poll says about a file. It takes entries that are not ready any more off
// the ready list of an epoll it is asked for, not of one that is only `peeked` at.
Mask poll_file(File& f, bool peeked = false) {
    switch (f.kind) {
        case Kind::Event: return {(f.count ? kIn : 0) | kOut, 0};
        case Kind::Timer: return {f.count ? kIn : 0, 0};
        case Kind::PipeRead: return {(f.unread.empty() ? 0 : kIn) | (f.peer_gone ? kHup : 0), 0};
        case Kind::PipeWrite:
            // The runtime leaves out EPOLLOUT once nobody reads (write fails anyway).
            return {(f.full ? 0 : kOut) | (f.peer_gone ? kErr : 0), f.peer_gone ? kOut : 0};
        case Kind::Unix: {
            uint32_t bits = f.unread.empty() ? 0 : kIn;
            if (!f.full) bits |= kOut;
            if (f.no_receive) bits |= kIn | kPeerHup;
            if (f.no_receive && f.no_send) bits |= kHup;
            if (f.error) bits |= kErr;
            // Once an end is shut down or closed the runtime has other flags than
            // Linux beside EPOLLIN, in poll as well; and what stopped receiving
            // itself is not readable there.
            return {bits, f.no_receive || f.no_send || f.peer_gone ? kOut | kErr | kHup | kPeerHup | (f.stopped ? kIn : 0) : 0};
        }
        case Kind::Tcp: {
            if (f.fresh) return {kOut | kHup, 0};
            uint32_t bits = kOut | (f.unread.empty() ? 0 : kIn);
            if (f.no_receive) bits |= kIn | kPeerHup;
            if (f.no_receive && f.no_send) bits |= kHup;
            if (f.error) bits |= kErr | kHup | kIn | kPeerHup;
            // The same, and what Windows says of a connection that ends.
            return {bits, f.no_receive || f.no_send || f.error ? kErr | kHup | kPeerHup | kOut | (f.no_send || f.error ? kIn : 0) : 0};
        }
        case Kind::Listener: return {f.pending.empty() ? 0 : kIn, 0};
        case Kind::Udp: return {kOut | (f.unread.empty() ? 0 : kIn), 0};
        case Kind::Epoll: {
            std::vector<Item*> ready;
            for (auto& item : f.items)
                if (item->linked || item->unsure) ready.push_back(item.get());
            std::sort(ready.begin(), ready.end(), [](Item* a, Item* b) { return a->linked < b->linked; });
            uint32_t bits = 0, may = 0;
            for (Item* item : ready) {
                const Mask m = poll_file(*item->file, peeked || bits);
                const uint32_t asked = item->events & ~kPrivate;
                if (item->linked && !item->unsure && (m.bits & asked & ~m.loose)) return {kIn, 0};
                if (item->linked && (m.bits & asked)) bits = kIn;
                else if (!peeked && !bits) item->linked = 0, item->unsure |= (m.loose & asked) != 0;
                if ((m.bits | m.loose) & asked) may = kIn;
            }
            return {bits, may};
        }
    }
    return {0, 0};
}

uint64_t next_place() {
    static thread_local uint64_t place = 0;
    return ++place;
}

// `sure` is false for what Linux does and the runtime need not.
void wake(File& f, uint32_t key, bool sure = true) {
    sure |= kLinux;
    for (Item* item : f.watchers) {
        if (!(item->events & ~kPrivate)) continue;  // EPOLLONESHOT, reported
        if (key && !(key & item->events)) continue;
        // The end of a connection within the runtime is told as end of data only.
        const bool told = sure && (kLinux || key || f.kind == Kind::Tcp || (item->events & (kIn | kOut | kPeerHup)));
        if (!item->linked) {
            item->linked = next_place();
            item->unsure = !told || item->unsure;
        } else if (told) {
            item->unsure = false;
        }
        wake(*item->epoll, kIn, told);
    }
}
// What may be reported and need not.
void may_wake(File& f, uint32_t key) {
    for (Item* item : f.watchers) {
        if (!(item->events & ~kPrivate) || (key && !(key & item->events))) continue;
        if (!item->linked) item->unsure = true;
        may_wake(*item->epoll, kIn);
    }
}

// ---------------------------------------------------------------------------
// One sequence: the files of the model, and the same ones open for real.

struct Slot {  // a descriptor
    int fd;
    File* file;
};

class Sequence {
public:
    Sequence(uint32_t number, bool verbose) : number_(number), random_{number * 0x9e3779b97f4a7c15ull + 7}, verbose_(verbose) {}
    ~Sequence() {
        for (Slot& s : slots_) close(s.fd);
        for (auto& f : files_)
            for (File* p : f->pending) (void)p;
    }

    // "lost": an event whose signal did not come is there after 100 ms or so. At
    // the third one the runtime says so.
    static void without_signals() {
        const int from = socket(AF_INET, SOCK_DGRAM, 0), to = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0), ep = epoll_create1(0);
        const sockaddr_in address = loopback(bound(to));
        epoll_event event{};
        event.events = EPOLLIN | EPOLLET;
        epoll_ctl(ep, EPOLL_CTL_ADD, to, &event);
        char c = 0;
        while (read(to, &c, 1) > 0 || epoll_wait(ep, &event, 1, 0) > 0) {}
        for (int i = 0; i < 3; ++i) {
            sendto(from, &c, 1, 0, reinterpret_cast<const sockaddr*>(&address), sizeof address);
            const int one = epoll_wait(ep, &event, 1, kLong), more = epoll_wait(ep, &event, 1, 300);
            if (one != 1 || more != 0) {
                printf("FAILED: without its signal a datagram makes %d events, then %d\n", one, more);
                ++failures;
            }
            while (read(to, &c, 1) > 0) {}
        }
        close(from), close(to), close(ep);
    }

    void run(int count) {
        // An epoll or two that use EPOLLET in most sequences; files to start with.
        edges_ = !random_.one_in(4);
        make_epoll();
        if (random_.one_in(2)) make_epoll();
        for (int i = 0; i < 3; ++i) make_file();
        for (step_ = 0; step_ < count && !failed_; ++step_) {
            ++steps;
            operation();
            if (!kLinux && random_.one_in(500)) {  // long enough for the runtime to look for lost signals
                const timespec moment{0, 120'000'000};
                nanosleep(&moment, nullptr);
            }
            if (kLinux) settle();
            if (failed_) break;
            const std::vector<size_t> epolls = slots_of([](const File& f) { return f.kind == Kind::Epoll; });
            if (epolls.empty()) {
                make_epoll();
            } else if (!random_.one_in(3)) {
                const Slot s = slots_[epolls[random_(static_cast<uint32_t>(epolls.size()))]];
                if (random_.one_in(8)) sleeping_look(s);
                else look(s);
            }
        }
        for (size_t i = 0; i < slots_.size() && !failed_; ++i)
            if (slots_[i].file->kind == Kind::Epoll) look(slots_[i]);
    }

private:
    __attribute__((format(printf, 2, 3))) void say(const char* format, ...) {
        char line[400];
        va_list list;
        va_start(list, format);
        vsnprintf(line, sizeof line, format, list);
        va_end(list);
        if (verbose_) printf("%4d %s\n", step_, line);
        history_.push_back(std::to_string(step_) + " " + line);
        if (history_.size() > 25) history_.pop_front();
    }
    __attribute__((format(printf, 2, 3))) void fail(const char* format, ...) {
        if (failed_) return;
        failed_ = true;
        ++failures;
        char line[400];
        va_list list;
        va_start(list, format);
        vsnprintf(line, sizeof line, format, list);
        va_end(list);
        std::string text = "FAILED sequence " + std::to_string(number_) + " step " + std::to_string(step_) + ": " + line + "\n";
        for (const std::string& h : history_) text += "    " + h + "\n";
        fputs(text.c_str(), stdout);
    }

    template <class F>
    std::vector<size_t> slots_of(F&& wanted) {
        std::vector<size_t> found;
        for (size_t i = 0; i < slots_.size(); ++i)
            if (wanted(*slots_[i].file)) found.push_back(i);
        return found;
    }
    template <class F>
    Slot* some(F&& wanted) {
        const auto found = slots_of(wanted);
        return found.empty() ? nullptr : &slots_[found[random_(static_cast<uint32_t>(found.size()))]];
    }

    File* make(Kind kind) {
        files_.push_back(std::make_unique<File>());
        files_.back()->kind = kind;
        return files_.back().get();
    }
    void open(int fd, File* f) {
        if (fd < 0) return fail("no descriptor: %s", strerror(errno));
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        ++f->references;
        if (f->network()) moved(*f);  // the runtime's watch begins with the state
        slots_.push_back({fd, f});
        say("open %d: %s", fd, kNames[static_cast<int>(f->kind)]);
    }
    void open_pair(const int fd[2], Kind a, Kind b) {
        File* x = make(a);
        File* y = make(b);
        x->peer = y;
        y->peer = x;

        open(fd[0], x);
        open(fd[1], y);
    }

    // In every other sequence with many entries of which nothing is heard: from
    // 65 on the runtime has a list of those that are ready.
    void make_epoll() {
        File* f = make(Kind::Epoll);
        open(epoll_create1(0), f);
        if (number_ % 2) return;
        static const std::vector<int> quiet = [] {
            std::vector<int> fds;
            for (int i = 0; i < 65; ++i) {
                const int one = eventfd(0, 0);
                fds.push_back(fcntl(one, F_DUPFD, 600));  // out of the way, see control()
                close(one);
            }
            return fds;
        }();
        for (int fd : quiet) {
            epoll_event event{};
            event.events = EPOLLIN;
            event.data.u64 = ~0u;
            if (epoll_ctl(slots_.back().fd, EPOLL_CTL_ADD, fd, &event)) return fail("epoll_ctl: %s", strerror(errno));
        }
        f->plain = false;
    }
    // One that sends at once; what accept makes of it does so, too.
    static int tcp_socket() {
        const int s = socket(AF_INET, SOCK_STREAM, 0), on = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        return s;
    }
    static sockaddr_in loopback(uint16_t port) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(port);
        return a;
    }
    static uint16_t bound(int s) {
        sockaddr_in a = loopback(0);
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
        socklen_t n = sizeof a;
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &n);
        return ntohs(a.sin_port);
    }
    static bool wait_for(int fd, uint32_t events) {
        pollfd p{fd, static_cast<short>(events), 0};
        const double end = now_ms() + kLong;
        while (poll(&p, 1, 0) != 1) {
            if (now_ms() > end) return false;
            const timespec moment{0, 50000};
            nanosleep(&moment, nullptr);
        }
        return true;
    }

    void make_file() {
        int fd[2] = {-1, -1};
        switch (random_(9)) {
            case 0:
            case 1: open(eventfd(0, 0), make(Kind::Event)); break;
            case 2: open(timerfd_create(CLOCK_MONOTONIC, 0), make(Kind::Timer)); break;
            case 3:
                if (pipe(fd)) return fail("pipe");
                open_pair(fd, Kind::PipeRead, Kind::PipeWrite);
                break;
            case 4:
                if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd)) return fail("socketpair");
                open_pair(fd, Kind::Unix, Kind::Unix);
                break;
            case 5: {
                const int l = tcp_socket();
                const sockaddr_in to = loopback(bound(l));
                listen(l, 1);
                fd[0] = tcp_socket();
                if (connect(fd[0], reinterpret_cast<const sockaddr*>(&to), sizeof to)) return fail("connect: %s", strerror(errno));
                fd[1] = accept(l, nullptr, nullptr);
                close(l);
                open_pair(fd, Kind::Tcp, Kind::Tcp);
                break;
            }
            case 6: {
                File* l = make(Kind::Listener);
                const int s = tcp_socket();
                l->port = bound(s);
                listen(s, 32);
                open(s, l);
                break;
            }
            case 7: {
                File* f = make(Kind::Tcp);
                f->fresh = true;
                open(tcp_socket(), f);
                break;
            }
            default: {
                uint16_t port[2];
                for (int i = 0; i < 2; ++i) port[i] = bound(fd[i] = socket(AF_INET, SOCK_DGRAM, 0));
                for (int i = 0; i < 2; ++i) {
                    const sockaddr_in to = loopback(port[1 - i]);
                    connect(fd[i], reinterpret_cast<const sockaddr*>(&to), sizeof to);
                }
                open_pair(fd, Kind::Udp, Kind::Udp);
            }
        }
    }

    // --- what happens to the files

    void operation() {
        switch (random_(20)) {
            case 0:
                if (slots_.size() < 14) make_file();
                break;
            case 1:
                if (slots_.size() < 14 && random_.one_in(3)) make_epoll();
                break;
            case 2:
                if (random_.one_in(2)) close_one();
                break;
            case 3:
                if (Slot* s = some([](const File& f) { return f.kind != Kind::Epoll; }); s && slots_.size() < 14) {
                    const Slot from = *s;
                    const int copy = dup(from.fd);
                    ++from.file->references;
                    slots_.push_back({copy, from.file});
                    say("dup %d: %d", from.fd, copy);
                }
                break;
            case 4:
            case 5:
            case 6:
            case 7: control(); break;
            case 8:
                if (random_.one_in(3)) shut_down();
                break;
            case 9: connect_or_accept(); break;
            default: use(); break;
        }
    }

    // Without signals nobody sees that something comes behind unread data.
    static bool unseen(const File& f) { return lost && f.network() && !f.unread.empty(); }
    // Who watches an epoll may not hear of what happened to a file in it when
    // nothing is left to do there: it is closed, or was read, or a plain epoll
    // has reported it for the only time.
    static void doubt(File& ep) {
        for (Item* item : ep.watchers) {
            item->unsure |= item->linked != 0;
            doubt(*item->epoll);
        }
    }
    // The end of a file, whose last descriptor was closed.
    void released(File& f) {
        for (Item* item : f.watchers) {
            if (late(f)) may_wake(*item->epoll, kIn);
            if (!kLinux) doubt(*item->epoll);
            auto& items = item->epoll->items;
            items.erase(std::find_if(items.begin(), items.end(), [&](const auto& i) { return i.get() == item; }));
        }
        f.watchers.clear();
        if (f.kind == Kind::Epoll) {
            for (auto& item : f.items) std::erase(item->file->watchers, item.get());
            f.items.clear();
        }
        File* p = f.peer;
        if (!p) return;
        p->peer = nullptr;
        p->peer_gone = true;
        moved(*p);
        switch (f.kind) {
            case Kind::PipeRead:
            case Kind::PipeWrite: wake(*p, 0); break;
            case Kind::Unix:
                p->no_receive = p->no_send = true;
                p->error = !f.unread.empty();
                p->full = false;
                wake(*p, 0);
                break;
            case Kind::Tcp:
                p->error = !(f.no_send && f.no_receive) && (!f.unread.empty() || reset_);
                if (f.no_send && !p->error) break;  // the other end knows
                p->no_receive = true;
                wake(*p, 0, !unseen(*p));
                break;
            default: break;
        }
    }
    void close_one() {
        if (slots_.size() < 3) return;
        const size_t i = random_(static_cast<uint32_t>(slots_.size()));
        const Slot s = slots_[i];
        if (s.file->kind == Kind::Listener && !s.file->pending.empty()) return;  // what the clients see is Linux's or Windows'
        reset_ = s.file->kind == Kind::Tcp && s.file->references == 1 && s.file->peer && random_.one_in(2);
        if (reset_) {
            const linger now{1, 0};
            setsockopt(s.fd, SOL_SOCKET, SO_LINGER, &now, sizeof now);
        }
        slots_.erase(slots_.begin() + static_cast<ptrdiff_t>(i));
        say("%s %d", reset_ ? "reset" : "close", s.fd);
        if (--s.file->references == 0) released(*s.file);
        close(s.fd);
        reset_ = false;
    }

    void shut_down() {
        Slot* s = some([](const File& f) { return (f.kind == Kind::Unix || f.kind == Kind::Tcp) && f.peer && !f.error && !f.no_send && !f.full; });
        if (!s) return;
        File &f = *s->file, &p = *f.peer;
        const bool both = f.kind == Kind::Unix && random_.one_in(4);
        say("shutdown %d%s", s->fd, both ? ", both ways" : "");
        f.no_send = p.no_receive = true;
        if (both) f.no_receive = f.stopped = p.no_send = true;
        moved(f), moved(p);
        wake(f, 0, false);  // Linux tells the end itself, too
        wake(p, 0, !unseen(p));
        shutdown(s->fd, both ? SHUT_RDWR : SHUT_WR);
    }

    void connect_or_accept() {
        if (random_.one_in(2)) {
            Slot* s = some([](const File& f) { return f.kind == Kind::Listener && !f.pending.empty(); });
            if (!s || slots_.size() >= 14) return;
            const Slot l = *s;
            File* f = l.file->pending.front();
            l.file->pending.pop_front();
            if (!kLinux && !l.file->pending.empty()) moved(*l.file), may_wake(*l.file, kIn);  // Windows tells of the next one
            wait_for(l.fd, POLLIN);
            const int fd = accept(l.fd, nullptr, nullptr);
            say("accept on %d", l.fd);
            open(fd, f);
            if (lost && l.file->pending.empty()) accept(l.fd, nullptr, nullptr);  // as EPOLLET demands: until there is no more
            return;
        }
        Slot* s = some([](const File& f) { return f.kind == Kind::Tcp && f.fresh; });
        if (!s) return;
        File& f = *s->file;
        Slot* l = some([](const File& other) { return other.kind == Kind::Listener && other.pending.size() < 8; });
        f.fresh = false;
        moved(f);
        if (l && !random_.one_in(4)) {
            say("connect %d to %d", s->fd, l->fd);
            File* accepted = make(Kind::Tcp);
            accepted->peer = &f;
            f.peer = accepted;
            moved(*l->file), moved(*accepted);
            wake(*l->file, kIn, !lost || l->file->pending.empty());
            l->file->pending.push_back(accepted);
            wake(f, 0);
            const sockaddr_in to = loopback(l->file->port);
            if (connect(s->fd, reinterpret_cast<const sockaddr*>(&to), sizeof to) && errno != EINPROGRESS) fail("connect: %s", strerror(errno));
            // On Linux it is connected now; the runtime may still wait for the host's signal.
            if (!wait_for(s->fd, POLLOUT)) fail("a connect does not end");
        } else {
            const int closed = socket(AF_INET, SOCK_STREAM, 0);
            const sockaddr_in to = loopback(bound(closed));  // nobody listens
            say("connect %d, refused", s->fd);
            f.error = f.no_receive = f.no_send = true;
            wake(f, 0);
            if (connect(s->fd, reinterpret_cast<const sockaddr*>(&to), sizeof to) && errno != EINPROGRESS && errno != ECONNREFUSED)
                fail("connect: %s", strerror(errno));
            if (!wait_for(s->fd, POLLIN | POLLOUT)) fail("a refused connect does not end");
            close(closed);
        }
    }

    // TCP holds back what it sends when too many packets are on the way, and the
    // answer to small ones may take 40 ms.
    static bool can_send(const File& f) {
        return f.peer && !f.no_send && !f.full && !f.peer->no_receive && (f.kind != Kind::Tcp || f.unanswered < 8);
    }
    // Sends or receives.
    void use() {
        Slot* s = some([](const File& f) {
            switch (f.kind) {
                case Kind::Event:
                case Kind::Timer: return true;
                case Kind::PipeWrite: return !f.full && f.peer != nullptr;
                case Kind::PipeRead: return !f.unread.empty();
                case Kind::Unix:
                case Kind::Udp:
                case Kind::Tcp: return !f.error && (!f.unread.empty() || can_send(f));
                default: return false;
            }
        });
        if (!s) return;
        File& f = *s->file;
        switch (f.kind) {
            case Kind::Event:
                if (f.count && random_.one_in(2)) {
                    say("read %d", s->fd);
                    f.count = 0;
                    wake(f, kOut);
                    uint64_t v;
                    if (read(s->fd, &v, 8) != 8) fail("eventfd read");
                } else {
                    say("write %d", s->fd);
                    const uint64_t v = 1 + random_(5);
                    f.count += v;
                    wake(f, kIn);
                    if (write(s->fd, &v, 8) != 8) fail("eventfd write");
                }
                break;
            case Kind::Timer: use_timer(*s); break;
            case Kind::PipeRead: receive(*s); break;
            case Kind::PipeWrite: send_some(*s); break;
            default:
                if (!f.unread.empty() && (random_.one_in(2) || !can_send(f))) receive(*s);
                else send_some(*s);
        }
    }

    void use_timer(const Slot& s) {
        File& f = *s.file;
        itimerspec when{};
        const uint32_t what = random_(4);
        if (f.count && what < 2) {
            say("read %d%s", s.fd, f.interval ? ", expires again" : "");
            f.count = f.interval;
            if (f.interval) wake(f, kIn);
            uint64_t v;
            if (read(s.fd, &v, 8) != 8) fail("timerfd read");
        } else if (what == 3) {
            say("set %d to nothing", s.fd);
            f.count = 0;
            f.interval = false;
            timerfd_settime(s.fd, 0, &when, nullptr);
            return;
        } else {
            f.interval = random_.one_in(2);
            say("set %d to 1 ms%s", s.fd, f.interval ? ", again and again" : "");
            f.count = 1;
            wake(f, kIn);
            when.it_value.tv_nsec = 1000000;
            if (f.interval) when.it_interval.tv_nsec = 1000000;
            timerfd_settime(s.fd, 0, &when, nullptr);
        }
        if (f.count && !wait_for(s.fd, POLLIN)) fail("the timer %d does not expire", s.fd);
    }

    void send_some(const Slot& s) {
        File &f = *s.file, &p = *f.peer;
        moved(f), moved(p);
        ++f.unanswered;
        p.unanswered = 0;
        char data[4096] = {};
        const bool stream = f.kind == Kind::PipeWrite || f.kind == Kind::Unix;
        if (stream && random_.one_in(5)) {
            uint32_t total = 0;
            f.full = several_ = true;
            say("fill %d", s.fd);
            wake(p, kIn);
            for (ssize_t n; (n = write(s.fd, data, sizeof data)) > 0;) total += static_cast<uint32_t>(n);
            if (errno != EAGAIN) fail("fill: %s", strerror(errno));
            p.unread.push_back(total);
            return;
        }
        const uint32_t n = 1 + random_(200);
        say("send %u on %d", n, s.fd);
        wake(p, kIn, !unseen(p));
        p.unread.push_back(n);
        if (f.kind == Kind::Udp) wake(f, kOut, false);  // Linux: the datagram has left
        if (write(s.fd, data, n) != static_cast<ssize_t>(n)) fail("send: %s", strerror(errno));
    }

    void receive(const Slot& s) {
        File& f = *s.file;
        const size_t there = f.bytes();
        const bool filled = f.peer && f.peer->full;
        // All of it when the other end had filled it: how much is room for it
        // is not the same everywhere.
        size_t n = filled || random_.one_in(3) ? there : 1 + random_(static_cast<uint32_t>(std::min<size_t>(there, 300)));
        if (f.kind == Kind::Udp) n = f.unread.front();
        // Windows tells of the next datagram, and of the end again after the last data.
        if (!kLinux && (f.kind == Kind::Udp ? f.unread.size() > 1 : f.kind == Kind::Tcp && f.no_receive)) moved(f), may_wake(f, 0);
        say("receive %zu of %zu on %d", n, there, s.fd);
        size_t left = n;
        bool message = false, part = false;
        while (left) {
            if (left < f.unread.front()) {
                f.unread.front() -= static_cast<uint32_t>(left);
                left = 0;
                part = true;
            } else {
                left -= f.unread.front();
                f.unread.pop_front();
                message = true;
            }
        }
        if (f.peer) {
            if (f.kind == Kind::Unix) {
                f.peer->full = false;
                if (message) wake(*f.peer, kOut);
                else if (part && !kLinux) may_wake(*f.peer, kOut);  // the runtime keeps bytes, not messages
            } else if (filled) {
                f.peer->full = false;
                wake(*f.peer, kOut);
            }
        }
        std::vector<char> data(n);
        const double end = now_ms() + kLong;
        for (size_t got = 0; got < n;) {
            const ssize_t r = read(s.fd, data.data(), n - got);
            if (r > 0) got += static_cast<size_t>(r);
            else if (r == 0 || errno != EAGAIN || now_ms() > end) return fail("receive: %zd %s", r, strerror(errno));
        }
        if (!kLinux && f.network() && !f.bytes()) {
            if (lost) (void)!read(s.fd, data.data(), 1);  // as EPOLLET demands: until there is no more
            // Nothing tells of data that was read before the host's signal came.
            for (Item* item : f.watchers) {
                item->unsure |= item->linked != 0;
                doubt(*item->epoll);
            }
        }
    }

    // --- epoll_ctl

    static bool reaches(const File& from, const File& to) {
        if (&from == &to) return true;
        for (auto& item : from.items)
            if (reaches(*item->file, to)) return true;
        return false;
    }
    static int depth(const File& f) {
        int deepest = 0;
        for (auto& item : f.items) deepest = std::max(deepest, depth(*item->file));
        return f.kind == Kind::Epoll ? deepest + 1 : 0;
    }

    void control() {
        Slot* e = some([](const File& f) { return f.kind == Kind::Epoll; });
        Slot* s = random_.one_in(8) ? some([](const File& f) { return f.kind == Kind::Epoll; }) : some([](const File&) { return true; });
        if (!e || !s) return;
        File &ep = *e->file, &f = *s->file;
        uint32_t events = (random_.one_in(4) ? 0 : kIn) | (random_.one_in(2) ? kOut : 0) | (random_.one_in(3) ? kPeerHup : 0);
        if (edges_ && !random_.one_in(4)) events |= EPOLLET;
        if (random_.one_in(6)) events |= EPOLLONESHOT;
        if (random_.one_in(12)) events |= EPOLLEXCLUSIVE;
        const auto same = [&](const auto& i) { return i->file == &f && i->fd == s->fd; };
        const auto at = std::find_if(ep.items.begin(), ep.items.end(), same);
        Item* item = at == ep.items.end() ? nullptr : at->get();
        // Known: an entry of a descriptor number that was closed, while a copy of
        // it is open, blocks that number in the runtime. Linux keeps both.
        if (std::any_of(ep.items.begin(), ep.items.end(), [&](const auto& i) { return i->fd == s->fd && i->file != &f; })) return;
        const int op = item ? (random_.one_in(4) ? EPOLL_CTL_DEL : random_.one_in(8) ? EPOLL_CTL_ADD : EPOLL_CTL_MOD)
                            : (random_.one_in(10) ? EPOLL_CTL_MOD : random_.one_in(20) ? EPOLL_CTL_DEL : EPOLL_CTL_ADD);
        const uint32_t data = ++data_;
        int error = 0;
        if (&f == &ep) error = EINVAL;
        else if (op != EPOLL_CTL_DEL && (events & EPOLLEXCLUSIVE) &&
                 (op == EPOLL_CTL_MOD || f.kind == Kind::Epoll || (events & ~(kIn | kOut | EPOLLET | EPOLLEXCLUSIVE))))
            error = EINVAL;
        else if (op == EPOLL_CTL_ADD && f.kind == Kind::Epoll && reaches(f, ep)) error = ELOOP;
        else if (op == EPOLL_CTL_ADD && item) error = EEXIST;
        else if (op != EPOLL_CTL_ADD && !item) error = ENOENT;
        else if (op == EPOLL_CTL_MOD && (item->events & EPOLLEXCLUSIVE)) error = EINVAL;
        if (!error && op == EPOLL_CTL_ADD && f.kind == Kind::Epoll && depth(f) + levels_above(ep) > 3) return;  // near Linux's limit
        // Known: the runtime does not refuse these mistakes.
        if (!kLinux && (error == ELOOP || (error == EINVAL && &f != &ep))) return;
        if (op != EPOLL_CTL_DEL && ((events & EPOLLET) || f.kind == Kind::Epoll)) ep.plain = false;
        say("%s %d in %d for %x, data %u%s%s", op == EPOLL_CTL_ADD ? "add" : op == EPOLL_CTL_MOD ? "modify" : "delete", s->fd, e->fd, events,
            data, error ? ": " : "", error ? strerror(error) : "");
        if (!error) {
            if (op == EPOLL_CTL_DEL) {
                if (late(f)) may_wake(ep, kIn);  // it may have, just before
                std::erase(f.watchers, item);
                ep.items.erase(at);
            } else {
                if (op == EPOLL_CTL_ADD) {
                    ep.items.push_back(std::make_unique<Item>(Item{&ep, &f, s->fd, 0, data}));
                    item = ep.items.back().get();
                    f.watchers.push_back(item);
                }
                item->events = events | kErr | kHup;
                item->data = data;
                const Mask m = poll_file(f);
                if (m.bits & item->events) {
                    item->unsure = !kLinux && !(m.bits & ~m.loose & item->events);
                    // Linux tells who watches the epoll only if the entry was not in
                    // the ready list.
                    if (!item->linked) wake(ep, kIn, !item->unsure);
                    else if (!kLinux) may_wake(ep, kIn);
                    if (!item->linked) item->linked = next_place();
                } else if (!kLinux) {
                    // Another entry that is ready makes the runtime report the
                    // epoll again to one that watches it.
                    if (m.loose & item->events) item->unsure = true;
                    may_wake(ep, kIn);
                }
            }
        }
        epoll_event event{};
        event.events = events;
        event.data.u64 = data;
        const int r = epoll_ctl(e->fd, op, s->fd, &event);
        if ((r ? errno : 0) != error) fail("epoll_ctl: %s instead of %s", strerror(r ? errno : 0), strerror(error));
    }
    static int levels_above(const File& ep) {
        int most = 0;
        for (const Item* item : ep.watchers) most = std::max(most, levels_above(*item->epoll));
        return most + 1;
    }

    // --- epoll_wait

    // Linux: waits until the network has delivered what was sent. Each processor
    // does that in order, so a datagram that comes back is behind everything
    // else; three of them because a connection takes three packets.
    void settle() {
#ifndef __ANDROID__
        thread_local int own = -1;
        if (own < 0) {
            cpu_set_t one;
            CPU_ZERO(&one);
            CPU_SET(sched_getcpu(), &one);
            sched_setaffinity(0, sizeof one, &one);
            const sockaddr_in to = loopback(bound(own = socket(AF_INET, SOCK_DGRAM, 0)));
            connect(own, reinterpret_cast<const sockaddr*>(&to), sizeof to);
        }
        char c = 0;
        for (int i = 0; i < 3; ++i)
            if (write(own, &c, 1) != 1 || read(own, &c, 1) != 1) fail("settle: %s", strerror(errno));
#endif
    }

    struct Expected {
        Item* item;
        uint32_t bits, loose;
        bool must, may, late, near, slept = false;
        int reports = 0;
        uint32_t last = 0;
        uint64_t place = 0;
        bool missing() const {
            if (!must || (reports && (item->events & EPOLLONESHOT))) return false;
            return !reports || (last & ~loose) != (bits & ~loose);
        }
    };
    using Due = std::map<uint32_t, Expected>;  // by data

    // Something is on its way to or from it.
    void moved(File& f) {
        f.last_step = step_;
        f.last_ms = now_ms();
    }
    // Whether the network may still tell something about a file: then events come
    // when they come, and one step can be told of twice. On Linux (see settle)
    // that is only the acknowledgement of a connection's end. A busy computer
    // may need more than the next `step`: that is counted (`repeats`).
    bool late(const File& f, bool step = false) const {
        if (f.kind == Kind::Epoll) return std::any_of(f.items.begin(), f.items.end(), [&](const auto& i) { return late(*i->file, step); });
        if (kLinux) return f.kind == Kind::Tcp && f.no_send;
        return f.network() && (lost || (step ? f.last_step >= step_ - 1 : now_ms() - f.last_ms < 10000));
    }

    // What a wait on the epoll reports now.
    Due due(File& ep) {
        Due all;
        std::string wanted;
        for (auto& item : ep.items) {
            const Mask m = poll_file(*item->file, !item->linked);
            const uint32_t asked = item->events & ~kPrivate;
            Expected e{item.get(), m.bits & asked, kLinux ? 0 : m.loose, false, false, late(*item->file), late(*item->file, true)};
            if (e.late && item->file->kind == Kind::Epoll) e.loose |= kIn;
            e.must = item->linked && !item->unsure && (e.bits & ~e.loose);
            e.may = (item->linked || item->unsure || e.late) && ((e.bits | (e.loose & asked)) != 0);
            all[item->data] = e;
            if (e.may) wanted += " " + std::to_string(item->data) + (e.must ? "" : "?") + ":" + hex(e.bits);
        }
        ++looks;
        say("due:%s", wanted.c_str());
        return all;
    }

    void reported(Due& all, const epoll_event& event, bool slept) {
        const uint32_t data = static_cast<uint32_t>(event.data.u64), bits = event.events;
        const auto at = all.find(data);
        if (at == all.end()) return fail("an event for no entry: %u", data);
        Expected& e = at->second;
        const char* const name = kNames[static_cast<int>(e.item->file->kind)];
        ++events_seen;
        if (!e.may) return fail("%s %d (data %u) reports %x, but nothing is new", name, e.item->fd, data, bits);
        if (bits & ~(e.bits | e.loose) && !slept) return fail("%s %d (data %u) reports %x instead of %x", name, e.item->fd, data, bits, e.bits);
        if (e.reports && (e.item->events & (EPOLLET | EPOLLONESHOT)) && !slept) {
            const bool more = several_ && e.slept;  // came after a thread had got the first
            if ((!more && !e.late) || (e.item->events & EPOLLONESHOT)) return fail("%s %d (data %u) reports %x twice", name, e.item->fd, data, bits);
            repeats += !more && !e.near;
        } else if (!e.item->linked && !e.item->unsure) {
            repeats += !e.near;
        }
        ++e.reports;
        e.slept = slept;
        e.last = bits;
        e.place = next_place();
    }

    // Waits until all that is due has come, and checks that nothing else does.
    // `slept`: what threads got that were waiting when it happened.
    // `before`: what was due when they began to wait. An event the network owed
    // them may have come before what happened then.
    void look(const Slot& s, const std::vector<epoll_event>* slept = nullptr, const Due& before = {}) {
        say("wait %d", s.fd);
        Due all = due(*s.file);
        const auto missing = [&](bool also_late) {
            return std::any_of(all.begin(), all.end(), [&](const auto& e) { return e.second.missing() && (also_late || !e.second.late); });
        };
        if (slept)
            for (const epoll_event& event : *slept) {
                const uint32_t data = static_cast<uint32_t>(event.data.u64);
                const auto now = all.find(data);
                const auto was = before.find(data);
                if ((now == all.end() || !now->second.may) && was != before.end() && was->second.late && was->second.may &&
                    !(event.events & ~(was->second.bits | was->second.loose)))
                    ++repeats;
                else
                    reported(all, event, true);
            }
        const auto wait = [&](int most, int ms) {
            epoll_event got[32];
            const int n = epoll_wait(s.fd, got, most, ms);
            if (n < 0) fail("epoll_wait: %s", strerror(errno));
            for (int i = 0; i < n; ++i) reported(all, got[i], false);
        };
        // A few at a time: everybody has a turn (not in a plain one).
        if (random_.one_in(4) && !s.file->plain) {
            const int most = 1 + static_cast<int>(random_(3));
            for (size_t i = 0; i < all.size() && missing(true) && !failed_; ++i) wait(most, 0);
            if (missing(false)) return fail("a wait for %d leaves some out", most);
        }
        // All of them, at once unless the network is slow.
        const double start = now_ms(), end = start + kLong;
        for (bool first = true; (first || missing(true)) && !failed_; first = false) {
            wait(32, first ? 0 : 50);
            if (!missing(false) && now_ms() < end) continue;
            for (auto& [data, e] : all)
                if (e.missing())
                    fail("%s %d (data %u) should report %x, and %s %x", kNames[static_cast<int>(e.item->file->kind)], e.item->fd, data, e.bits,
                         e.reports ? "reports" : "does not:", e.last);
        }
        slow += now_ms() - start > 80;
        for (auto& [data, e] : all) {
            e.item->unsure = false;
            e.item->linked = e.reports && !(e.item->events & (EPOLLET | EPOLLONESHOT)) ? e.place : 0;
            if (e.reports && (e.item->events & EPOLLONESHOT)) {
                e.item->events &= kPrivate;
                if (s.file->plain) doubt(*s.file);
            }
        }
    }

    // One or two threads wait, and then something happens.
    void sleeping_look(const Slot s) {
        look(s);
        File& ep = *s.file;
        if (failed_ || !ep.watchers.empty() || late(ep, true) || std::any_of(ep.items.begin(), ep.items.end(), [](const auto& i) { return i->linked; })) return;
        // Of several entries with EPOLLEXCLUSIVE Linux tells one with a waiting
        // thread, and that is all it promises.
        for (auto& f : files_)
            if (std::count_if(f->watchers.begin(), f->watchers.end(), [](Item* i) { return (i->events & EPOLLEXCLUSIVE) != 0; }) > 1) return;
        // A plain one is not woken by room in a socket pair, nor without signals.
        if (ep.plain && (lost || std::any_of(ep.items.begin(), ep.items.end(), [](const auto& i) { return i->file->kind == Kind::Unix; }))) return;
        const int count = random_.one_in(3) ? 2 : 1;
        const Due before = due(ep);
        std::vector<epoll_event> got[2];
        std::atomic<int> awake{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < count; ++i)
            threads.emplace_back([&, i] {
                got[i].resize(32);
                const int n = epoll_wait(s.fd, got[i].data(), 32, kLong);
                got[i].resize(static_cast<size_t>(std::max(n, 0)));
                ++awake;
            });
        const timespec moment{0, static_cast<long>(random_(4)) * 100000};
        nanosleep(&moment, nullptr);
        say("%d waiting on %d", count, s.fd);
        ++sleeps;
        several_ = false;
        switch (random_(8)) {
            case 0:
            case 1: control(); break;
            case 2: shut_down(); break;
            case 3: connect_or_accept(); break;
            default: use(); break;
        }
        if (kLinux) settle();
        const Due all = due(ep);
        const bool wakes = std::any_of(all.begin(), all.end(), [](const auto& e) { return e.second.must; });
        const double start = now_ms();
        while (wakes && !awake && now_ms() - start < kLong) sched_yield();
        if (wakes && now_ms() - start > kLong / 2) fail("nobody wakes up");
        const int near = eventfd(1, 0), bell = fcntl(near, F_DUPFD, 500);  // a number that had no entry, see control()
        close(near);
        epoll_event ring{};
        ring.events = kIn;
        wake(ep, kIn, false);  // what it did may be to add the epoll to another one
        epoll_ctl(s.fd, EPOLL_CTL_ADD, bell, &ring);
        for (std::thread& t : threads) t.join();
        for (int i = 0; i < count; ++i)
            if (got[i].empty()) fail("a thread sleeps on");
        epoll_ctl(s.fd, EPOLL_CTL_DEL, bell, &ring);
        close(bell);
        std::vector<epoll_event> both;
        for (const auto& events : got)
            for (const epoll_event& event : events)
                if (event.data.u64) both.push_back(event);
        look(s, &both, before);
        several_ = false;
    }
    static std::string hex(uint32_t v) {
        char s[12];
        snprintf(s, sizeof s, "%x", v);
        return s;
    }

    uint32_t number_;
    Random random_;
    bool verbose_, edges_ = true, failed_ = false, reset_ = false, several_ = false;
    int step_ = 0;
    uint32_t data_ = 0;
    std::vector<Slot> slots_;
    std::vector<std::unique_ptr<File>> files_;
    std::deque<std::string> history_;
};

int run(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "--")) --argc, ++argv;  // the runtime's
    setvbuf(stdout, nullptr, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    const uint32_t count = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 400;
    const uint32_t first = argc > 2 ? static_cast<uint32_t>(atoi(argv[2])) : 1;
    const bool verbose = argc > 3 && !strcmp(argv[3], "-v");
    lost = argc > 3 && !strcmp(argv[3], "lost");
    std::atomic<uint32_t> next{0};
    std::vector<std::thread> threads;
    const double start = now_ms();
    for (int i = 0; i < (verbose ? 1 : 4); ++i)
        threads.emplace_back([&] {
            for (uint32_t n; (n = next++) < count && failures < 5;) Sequence(first + n, verbose).run(120);
        });
    for (std::thread& t : threads) t.join();
    if (lost) Sequence::without_signals();
    printf("%u sequences, %ld steps, %ld waits (%ld asleep, %ld slow), %ld events, %ld of them late repeats, %.1f s\n", count, steps.load(), looks.load(),
           sleeps.load(), slow.load(), events_seen.load(), repeats.load(), (now_ms() - start) / 1000);
    if (!lost && repeats > 5 + events_seen / 50) {
        printf("FAILED: too many repeats\n");
        ++failures;
    }
    // More than a busy computer explains: what a wait should have reported at
    // once was only found when it looked at all entries.
    if (!lost && slow > 5 + looks / 200) {
        printf("FAILED: too many slow waits\n");
        ++failures;
    }
    printf("epoll random test: %d failure(s)\n", failures.load());
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_epoll_random_test(int argc, char** argv, char**) { return run(argc, argv); }
#ifndef __ANDROID__
int main(int argc, char** argv) { return run(argc, argv); }
#endif
