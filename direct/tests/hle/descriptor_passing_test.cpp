// Descriptors sent through local sockets (SCM_RIGHTS): what arrives, with which
// part of a stream, and when a file that nobody received is closed. Random
// calls, compared with a model of what Linux does, and the cases behind it one
// by one. Runs as an arm64 library in the runtime and, for the reference, on
// Linux itself, where the model has to be right, too:
//   g++ -std=c++20 -O2 -pthread descriptor_passing_test.cpp && ./a.out [--seed=N]
// (One at a time there: Linux counts the descriptors on their way of a user.)

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#endif

#include <algorithm>
#include <atomic>
#include <deque>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;
std::string trail;  // the calls so far
const char* last_calls() { return trail.c_str() + (trail.size() > 700 ? trail.size() - 700 : 0); }
#define CHECK_IS(got, wanted)                                                                                       \
    do {                                                                                                            \
        const long g = (got), w = (wanted);                                                                         \
        if (g != w && ++failures <= 20) printf("FAILED line %d: %s is %ld instead of %ld after%s\n", __LINE__, #got, g, w, last_calls()); \
    } while (0)

long result(ssize_t r) { return r < 0 ? -errno : static_cast<long>(r); }
double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

const char* type_name(int type) { return type == SOCK_STREAM ? "stream" : type == SOCK_DGRAM ? "dgram" : "seqpacket"; }

bool make(int type, bool by_connect, int fd[2]) {
    if (!by_connect) return socketpair(AF_UNIX, type, 0, fd) == 0;
    static int number = 0;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    const auto n = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 +
                                          snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "axrb-descriptors-%d-%d", getpid(), ++number));
    const int l = socket(AF_UNIX, type, 0);
    if (bind(l, reinterpret_cast<sockaddr*>(&a), n) != 0 || listen(l, 4) != 0) return false;
    fd[0] = socket(AF_UNIX, type, 0);
    if (connect(fd[0], reinterpret_cast<sockaddr*>(&a), n) != 0) return false;
    fd[1] = accept(l, nullptr, nullptr);
    close(l);
    return fd[1] >= 0;
}

// `text` with the descriptors `list`, in one control message or in two.
long send_with(int s, const std::string& text, const std::vector<int>& list, int flags = 0, size_t in_first = SIZE_MAX) {
    alignas(cmsghdr) char control[2 * CMSG_SPACE(300 * sizeof(int))] = {};
    iovec part[2] = {{const_cast<char*>(text.data()), text.size() / 2}, {const_cast<char*>(text.data()) + text.size() / 2, text.size() - text.size() / 2}};
    msghdr m{};
    m.msg_iov = part;
    m.msg_iovlen = 2;
    m.msg_control = control;
    size_t used = 0;
    for (size_t at = 0; at < list.size();) {
        const size_t n = std::min(at ? list.size() - at : in_first, list.size() - at);
        auto* c = reinterpret_cast<cmsghdr*>(control + used);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(n * sizeof(int));
        memcpy(CMSG_DATA(c), list.data() + at, n * sizeof(int));
        used += CMSG_SPACE(n * sizeof(int));
        at += n;
    }
    m.msg_controllen = used;
    if (!used) m.msg_control = nullptr;
    return result(sendmsg(s, &m, flags));
}

struct Received {
    long result = 0;
    std::string text;
    std::vector<int> list;
    int flags = 0;
    size_t control = 0;
};

// recvmsg() with `room` bytes for data and `control_room` for descriptors.
Received receive(int s, size_t room, size_t control_room, int flags = 0) {
    const std::unique_ptr<char[]> memory(new char[room]);
    char* data = memory.get();
    alignas(cmsghdr) char control[CMSG_SPACE(300 * sizeof(int)) + 8];
    memset(control, 0x5a, sizeof control);
    iovec part[2] = {{data, room / 3}, {data + room / 3, room - room / 3}};
    msghdr m{};
    m.msg_iov = part;
    m.msg_iovlen = 2;
    m.msg_control = control_room ? control : nullptr;
    m.msg_controllen = control_room;
    m.msg_flags = 0x5555;
    Received out;
    out.result = result(recvmsg(s, &m, flags));
    if (out.result < 0) return out;
    out.text.assign(data, static_cast<size_t>(out.result));
    out.flags = m.msg_flags;
    out.control = m.msg_controllen;
    if (m.msg_controllen >= sizeof(cmsghdr)) {
        const auto* c = reinterpret_cast<const cmsghdr*>(control);
        CHECK_IS(c->cmsg_level, SOL_SOCKET);
        CHECK_IS(c->cmsg_type, SCM_RIGHTS);
        const size_t n = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        if (n <= 300) {
            out.list.resize(n);
            memcpy(out.list.data(), CMSG_DATA(c), n * sizeof(int));
        }
    }
    for (size_t i = control_room; i < sizeof control; ++i)
        if (control[i] != 0x5a) CHECK_IS(static_cast<long>(i), -1);  // written behind the buffer
    return out;
}

