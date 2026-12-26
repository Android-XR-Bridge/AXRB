// HLE runtime test: memory shared by several mappings of one file or memfd, as
// JIT compilers (one view writable, one executable), ring buffers and
// databases use it. An ARM64 shared library built with the NDK; run with
//   axrb-direct --hle libaxrb_shared_memory_test.so --hle-entry axrb_shared_memory_test
// In the build: the test "shared-memory". The same source is a Linux program
// (g++ -DSTANDALONE), where every check holds.
// It prints the failed checks by name and returns their number.

#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <atomic>
#include <string>

namespace {

int failures = 0, checks = 0;
std::string kind;  // which object the checks are about
#define CHECK(condition) \
    do { \
        ++checks; \
        errno = 0; \
        if (!(condition)) { \
            ++failures; \
            printf("FAIL %s, line %d: %s (errno %d)\n", kind.c_str(), __LINE__, #condition, errno); \
            fflush(stdout); \
        } \
    } while (0)

constexpr size_t kPage = 4096;
constexpr int RW = PROT_READ | PROT_WRITE, RX = PROT_READ | PROT_EXEC;
using Words = volatile uint32_t*;

Words map(int fd, size_t pages, size_t first = 0, int prot = RW, int flags = MAP_SHARED, void* at = nullptr) {
    void* p = mmap(at, pages * kPage, prot, flags, fd, static_cast<off_t>(first * kPage));
    CHECK(p != MAP_FAILED);
    return p == MAP_FAILED ? nullptr : static_cast<Words>(p);
}
void unmap(Words p, size_t pages) { CHECK(munmap(const_cast<uint32_t*>(p), pages * kPage) == 0); }
constexpr size_t W = kPage / 4;  // words of a page

int memfd(const char* name) { return static_cast<int>(syscall(SYS_memfd_create, name, 0u)); }

// Two views of `fd`, which has at least 8 pages, and what else can be done with it.
void views(int fd) {
    Words a = map(fd, 8), b = map(fd, 8), r = map(fd, 8, 0, PROT_READ), x = map(fd, 8, 0, RX);
    if (!a || !b || !r || !x) return;
    CHECK(a != b);
    a[0] = 11;
    CHECK(b[0] == 11 && r[0] == 11 && x[0] == 11);
    b[1] = 12;
    CHECK(a[1] == 12 && r[1] == 12);
    a[1] = 13;  // both have been read and written by now
    CHECK(b[1] == 13 && r[1] == 13 && x[1] == 13);
    a[7 * W + 5] = 14;
    CHECK(b[7 * W + 5] == 14);
    // Atomics work across views.
    reinterpret_cast<std::atomic<uint32_t>*>(const_cast<uint32_t*>(a + 2))->fetch_add(3);
    reinterpret_cast<std::atomic<uint32_t>*>(const_cast<uint32_t*>(b + 2))->fetch_add(4);
    CHECK(r[2] == 7);
    // Overlapping parts of the file.
    Words c = map(fd, 3, 2);
    if (!c) return;
    a[2 * W + 1] = 21, a[4 * W + 1] = 22;
    CHECK(c[1] == 21 && c[2 * W + 1] == 22);
    c[W] = 23;
    CHECK(a[3 * W] == 23 && b[3 * W] == 23);
    // The descriptor beside the views, without msync.
    uint32_t v = 31;
    CHECK(pwrite(fd, &v, 4, 5 * kPage) == 4);
    CHECK(a[5 * W] == 31 && b[5 * W] == 31);
    a[5 * W + 1] = 32;
    CHECK(pread(fd, &v, 4, 5 * kPage + 4) == 4 && v == 32);
    CHECK(lseek(fd, 6 * kPage, SEEK_SET) == static_cast<off_t>(6 * kPage));
    v = 33;
    CHECK(write(fd, &v, 4) == 4 && a[6 * W] == 33);
    // The kernel layer writes into one view.
    int ends[2];
    CHECK(pipe(ends) == 0);
    v = 34;
    CHECK(write(ends[1], &v, 4) == 4 && read(ends[0], const_cast<uint32_t*>(a + 6 * W + 1), 4) == 4 && b[6 * W + 1] == 34);
    close(ends[0]), close(ends[1]);
    // A private mapping starts with what is there and keeps its writes to itself.
    a[W + 1] = 41;
    Words p = map(fd, 2, 0, RW, MAP_PRIVATE);
    if (p) {
        CHECK(p[W + 1] == 41);
        p[W + 1] = 42;
        CHECK(a[W + 1] == 41 && p[W + 1] == 42);
        a[W + 1] = 43;
        CHECK(p[W + 1] == 42 && b[W + 1] == 43);
        unmap(p, 2);
    }
    // Protection belongs to the view.
    CHECK(mprotect(const_cast<uint32_t*>(b), 2 * kPage, PROT_NONE) == 0);
    a[3] = 51;
    CHECK(mprotect(const_cast<uint32_t*>(b), 2 * kPage, PROT_READ) == 0);
    CHECK(b[3] == 51);
    CHECK(mprotect(const_cast<uint32_t*>(b), 2 * kPage, RW) == 0);
    b[3] = 52;
    CHECK(a[3] == 52);
    // A part of a view goes, the rest and the other views stay.
    unmap(b + 2 * W, 3);
    a[4] = 61, a[7 * W + 6] = 62;
    CHECK(b[4] == 61 && b[7 * W + 6] == 62);
    b[7 * W + 7] = 63;
    CHECK(a[7 * W + 7] == 63);
    // Something private in the middle of a view.
    if (map(-1, 1, 0, RW, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, const_cast<uint32_t*>(c + W))) {
        CHECK(c[W] == 0);
        c[W] = 1;
        CHECK(a[3 * W] == 23);
        a[2 * W + 1] = 64;
        CHECK(c[1] == 64);
    }
    // MADV_DONTNEED forgets nothing that is shared.
    CHECK(madvise(const_cast<uint32_t*>(a), kPage, MADV_DONTNEED) == 0);
    CHECK(a[3] == 52);
    unmap(a, 8);
    b[5] = 71;
    CHECK(r[5] == 71);
    // A new view after others are gone, and one that moved.
    Words d = map(fd, 1);
    if (d) {
        CHECK(d[5] == 71);
        void* moved = mremap(const_cast<uint32_t*>(d), kPage, 2 * kPage, MREMAP_MAYMOVE);
        CHECK(moved != MAP_FAILED);
        if (moved != MAP_FAILED) {
            d = static_cast<Words>(moved);
            d[6] = 72, b[W] = 73;
            CHECK(b[6] == 72 && d[W] == 73);
            void* second = mremap(const_cast<uint32_t*>(d), 0, kPage, MREMAP_MAYMOVE);  // no old size: once more
            CHECK(second != MAP_FAILED && second != moved);
            if (second != MAP_FAILED) {
                d[7] = 74;
                CHECK(static_cast<Words>(second)[7] == 74 && b[7] == 74);
                CHECK(munmap(second, kPage) == 0);
            }
            unmap(d, 2);
        }
    }
    unmap(b, 2), unmap(b + 5 * W, 3), unmap(r, 8), unmap(x, 8), unmap(c, 3);
}

// One mapping, and a descriptor beside it. `make` gives a new file of 8 pages
// each time.
template <class F>
void beside(F&& make) {
    uint32_t v = 0;
    int fd = make();
    Words a = map(fd, 8);
    if (a) {
        a[W + 3] = 1;
        CHECK(pread(fd, &v, 4, kPage + 12) == 4 && v == 1);
        a[W + 3] = 2;
        CHECK(pread(fd, &v, 4, kPage + 12) == 4 && v == 2);
        unmap(a, 8);
    }
    close(fd);
    // A private mapping, and sendfile in both directions.
    fd = make();
    a = map(fd, 8);
    if (a) {
        a[W] = 4;
        Words p = map(fd, 2, 0, RW, MAP_PRIVATE);
        CHECK(p && p[W] == 4);
        if (p) unmap(p, 2);
        unmap(a, 8);
    }
    const int other = make();
    a = map(fd, 8);
    Words b = map(other, 8);
    if (a && b) {
        a[3] = 5, b[3] = 6;
        off_t from = 0;
        CHECK(sendfile(other, fd, &from, kPage) == static_cast<ssize_t>(kPage) && from == static_cast<off_t>(kPage));
        CHECK(b[3] == 5);
        a[3] = 7;
        CHECK(lseek(fd, 0, SEEK_SET) == 0 && lseek(other, 0, SEEK_SET) == 0 && sendfile(other, fd, nullptr, kPage) == static_cast<ssize_t>(kPage));
        CHECK(b[3] == 7);
        unmap(a, 8), unmap(b, 8);
    }
    close(other), close(fd);
    // As LMDB and SQLite do it: read here, written there.
    fd = make();
    a = map(fd, 8, 0, PROT_READ);
    if (a) {
        CHECK(a[2 * W] == 0);
        v = 3;
        CHECK(pwrite(fd, &v, 4, 2 * kPage) == 4 && a[2 * W] == 3);
        unmap(a, 8);
    }
    close(fd);
}

// A second view through another descriptor.
void through(int fd, int other) {
    CHECK(other >= 0);
    if (other < 0) return;
    Words a = map(fd, 2), b = map(other, 2);
    if (a && b) {
        a[8] = 81;
        CHECK(b[8] == 81);
        b[8] = 82;
        CHECK(a[8] == 82);
        unmap(a, 2), unmap(b, 2);
    }
    close(other);
}

int send_descriptor(int fd) {
    int ends[2], got = -1;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0) return -1;
    char byte = 1, control[CMSG_SPACE(sizeof(int))] = {};
    iovec data{&byte, 1};
    msghdr m{};
    m.msg_iov = &data, m.msg_iovlen = 1, m.msg_control = control, m.msg_controllen = sizeof control;
    cmsghdr* c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    if (sendmsg(ends[0], &m, 0) == 1) {
        memset(control, 0, sizeof control);
        m.msg_controllen = sizeof control;
        if (recvmsg(ends[1], &m, 0) == 1 && (c = CMSG_FIRSTHDR(&m)) && c->cmsg_type == SCM_RIGHTS) memcpy(&got, CMSG_DATA(c), sizeof got);
    }
    close(ends[0]), close(ends[1]);
    return got;
}

// The size of the file changes under its views.
void sizes(int fd) {
    CHECK(ftruncate(fd, kPage) == 0);
    Words a = map(fd, 4), b = map(fd, 4);
    if (!a || !b) return;
    a[0] = 91;
    CHECK(b[0] == 91);
    CHECK(ftruncate(fd, 4 * kPage) == 0);
    a[3 * W] = 92, b[2 * W] = 93;
    CHECK(b[3 * W] == 92 && a[2 * W] == 93);
    CHECK(ftruncate(fd, 2 * kPage) == 0);
    struct stat st {};
    CHECK(fstat(fd, &st) == 0 && st.st_size == static_cast<off_t>(2 * kPage));
    a[1] = 94;
    CHECK(b[1] == 94 && b[0] == 91);
    CHECK(ftruncate(fd, 4 * kPage) == 0);
    CHECK(a[3 * W] == 0 && b[2 * W] == 0);
    b[3 * W] = 95;
    CHECK(a[3 * W] == 95);
    unmap(a, 4), unmap(b, 4);
}

long futex(Words word, int op, uint32_t value, const void* timeout_or_count = nullptr, Words other = nullptr, uint32_t last = 0) {
    return syscall(SYS_futex, word, op, value, timeout_or_count, other, last);
}

// A thread that sleeps on a futex until somebody wakes it, 3 s at most.
struct Sleeper {
    Words word;
    int op;
    std::atomic<int> tid{0}, result{-1000};
    pthread_t thread;
    Sleeper(Words word, int op) : word(word), op(op) {
        pthread_create(&thread, nullptr, [](void* self) -> void* {
            auto& s = *static_cast<Sleeper*>(self);
            timespec limit{3, 0};
            s.tid = static_cast<int>(syscall(SYS_gettid));
            const long r = futex(s.word, s.op, *s.word, &limit);
            s.result = r == 0 ? 0 : errno;
            return nullptr;
        }, this);
    }
    // Tries until it wakes somebody, or gives up after a second.
    template <class F>
    bool wake(F&& call) {
        for (int i = 0; i < 1000; ++i) {
            if (call() > 0) return true;
            usleep(1000);
        }
        return false;
    }
    int end() {
        pthread_join(thread, nullptr);
        return result;
    }
};

// Futexes without FUTEX_PRIVATE_FLAG go by the place in the file.
void futexes(int fd) {
    Words a = map(fd, 2), b = map(fd, 2), c = map(fd, 1, 1), n = map(-1, 1, 0, RW, MAP_PRIVATE | MAP_ANONYMOUS);
    if (!a || !b || !c || !n) return;
    const void* const one = reinterpret_cast<void*>(1);
    const Words word = a + W + 40, same = b + W + 40, also = c + 40;
    for (const Words from : {same, also, word}) {
        Sleeper s(word, FUTEX_WAIT);
        CHECK(s.wake([&] { return futex(from, FUTEX_WAKE, 1); }) && s.end() == 0);
    }
    {
        // Moved to another word, there woken through a third mapping.
        Sleeper s(word, FUTEX_WAIT);
        CHECK(s.wake([&] { return futex(same, FUTEX_CMP_REQUEUE, 0, one, b + 50, *same); }));
        CHECK(futex(word, FUTEX_WAKE, 1) == 0);
        CHECK(futex(a + 50, FUTEX_WAKE, 1) == 1 && s.end() == 0);
    }
    {
        Sleeper s(word, FUTEX_WAIT);
        a[60] = 0;
        CHECK(s.wake([&] { return futex(b + 60, FUTEX_WAKE_OP, 0, one, also, FUTEX_OP(FUTEX_OP_ADD, 0, FUTEX_OP_CMP_GE, 0)); }) && s.end() == 0);
    }
    {
        // Private ones go by the address, and so do those in private memory.
        Sleeper s(word, FUTEX_WAIT_PRIVATE), t(n + 40, FUTEX_WAIT);
        usleep(50000);
        CHECK(futex(same, FUTEX_WAKE, 1) == 0 && futex(same, FUTEX_WAKE_PRIVATE, 1) == 0 && futex(a + 40, FUTEX_WAKE, 1) == 0);
        CHECK(s.wake([&] { return futex(word, FUTEX_WAKE_PRIVATE, 1); }) && s.end() == 0);
        CHECK(t.wake([&] { return futex(n + 40, FUTEX_WAKE, 1); }) && t.end() == 0);
    }
    unmap(a, 2), unmap(b, 2), unmap(c, 1), unmap(n, 1);
}

// The same place in another file is another futex.
void futexes_of(int fd, int other) {
    Words a = map(fd, 1), b = map(other, 1);
    if (!a || !b) return;
    Sleeper s(a + 44, FUTEX_WAIT);
    usleep(50000);
    CHECK(futex(b + 44, FUTEX_WAKE, 1) == 0);
    CHECK(s.wake([&] { return futex(a + 44, FUTEX_WAKE, 1); }) && s.end() == 0);
    unmap(a, 1), unmap(b, 1);
}

// A ring buffer that is mapped twice in a row.
void ring(int fd) {
    char* p = static_cast<char*>(mmap(nullptr, 8 * kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(p != MAP_FAILED);
    if (!map(fd, 4, 0, RW, MAP_SHARED | MAP_FIXED, p) || !map(fd, 4, 0, RW, MAP_SHARED | MAP_FIXED, p + 4 * kPage)) return;
    strcpy(p + 4 * kPage - 3, "across the end");
    CHECK(strcmp(p, "oss the end") == 0);
    CHECK(munmap(p, 8 * kPage) == 0);
}

#ifdef __aarch64__
// Code written through one view and run through the other.
void code(int fd) {
    uint32_t* w = const_cast<uint32_t*>(map(fd, 2));
    uint32_t* x = const_cast<uint32_t*>(map(fd, 2, 0, RX));
    if (!w || !x) return;
    const auto put = [&](int at, uint32_t value, uint32_t* flushed) {  // mov w0, #value; ret
        w[at] = 0x52800000u | value << 5, w[at + 1] = 0xd65f03c0u;
        __builtin___clear_cache(reinterpret_cast<char*>(flushed + at), reinterpret_cast<char*>(flushed + at + 2));
    };
    const auto run = [&](int at) { return reinterpret_cast<uint32_t (*)()>(x + at)(); };
    for (uint32_t i = 1; i < 200; ++i) {
        const int at = static_cast<int>(i * 37 % 2000);
        put(at, i, x);
        CHECK(x[at] == w[at] && x[at + 1] == w[at + 1]);
        if (x[at + 1] != w[at + 1]) break;
        CHECK(run(at) == i);
        put(at, i + 1, x);
        CHECK(run(at) == i + 1);
        // Flushed at the writable address: enough where CTR_EL0 says that the
        // instruction cache goes by physical addresses, as it does here.
        put(at, i + 2, w);
        CHECK(run(at) == i + 2);
    }
    munmap(w, 2 * kPage), munmap(x, 2 * kPage);
}
extern "C" int ASharedMemory_create(const char* name, size_t size);
#endif

}  // namespace

extern "C" int axrb_shared_memory_test(int, char**) {
    const std::string path = std::string(access("/data/local/tmp", W_OK) == 0 ? "/data/local/tmp" : "/tmp") + "/shared-memory-test";
    const auto all = [&](int fd) {
        CHECK(fd >= 0);
        if (fd < 0) return;
        const std::string name = kind;
        kind = name + ": views", views(fd);
        kind = name + ": dup", through(fd, dup(fd));
        // The runtime does not pass descriptors through sockets (yet).
        if (const int sent = send_descriptor(fd); sent >= 0) kind = name + ": SCM_RIGHTS", through(fd, sent);
        kind = name + ": ring", ring(fd);
        kind = name + ": futex", futexes(fd);
        if (const int second = memfd("second"); second >= 0 && ftruncate(second, kPage) == 0) futexes_of(fd, second), close(second);
#ifdef __aarch64__
        kind = name + ": code", code(fd);
#endif
        kind = name;
    };
    kind = "memfd";
    int fd = memfd("test");
    CHECK(ftruncate(fd, 8 * kPage) == 0);
    all(fd);
    kind = "memfd: sizes", sizes(fd);
    close(fd);
    kind = "memfd: descriptor beside a mapping";
    beside([] {
        const int fd = memfd("other");
        CHECK(ftruncate(fd, 8 * kPage) == 0);
        return fd;
    });

    kind = "file";
    fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(ftruncate(fd, 8 * kPage) == 0);
    all(fd);
    kind = "file: opened again", through(fd, open(path.c_str(), O_RDWR));
    {
        // One who only reads, through a descriptor of its own.
        Words a = map(fd, 1);
        const int only = open(path.c_str(), O_RDONLY);
        Words b = map(only, 1, 0, PROT_READ);
        if (a && b) {
            CHECK(b[9] == a[9]);
            a[9] = a[9] + 1;
            CHECK(b[9] == a[9]);
            unmap(a, 1), unmap(b, 1);
        }
        close(only);
    }
    kind = "file: sizes", sizes(fd);
    kind = "file: removed";
    {
        Words a = map(fd, 1);
        CHECK(unlink(path.c_str()) == 0);
        CHECK(access(path.c_str(), F_OK) != 0);
        through(fd, dup(fd));
        Words b = map(fd, 1);
        if (a && b) {
            a[10] = 101;
            CHECK(b[10] == 101);
            unmap(a, 1), unmap(b, 1);
        }
    }
    close(fd);
    kind = "file: descriptor beside a mapping";
    beside([&] {
        const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(ftruncate(fd, 8 * kPage) == 0);
        unlink(path.c_str());
        return fd;
    });
    kind = "file: emptied by opening it";
    {
        fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(ftruncate(fd, 2 * kPage) == 0);
        Words a = map(fd, 2), b = map(fd, 2);
        if (a && b) {
            a[W] = 1;
            CHECK(b[W] == 1);
            const int again = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
            CHECK(again >= 0 && lseek(again, 0, SEEK_END) == 0);
            CHECK(ftruncate(again, 2 * kPage) == 0);
            CHECK(a[W] == 0);
            b[W] = 2;
            CHECK(a[W] == 2);
            close(again);
            unmap(a, 2), unmap(b, 2);
        }
        close(fd);
    }
    kind = "file: length";
    {
        // A mapping does not make the file longer.
        fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(ftruncate(fd, 100) == 0);
        Words a = map(fd, 1);
        if (a) {
            a[0] = 1;
            CHECK(msync(const_cast<uint32_t*>(a), kPage, MS_SYNC) == 0);
            unmap(a, 1);
        }
        struct stat st {};
        CHECK(fstat(fd, &st) == 0 && st.st_size == 100);
        close(fd);
    }
    kind = "file: replaced";
    {
        const std::string other = path + ".new";
        fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        const int next = open(other.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(ftruncate(fd, kPage) == 0 && ftruncate(next, kPage) == 0);
        Words a = map(fd, 1), b = map(next, 1);
        if (a && b) {
            a[0] = 111, b[0] = 112;
            CHECK(rename(other.c_str(), path.c_str()) == 0);
            CHECK(a[0] == 111 && b[0] == 112);
            uint32_t v = 0;
            const int again = open(path.c_str(), O_RDONLY);
            CHECK(read(again, &v, 4) == 4 && v == 112);
            close(again);
            unmap(a, 1), unmap(b, 1);
        }
        close(fd), close(next);
        unlink(path.c_str());
    }
    kind = "shared memory without a file";
    if (Words a = map(-1, 2, 0, RW, MAP_SHARED | MAP_ANONYMOUS)) {
        a[0] = 121;
        CHECK(madvise(const_cast<uint32_t*>(a), kPage, MADV_DONTNEED) == 0);
        CHECK(a[0] == 121);
        unmap(a, 2);
    }
#ifdef __aarch64__
    kind = "ASharedMemory";
    all(fd = ASharedMemory_create("test", 8 * kPage));
    close(fd);
#endif
    printf("shared memory test: %d of %d checks failed\n", failures, checks);
    printf("shared memory test: %d failures\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}
#ifdef STANDALONE
int main(int argc, char** argv) { return axrb_shared_memory_test(argc, argv); }
#endif