// Files whose life can be seen: each is the writing end of a pipe, and the
// other end hangs up when the last descriptor of it is closed, wherever it is.
struct Files {
    struct One {
        int reader;
        int uses;  // open descriptors and those on their way
    };
    std::vector<One> all;
    ~Files() {
        for (One& one : all) close(one.reader);
    }
    int make(int& index) {
        int ends[2];
        if (pipe(ends) != 0) return -1;
        fcntl(ends[0], F_SETFL, O_NONBLOCK);
        index = static_cast<int>(all.size());
        all.push_back({ends[0], 1});
        return ends[1];
    }
    void check(int line) {
        std::vector<pollfd> list;
        for (const One& one : all) list.push_back({one.reader, POLLIN, 0});
        poll(list.data(), list.size(), 0);
        for (size_t i = 0; i < all.size(); ++i) {
            const bool closed = (list[i].revents & POLLHUP) != 0;
            if (closed != (all[i].uses == 0) && ++failures <= 20)
                printf("FAILED line %d: file %zu is %s with %d uses after%s\n", line, i, closed ? "closed" : "open", all[i].uses, last_calls());
        }
    }
    // Whether `fd` is the file `index`.
    bool is(int fd, int index) {
        char c = static_cast<char>(index), got = 0;
        return write(fd, &c, 1) == 1 && read(all[static_cast<size_t>(index)].reader, &got, 1) == 1 && got == c;
    }
};

struct Unit {  // what one call sent
    std::string text;
    std::vector<int> files;
};

// What Linux gives a reader: up to `room` bytes, and of a stream not beyond the
// first message with descriptors. (MSG_PEEK shows those of a stream before the
// reader has come to them.)
Unit model_receive(std::deque<Unit>& queue, bool stream, size_t room, bool peek) {
    Unit out;
    if (!stream) {
        out = queue.front();
        if (!peek) queue.pop_front();
        return out;
    }
    for (size_t i = 0; i < queue.size() && (room || peek);) {
        Unit& u = queue[i];
        const size_t n = std::min(room, u.text.size());
        out.text += u.text.substr(0, n);
        out.files = u.files;
        room -= n;
        if (peek) {
            ++i;
        } else {
            u.files.clear();
            u.text.erase(0, n);
            if (!u.text.empty()) break;
            queue.pop_front();
        }
        if (!out.files.empty()) break;
    }
    return out;
}

void test_calls(int type, bool by_connect, uint32_t seed) {
    std::mt19937 random(seed);
    const auto pick = [&](size_t n) { return static_cast<size_t>(random() % n); };
    trail = std::string(" ") + type_name(type) + (by_connect ? " (connect)" : "") + " seed " + std::to_string(seed) + ":";
    int fd[2];
    if (!make(type, by_connect, fd)) {
        ++failures;
        printf("FAILED to make a %s: errno %d\n", type_name(type), errno);
        return;
    }
    const bool stream = type == SOCK_STREAM;
    Files files;
    struct Held {
        int fd, index;
    };
    std::vector<Held> held;
    const auto let_go = [&](size_t i) {
        close(held[i].fd);
        --files.all[static_cast<size_t>(held[i].index)].uses;
        held.erase(held.begin() + static_cast<ptrdiff_t>(i));
    };
    std::deque<Unit> sent[2];  // to fd[i]
    unsigned char next = 'a';
    char what[100];
    const auto receive_one = [&](size_t i) {
        std::deque<Unit>& queue = sent[i];
        static constexpr size_t kRooms[] = {1, 4, 10, 500, 5000};
        static constexpr size_t kControl[] = {0, 8, 16, 19, 20, 24, 28, 100, 1000};
        const size_t room = kRooms[pick(5)], control_room = kControl[pick(9)];
        const bool plain = pick(4) == 0, peek = pick(4) == 0, cloexec = pick(2);
        const bool empty = queue.empty();
        const int flags = (peek ? MSG_PEEK : 0) | (empty || pick(2) ? MSG_DONTWAIT : 0);
        snprintf(what, sizeof what, " %zu%s(%zu, %zu, 0x%x%s)", i, plain ? "recv" : "recvmsg", room, control_room, flags, cloexec ? ", CLOEXEC" : "");
        trail += what;
        if (plain) {  // the descriptors are lost
            char data[5000];
            long r;
            if (flags || pick(2)) r = result(recv(fd[i], data, room, flags));
            else if (pick(2)) r = result(read(fd[i], data, room));
            else {
                iovec part[2] = {{data, room / 2}, {data + room / 2, room - room / 2}};
                r = result(readv(fd[i], part, 2));
            }
            if (empty) {
                CHECK_IS(r, -EAGAIN);
                return;
            }
            const Unit want = model_receive(queue, stream, room, peek);
            const size_t n = std::min(room, want.text.size());
            CHECK_IS(r, static_cast<long>(n));
            CHECK_IS(memcmp(data, want.text.data(), n), 0);
            if (!peek)
                for (const int f : want.files) --files.all[static_cast<size_t>(f)].uses;
            return;
        }
        const Received got = receive(fd[i], room, control_room, flags | (cloexec ? MSG_CMSG_CLOEXEC : 0));
        if (empty) {
            CHECK_IS(got.result, -EAGAIN);
            return;
        }
        const Unit want = model_receive(queue, stream, room, peek);
        const size_t n = std::min(room, want.text.size());
        CHECK_IS(got.result, static_cast<long>(n));
        CHECK_IS(got.text == want.text.substr(0, n), 1);
        // As many as fit; the others are closed.
        const size_t fit = control_room <= sizeof(cmsghdr) ? 0 : std::min(want.files.size(), (control_room - sizeof(cmsghdr)) / sizeof(int));
        CHECK_IS(static_cast<long>(got.list.size()), static_cast<long>(fit));
        CHECK_IS(static_cast<long>(got.control), static_cast<long>(fit ? std::min(control_room, CMSG_SPACE(fit * sizeof(int))) : 0));
        CHECK_IS(got.flags, (fit < want.files.size() ? MSG_CTRUNC : 0) | (!stream && want.text.size() > room ? MSG_TRUNC : 0) | (cloexec ? MSG_CMSG_CLOEXEC : 0));
        if (!peek)
            for (const int f : want.files) --files.all[static_cast<size_t>(f)].uses;
        for (size_t k = 0; k < std::min(fit, got.list.size()); ++k) {
            CHECK_IS(files.is(got.list[k], want.files[k]), 1);
            CHECK_IS(fcntl(got.list[k], F_GETFD), cloexec ? FD_CLOEXEC : 0);
            ++files.all[static_cast<size_t>(want.files[k])].uses;
            held.push_back({got.list[k], want.files[k]});
        }
    };
    for (int step = 0; step < 50; ++step) {
        const size_t i = pick(2);
        const size_t kind = pick(10);
        if (kind < 4) {  // send
            static constexpr size_t kSizes[] = {0, 1, 2, 5, 17, 300};
            std::deque<Unit>& queue = sent[1 - i];
            if (queue.size() >= 8) continue;
            Unit u;
            for (size_t n = kSizes[pick(6)]; n; --n) u.text += static_cast<char>(next++);
            std::vector<int> list;
            for (size_t n = pick(2) ? pick(5) : 0; n; --n) {
                if (held.empty() || pick(2)) {
                    int index = 0;
                    const int made = files.make(index);
                    held.push_back({made, index});
                }
                const Held& h = held[pick(held.size())];
                list.push_back(h.fd);
                u.files.push_back(h.index);
            }
            const bool bad = pick(12) == 0;  // one that is not open: nothing is sent
            if (bad) list.insert(list.begin() + static_cast<ptrdiff_t>(pick(list.size() + 1)), pick(2) ? -1 : 9999);
            snprintf(what, sizeof what, " %zusend(%zu, %zu%s)", i, u.text.size(), u.files.size(), bad ? " and a bad one" : "");
            trail += what;
            const long r = send_with(fd[i], u.text, list, pick(2) ? MSG_DONTWAIT : 0, pick(2) ? SIZE_MAX : 1 + pick(3));
            CHECK_IS(r, bad ? -EBADF : static_cast<long>(u.text.size()));
            if (!bad && !(stream && u.text.empty())) {
                for (const int f : u.files) ++files.all[static_cast<size_t>(f)].uses;
                queue.push_back(u);
            }
        } else if (kind < 7) {
            receive_one(i);
        } else {  // the sender, or who received it, closes a descriptor
            if (held.empty()) continue;
            const size_t k = pick(held.size());
            snprintf(what, sizeof what, " close(file %d)", held[k].index);
            trail += what;
            let_go(k);
        }
        if (step % 5 == 0) files.check(__LINE__);
    }
    while (!held.empty()) let_go(0);
    files.check(__LINE__);
    // Only what is on its way is open now. The end of one side closes what was
    // sent to it; what it sent itself still arrives.
    const auto end = [&](size_t i) {
        snprintf(what, sizeof what, " %zuclose", i);
        trail += what;
        close(fd[i]);
        for (const Unit& u : sent[i])
            for (const int f : u.files) --files.all[static_cast<size_t>(f)].uses;
        sent[i].clear();
        files.check(__LINE__);
    };
    const size_t first = pick(2);
    const bool unread = !sent[first].empty();  // (and Linux's reader gets ECONNRESET once, then)
    end(first);
    if (!unread && !sent[1 - first].empty()) receive_one(1 - first);
    while (!held.empty()) let_go(0);
    files.check(__LINE__);
    end(1 - first);
}

// Passes `fd` on through a new pair and closes it before it is received.
int pass(int fd, int type = SOCK_STREAM) {
    int s[2];
    if (socketpair(AF_UNIX, type, 0, s) != 0) return -1;
    CHECK_IS(send_with(s[0], "x", {fd}), 1);
    close(fd);
    close(s[0]);
    const Received got = receive(s[1], 10, CMSG_SPACE(sizeof(int)));
    CHECK_IS(got.result, 1);
    CHECK_IS(static_cast<long>(got.list.size()), 1);
    close(s[1]);
    return got.list.empty() ? -1 : got.list[0];
}

void test_kinds(const std::string& folder) {
    char b[16] = {};
    trail = " a file";
    const std::string path = folder + "/axrb-descriptor-test";
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK_IS(fd >= 0, 1);
    CHECK_IS(write(fd, "0123456789", 10), 10);
    CHECK_IS(lseek(fd, 3, SEEK_SET), 3);
    const int twin = dup(fd);
    fd = pass(fd);
    CHECK_IS(read(fd, b, 2), 2);
    CHECK_IS(memcmp(b, "34", 2), 0);
    CHECK_IS(lseek(twin, 0, SEEK_CUR), 5);  // one open file, one position
    close(fd);
    close(twin);
    trail = " a directory";
    fd = pass(open(folder.c_str(), O_RDONLY | O_DIRECTORY));
    CHECK_IS(result(unlinkat(fd, "axrb-descriptor-test", 0)), 0);
    CHECK_IS(result(access(path.c_str(), F_OK)), -ENOENT);
    close(fd);

    trail = " a pipe";
    int ends[2];
    CHECK_IS(pipe(ends), 0);
    ends[0] = pass(ends[0], SOCK_DGRAM);
    ends[1] = pass(ends[1], SOCK_SEQPACKET);
    CHECK_IS(write(ends[1], "abc", 3), 3);
    close(ends[1]);
    CHECK_IS(read(ends[0], b, 9), 3);
    CHECK_IS(read(ends[0], b, 9), 0);
    close(ends[0]);

    trail = " a local socket";
    CHECK_IS(socketpair(AF_UNIX, SOCK_STREAM, 0, ends), 0);
    CHECK_IS(write(ends[1], "before", 6), 6);
    ends[0] = pass(ends[0]);
    CHECK_IS(write(ends[1], "+after", 6), 6);
    CHECK_IS(read(ends[0], b, 16), 12);
    CHECK_IS(write(ends[0], "back", 4), 4);
    CHECK_IS(read(ends[1], b, 16), 4);
    close(ends[0]);
    CHECK_IS(read(ends[1], b, 16), 0);
    close(ends[1]);

    trail = " a TCP listener and its connection";
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    CHECK_IS(bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof a), 0);
    CHECK_IS(listen(listener, 1), 0);
    CHECK_IS(getsockname(listener, reinterpret_cast<sockaddr*>(&a), &n), 0);
    listener = pass(listener);
    int client = socket(AF_INET, SOCK_STREAM, 0);
    CHECK_IS(result(connect(client, reinterpret_cast<sockaddr*>(&a), sizeof a)), 0);
    client = pass(client);
    const int server = pass(accept(listener, nullptr, nullptr));
    CHECK_IS(write(client, "hello", 5), 5);
    CHECK_IS(read(server, b, 16), 5);
    close(client);
    CHECK_IS(read(server, b, 16), 0);
    close(server);
    close(listener);

    trail = " shared memory";
    fd = static_cast<int>(syscall(__NR_memfd_create, "axrb-descriptor-test", 1u /* MFD_CLOEXEC */));
    if (fd >= 0) {
        CHECK_IS(ftruncate(fd, 65536), 0);
        CHECK_IS(pwrite(fd, "shared", 7, 5000), 7);
        fd = pass(fd);
        struct stat st {};
        CHECK_IS(fstat(fd, &st), 0);
        CHECK_IS(st.st_size, 65536);
        auto* memory = static_cast<char*>(mmap(nullptr, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
        CHECK_IS(memory != MAP_FAILED, 1);
        if (memory != MAP_FAILED) {
            CHECK_IS(strcmp(memory + 5000, "shared"), 0);
            munmap(memory, 65536);
        }
        close(fd);
    }

    trail = " an eventfd";
    fd = pass(eventfd(5, EFD_NONBLOCK));
    uint64_t value = 0;
    CHECK_IS(read(fd, &value, 8), 8);
    CHECK_IS(static_cast<long>(value), 5);
    CHECK_IS(result(read(fd, &value, 8)), -EAGAIN);  // O_NONBLOCK belongs to the file

    trail = " an epoll";
    int epoll = epoll_create1(EPOLL_CLOEXEC);
    epoll_event event{EPOLLIN, {.u64 = 77}};
    CHECK_IS(epoll_ctl(epoll, EPOLL_CTL_ADD, fd, &event), 0);
    epoll = pass(epoll);
    value = 1;
    CHECK_IS(write(fd, &value, 8), 8);
    event = {};
    CHECK_IS(epoll_wait(epoll, &event, 1, 1000), 1);
    CHECK_IS(static_cast<long>(event.data.u64), 77);
    // A file that is only on its way is still watched.
    int s[2];
    CHECK_IS(socketpair(AF_UNIX, SOCK_STREAM, 0, s), 0);
    CHECK_IS(send_with(s[0], "x", {fd}), 1);
    close(fd);
    CHECK_IS(epoll_wait(epoll, &event, 1, 0), 1);
    CHECK_IS(static_cast<long>(receive(s[1], 1, 0).result), 1);
    CHECK_IS(epoll_wait(epoll, &event, 1, 0), 0);
    close(epoll);
    close(s[0]);
    close(s[1]);
}

long send_control(int s, const void* control, size_t size) {
    iovec part{const_cast<char*>("x"), 1};
    msghdr m{};
    m.msg_iov = &part;
    m.msg_iovlen = 1;
    m.msg_control = const_cast<void*>(control);
    m.msg_controllen = size;
    return result(sendmsg(s, &m, MSG_DONTWAIT));
}

void test_errors() {
    int s[2];
    CHECK_IS(socketpair(AF_UNIX, SOCK_DGRAM, 0, s), 0);
    Files files;
    int index;
    const int fd = files.make(index);
    trail = " 254 descriptors";
    CHECK_IS(send_with(s[0], "x", std::vector<int>(254, fd)), -EINVAL);
    CHECK_IS(send_with(s[0], "x", std::vector<int>(254, fd), 0, 200), -EINVAL);
    trail = " odd control messages";
    struct {
        size_t length;
        int level = SOL_SOCKET, type = SCM_RIGHTS;
        int list[4];
    } c{};
    c.list[0] = c.list[1] = fd;
    for (const size_t length : {size_t{0}, size_t{15}, sizeof c + 1, size_t{1} << 40, SIZE_MAX}) {
        c.length = length;
        CHECK_IS(send_control(s[0], &c, sizeof c), -EINVAL);
    }
    CHECK_IS(receive(s[1], 1, 100, MSG_DONTWAIT).result, -EAGAIN);  // nothing of these was sent
    const auto arrive = [&](size_t length, size_t size, size_t want) {
        c.length = length;
        CHECK_IS(send_control(s[0], &c, size), 1);
        const Received got = receive(s[1], 1, 100, MSG_DONTWAIT);
        CHECK_IS(got.result, 1);
        CHECK_IS(static_cast<long>(got.list.size()), static_cast<long>(want));
        for (const int f : got.list) close(f);
    };
    arrive(CMSG_LEN(4), sizeof c, 1);
    arrive(CMSG_LEN(4), CMSG_LEN(4), 1);  // without the padding
    arrive(CMSG_LEN(7), sizeof c, 1);     // what is no whole number is left out
    arrive(CMSG_LEN(8), sizeof c, 2);
    arrive(CMSG_LEN(0), CMSG_SPACE(0), 0);
    arrive(CMSG_LEN(4), 15, 0);  // too short to hold one
    c.level = 12345;             // for somebody else
    arrive(CMSG_LEN(4), sizeof c, 0);
    CHECK_IS(send_control(s[0], reinterpret_cast<void*>(8), 24), -EFAULT);
    trail = " 253 descriptors";
    CHECK_IS(send_with(s[0], "x", std::vector<int>(253, fd), 0, 100), 1);
    close(fd);
    const Received got = receive(s[1], 1, CMSG_SPACE(253 * 4));
    CHECK_IS(static_cast<long>(got.list.size()), 253);
    CHECK_IS(got.flags, 0);
    for (size_t i = 0; i < got.list.size(); ++i) {
        files.check(__LINE__);
        close(got.list[i]);
    }
    files.all[0].uses = 0;
    files.check(__LINE__);
    close(s[0]);
    close(s[1]);
}

// A socket on its way through itself, and sockets in sockets in sockets.
void test_sockets_in_sockets() {
    for (int way = 0; way < 3; ++way) {
        trail = " the sender through itself, way " + std::to_string(way);
        int s[2];
        CHECK_IS(socketpair(AF_UNIX, SOCK_STREAM, 0, s), 0);
        Files files;
        int index;
        const int fd = files.make(index);
        CHECK_IS(send_with(s[0], "x", {s[0], fd}), 1);
        close(s[0]);
        close(fd);
        char b[4];
        files.check(__LINE__);  // open
        if (way == 0) {
            CHECK_IS(result(recv(s[1], b, 4, 0)), 1);  // its last descriptor is lost here
            CHECK_IS(result(recv(s[1], b, 4, MSG_DONTWAIT)), 0);
            files.all[0].uses = 0;
        } else if (way == 1) {
            const Received got = receive(s[1], 4, 100);
            CHECK_IS(static_cast<long>(got.list.size()), 2);
            for (const int f : got.list) close(f);
            CHECK_IS(result(recv(s[1], b, 4, MSG_DONTWAIT)), 0);
            files.all[0].uses = 0;
        }
        if (way < 2) files.check(__LINE__);
        close(s[1]);
        files.all[0].uses = 0;
        files.check(__LINE__);
    }
    rlimit limit{};
    getrlimit(RLIMIT_NOFILE, &limit);
    const int depth = static_cast<int>(std::min<rlim_t>(limit.rlim_cur, 20000)) / 2;
    trail = " " + std::to_string(depth) + " sockets in sockets";
    Files files;
    int index;
    int last = files.make(index);
    for (int i = 0; i < depth; ++i) {
        int s[2];
        CHECK_IS(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, s), 0);
        const long r = send_with(s[0], "x", {last});
        close(last);
        close(s[0]);
        last = s[1];
        if (r == -ETOOMANYREFS) {  // Linux before 6.10 allows only four
            files.all[0].uses = 0;
            break;
        }
        CHECK_IS(r, 1);
        if (r != 1) break;
    }
    files.check(__LINE__);
    close(last);
    files.all[0].uses = 0;
    files.check(__LINE__);
}

// More descriptors on their way than one may have open.
void test_limit() {
    trail = " the limit";
    rlimit limit{};
    getrlimit(RLIMIT_NOFILE, &limit);
    int fd = eventfd(0, 0);
    std::vector<int> open;
    long sent = 0, r = 0;
    while (r >= 0 && sent < 100000) {
        int s[2];
        CHECK_IS(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, s), 0);
        open.insert(open.end(), s, s + 2);
        for (int i = 0; i < 8 && (r = send_with(s[0], "x", std::vector<int>(200, fd), MSG_DONTWAIT)) == 1; ++i) sent += 200;
    }
    CHECK_IS(r, -ETOOMANYREFS);
    const long most = static_cast<long>(limit.rlim_cur);
    if (sent <= most || sent > most + 200) CHECK_IS(sent, most);
    for (const int s : open) close(s);
    fd = pass(fd);  // works again
    close(fd);
}

// No free descriptor is left for the reader.
void test_full_table() {
    trail = " a full table";
    rlimit limit{};
    getrlimit(RLIMIT_NOFILE, &limit);
#ifndef __ANDROID__
    const rlimit low{300, limit.rlim_max};
    setrlimit(RLIMIT_NOFILE, &low);
#endif
    int s[2];
    CHECK_IS(socketpair(AF_UNIX, SOCK_DGRAM, 0, s), 0);
    Files files;
    int index;
    const int fd = files.make(index);
    for (int i = 0; i < 2; ++i) CHECK_IS(send_with(s[0], "abc", {fd, fd, fd}), 3);
    std::vector<int> all;
    for (int last = 3; (last = fcntl(fd, F_DUPFD, last)) >= 0;) all.push_back(last);
    close(all.back());
    all.pop_back();
    const Received got = receive(s[1], 9, 100, MSG_DONTWAIT);
    CHECK_IS(got.result, 3);
    CHECK_IS(static_cast<long>(got.list.size()), 1);
    CHECK_IS(got.flags, MSG_CTRUNC);
    const Received none = receive(s[1], 9, 100, MSG_DONTWAIT);
    CHECK_IS(none.result, 3);
    CHECK_IS(static_cast<long>(none.list.size() + none.control), 0);
    CHECK_IS(none.flags, MSG_CTRUNC);
    for (const int f : all) close(f);
    for (const int f : got.list) close(f);
    close(fd);
    files.all[0].uses = 0;
    files.check(__LINE__);
    close(s[0]);
    close(s[1]);
#ifndef __ANDROID__
    setrlimit(RLIMIT_NOFILE, &limit);
#endif
}

// Messages with descriptors in a stream that is nearly full, or longer than all of its room.
void test_full_stream() {
    trail = " a full stream";
    int s[2];
    CHECK_IS(socketpair(AF_UNIX, SOCK_STREAM, 0, s), 0);
    std::string all, got;
    const std::string filler(700, 'f'), message(1000, 'm');
    size_t came = 0;  // how much was read when the descriptor came
    const auto read_some = [&](size_t room) {
        const Received part = receive(s[1], room, 100, MSG_DONTWAIT);
        got += part.text;
        for (const int f : part.list) close(f);
        if (!part.list.empty()) {
            CHECK_IS(static_cast<long>(came), 0);
            came = got.size();
        }
        return part.result > 0;
    };
    long r;
    while ((r = result(send(s[0], filler.data(), filler.size(), MSG_DONTWAIT))) > 0) all.append(static_cast<size_t>(r), 'f');
    CHECK_IS(r, -EAGAIN);
    const int fd = eventfd(3, 0);
    while ((r = send_with(s[0], message, {fd}, MSG_DONTWAIT)) == -EAGAIN && read_some(500)) {
    }
    CHECK_IS(r, 1000);  // in one piece
    all += message;
    while ((r = result(send(s[0], "later", 5, MSG_DONTWAIT))) == -EAGAIN && read_some(500)) {
    }
    CHECK_IS(r, 5);
    while (read_some(5000)) {
    }
    CHECK_IS(got == all + "later", 1);
    // (With the first bytes of the message, which may come after some of the filler.)
    CHECK_IS(came > all.size() - 1000 && came <= all.size(), 1);

    trail = " a long message";
    std::string big;
    for (int i = 0; i < 250000; ++i) big += static_cast<char>(i * 7 / 5);
    std::atomic<long> sent{0};
    std::thread sender([&] { sent = send_with(s[0], big, {fd}); });
    got.clear();
    size_t descriptors = 0;
    while (got.size() < big.size()) {
        const Received part = receive(s[1], 300000, 100);
        if (part.result <= 0) break;
        descriptors += part.list.size();
        CHECK_IS(static_cast<long>(descriptors), 1);  // with the first part
        got += part.text;
        for (const int f : part.list) close(f);
    }
    sender.join();
    CHECK_IS(sent, 250000);
    CHECK_IS(got == big, 1);
    for (const int f : {fd, s[0], s[1]}) close(f);
}

void test_many_at_once() {
    trail = " sendmmsg and recvmmsg";
    int s[2];
    CHECK_IS(socketpair(AF_UNIX, SOCK_DGRAM, 0, s), 0);
    Files files;
    mmsghdr list[3] = {};
    iovec part[3];
    char text[3] = {'a', 'b', 'c'};
    alignas(cmsghdr) char control[3][CMSG_SPACE(4)] = {};
    int fds[3];
    for (int i = 0; i < 3; ++i) {
        int index;
        fds[i] = files.make(index);
        part[i] = {text + i, 1};
        msghdr& m = list[i].msg_hdr;
        m.msg_iov = part + i;
        m.msg_iovlen = 1;
        m.msg_control = control[i];
        m.msg_controllen = sizeof control[i];
        cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(4);
        memcpy(CMSG_DATA(c), fds + i, 4);
    }
    CHECK_IS(result(sendmmsg(s[0], list, 3, 0)), 3);
    for (const int fd : fds) close(fd);
    memset(control, 0, sizeof control);
    CHECK_IS(result(recvmmsg(s[1], list, 3, 0, nullptr)), 3);
    for (int i = 0; i < 3; ++i) {
        int fd = -1;
        CHECK_IS(static_cast<long>(list[i].msg_hdr.msg_controllen), CMSG_SPACE(4));
        memcpy(&fd, control[i] + CMSG_LEN(0), 4);
        CHECK_IS(files.is(fd, i), 1);
        files.check(__LINE__);
        close(fd);
        files.all[static_cast<size_t>(i)].uses = 0;
    }
    files.check(__LINE__);
    close(s[0]);
    close(s[1]);
}

// Several threads send and receive on the same sockets, some lose what they
// got: every file arrives at most once and none stays open.
void test_threads(int type) {
    trail = std::string(" ") + type_name(type) + ", threads";
    constexpr int kSenders = 3, kReaders = 3, kEach = 400;
    int s[2];
    CHECK_IS(socketpair(AF_UNIX, type, 0, s), 0);
    Files files;
    std::vector<int> ends;
    for (int i = 0; i < kSenders * kEach; ++i) {
        int index;
        ends.push_back(files.make(index));
        if (ends.back() < 0) {
            CHECK_IS(errno, 0);
            return;
        }
    }
    std::atomic<int> received{0}, dropped{0}, wrong{0};
    std::vector<std::thread> threads;
    for (int k = 0; k < kSenders; ++k)
        threads.emplace_back([&, k] {
            for (int i = k * kEach; i < (k + 1) * kEach; ++i) {
                if (send_with(s[0], "0123", {ends[static_cast<size_t>(i)]}) != 4) ++wrong;
                close(ends[static_cast<size_t>(i)]);
            }
        });
    std::vector<std::thread> readers;
    for (int k = 0; k < kReaders; ++k)
        readers.emplace_back([&, k] {
            for (;;) {
                if (k == 2) {
                    char b[4];
                    const long r = result(read(s[1], b, 4));
                    if (r <= 0 || b[0] == 'e') return;
                    ++dropped;
                    continue;
                }
                const Received got = receive(s[1], 4, 100);
                if (got.result <= 0 || got.text[0] == 'e') return;
                if (got.list.size() != 1 || got.text != "0123" || got.flags) ++wrong;
                if (!got.list.empty()) {
                    if (write(got.list[0], "x", 1) == 1) ++received;
                    close(got.list[0]);
                }
            }
        });
    for (std::thread& t : threads) t.join();
    for (int k = 0; k < kReaders; ++k) send(s[0], "end.", 4, 0);
    for (std::thread& t : readers) t.join();
    CHECK_IS(wrong, 0);
    CHECK_IS(received + dropped, kSenders * kEach);
    int marks = 0;
    for (Files::One& one : files.all) {
        char b[4];
        const ssize_t n = read(one.reader, b, 4);
        if (n > 0) marks += static_cast<int>(n);
        one.uses = 0;
    }
    CHECK_IS(marks, received);
    files.check(__LINE__);
    close(s[0]);
    close(s[1]);
}

// Sockets that are closed while others send to them: nothing stays open.
void test_close_race(int type) {
    trail = std::string(" ") + type_name(type) + ", closed while something is sent";
    constexpr int kRounds = 500;
    int s[2], fd = -1;
    std::atomic<int> ready{0}, sent{0};
    std::thread sender([&] {
        for (int round = 1; round <= kRounds; ++round) {
            while (ready < round) sched_yield();
            for (int i = 0; i < 20; ++i) send_with(s[0], "x", {fd}, MSG_DONTWAIT | MSG_NOSIGNAL);
            sent = round;
        }
    });
    for (int round = 1; round <= kRounds; ++round) {
        Files files;
        int index = 0;
        CHECK_IS(socketpair(AF_UNIX, type, 0, s), 0);
        fd = files.make(index);
        ready = round;
        for (std::atomic<int> i{0}; i < round * 8; ++i) {
        }
        close(s[1]);
        while (sent < round) sched_yield();
        close(fd);
        files.all[0].uses = 0;
        files.check(__LINE__);  // though the sender's socket is still open
        close(s[0]);
    }
    sender.join();
}

#ifdef __ANDROID__
// AHardwareBuffer_sendHandleToUnixSocket() and its counterpart.
void test_hardware_buffer() {
    trail = " an AHardwareBuffer";
    void* lib = dlopen("libandroid.so", RTLD_NOW);
#define FUNCTION(name) const auto name##_ = lib ? reinterpret_cast<decltype(&name)>(dlsym(lib, #name)) : nullptr
    FUNCTION(AHardwareBuffer_allocate);
    FUNCTION(AHardwareBuffer_release);
    FUNCTION(AHardwareBuffer_describe);
    FUNCTION(AHardwareBuffer_lock);
    FUNCTION(AHardwareBuffer_unlock);
    FUNCTION(AHardwareBuffer_sendHandleToUnixSocket);
    FUNCTION(AHardwareBuffer_recvHandleFromUnixSocket);
    CHECK_IS(AHardwareBuffer_allocate_ && AHardwareBuffer_sendHandleToUnixSocket_ && AHardwareBuffer_recvHandleFromUnixSocket_, 1);
    if (!AHardwareBuffer_recvHandleFromUnixSocket_) return;
    const AHardwareBuffer_Desc desc{64, 32, 1, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
                                    AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, 0, 0, 0};
    for (const int type : {SOCK_STREAM, SOCK_SEQPACKET}) {
        int s[2];
        CHECK_IS(socketpair(AF_UNIX, type, 0, s), 0);
        AHardwareBuffer* first[2] = {};
        for (int i = 0; i < 2; ++i) {
            CHECK_IS(AHardwareBuffer_allocate_(&desc, &first[i]), 0);
            void* pixels = nullptr;
            CHECK_IS(AHardwareBuffer_lock_(first[i], AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &pixels), 0);
            if (pixels) memset(pixels, 10 + i, 64 * 4);
            CHECK_IS(AHardwareBuffer_unlock_(first[i], nullptr), 0);
            CHECK_IS(AHardwareBuffer_sendHandleToUnixSocket_(first[i], s[0]), 0);
            AHardwareBuffer_release_(first[i]);  // it lives on in the socket
        }
        for (int i = 0; i < 2; ++i) {
            AHardwareBuffer* got = nullptr;
            CHECK_IS(AHardwareBuffer_recvHandleFromUnixSocket_(s[1], &got), 0);
            if (!got) continue;
            AHardwareBuffer_Desc is{};
            AHardwareBuffer_describe_(got, &is);
            CHECK_IS(is.width == 64 && is.height == 32 && is.layers == 1 && is.format == desc.format, 1);
            void* pixels = nullptr;
            CHECK_IS(AHardwareBuffer_lock_(got, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &pixels), 0);
            if (pixels) CHECK_IS(static_cast<unsigned char*>(pixels)[255], 10 + i);
            CHECK_IS(AHardwareBuffer_unlock_(got, nullptr), 0);
            AHardwareBuffer_release_(got);
        }
        // Something else, nothing, nobody.
        AHardwareBuffer* none = nullptr;
        const int fd = eventfd(0, 0);
        CHECK_IS(send_with(s[0], "0123456789abcdef", {fd}), 16);
        close(fd);
        CHECK_IS(AHardwareBuffer_recvHandleFromUnixSocket_(s[1], &none), -EINVAL);
        CHECK_IS(write(s[0], "0123456789abcdef", 16), 16);
        CHECK_IS(AHardwareBuffer_recvHandleFromUnixSocket_(s[1], &none), -EINVAL);
        fcntl(s[1], F_SETFL, O_NONBLOCK);
        CHECK_IS(AHardwareBuffer_recvHandleFromUnixSocket_(s[1], &none), -EAGAIN);
        AHardwareBuffer* last = nullptr;
        CHECK_IS(AHardwareBuffer_allocate_(&desc, &last), 0);
        close(s[1]);
        CHECK_IS(AHardwareBuffer_sendHandleToUnixSocket_(last, s[0]), -EPIPE);
        close(s[0]);
        CHECK_IS(AHardwareBuffer_sendHandleToUnixSocket_(last, s[0]), -EBADF);
        AHardwareBuffer_release_(last);
    }
}
#endif

int run_test(int argc, char** argv) {
    uint32_t seed = 1;
    std::string folder = "/data/local/tmp";
#ifndef __ANDROID__
    folder = "/tmp";
#endif
    for (int i = 0; i < argc; ++i)
        if (!strncmp(argv[i], "--seed=", 7)) seed = static_cast<uint32_t>(atoi(argv[i] + 7)) * 1000;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    std::thread([] {
        sleep(40);
        printf("FAILED: hangs after%s\n", trail.c_str());
        _exit(1);
    }).detach();
#ifndef __ANDROID__
    // (Enough files for the threads.)
    rlimit limit{};
    getrlimit(RLIMIT_NOFILE, &limit);
    limit.rlim_cur = std::min<rlim_t>(limit.rlim_max, 8192);
    setrlimit(RLIMIT_NOFILE, &limit);
#endif
    const double start = now_ms();
    test_kinds(folder);
    test_errors();
    for (const int type : {SOCK_STREAM, SOCK_DGRAM, SOCK_SEQPACKET})
        for (uint32_t i = 0; i < 300; ++i) test_calls(type, type != SOCK_DGRAM && i % 2, seed + i);
    test_sockets_in_sockets();
    test_full_stream();
    test_many_at_once();
    for (const int type : {SOCK_STREAM, SOCK_DGRAM, SOCK_SEQPACKET}) {
        test_threads(type);
        test_close_race(type);
    }
    test_limit();
    test_full_table();
#ifdef __ANDROID__
    test_hardware_buffer();
#endif
    printf("descriptor passing test: %d failures (%.1f s)\n", failures, (now_ms() - start) / 1000);
    fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_descriptor_passing_test(int argc, char** argv, char**) { return run_test(argc, argv); }

#ifndef __ANDROID__
int main(int argc, char** argv) { return run_test(argc, argv); }
#endif
