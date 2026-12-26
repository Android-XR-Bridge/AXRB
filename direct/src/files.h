#pragma once

#include "kernel.h"
#include "linux.h"
#include "pipe_bytes.h"
#include "platform/host_fs.h"
#include "vfs.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace axrb {

// An open file description (Linux "struct file"): shared by dup'd descriptors.
class OpenFile : public std::enable_shared_from_this<OpenFile> {
public:
    virtual ~OpenFile() = default;
    // Linux flush is called for each descriptor close, even while a blocked
    // ioctl still holds the open file description alive.
    virtual void on_close() {}

    // Guest-visible operations; results are byte counts or -errno.
    virtual int64_t read(GuestThread& t, uint64_t buf, uint64_t len);
    virtual int64_t write(GuestThread& t, uint64_t buf, uint64_t len);
    virtual int64_t pread(GuestThread& t, uint64_t buf, uint64_t len, int64_t offset);
    virtual int64_t pwrite(GuestThread& t, uint64_t buf, uint64_t len, int64_t offset);
    // Gathering write: datagram sockets need the whole vector in one message;
    // by default the pieces are written one after another.
    virtual int64_t writev(GuestThread& t, const std::vector<linux_abi::kiovec>& vecs);
    // Scattering read, by default piece after piece as well.
    virtual int64_t readv(GuestThread& t, const std::vector<linux_abi::kiovec>& vecs);
    virtual int64_t lseek(int64_t offset, int whence);
    virtual int64_t stat(linux_abi::kstat& st);
    virtual int64_t ioctl(GuestThread& t, uint64_t request, uint64_t arg);
    virtual int64_t getdents64(uint64_t buf, uint64_t len);
    virtual int64_t truncate(int64_t length);
    virtual int64_t sync() { return 0; }
    virtual int64_t fallocate(int mode, int64_t offset, int64_t length);
    // Where who waits to write is woken, if wait_queue() is for reading alone.
    virtual WaitQueue* write_queue() { return nullptr; }
    // Readiness for poll/epoll (POLLIN, POLLOUT, ...).
    virtual uint32_t poll_mask() { return linux_abi::POLLIN_ | linux_abi::POLLOUT_; }
    // Where to register to be woken when readiness may change (null: never changes).
    virtual WaitQueue* wait_queue() { return nullptr; }
    // Adds the queues that are woken for `events`, for a file with several.
    virtual void wait_queues(uint32_t events, std::vector<WaitQueue>& out) {
        if (auto* q = wait_queue()) out.push_back(*q);
    }
    // Whether these queues, always the same ones, are woken for everything that
    // makes it ready: then an epoll with many entries need not ask it.
    virtual bool tells() const { return false; }
    // Changes when one of `events` becomes ready anew (see WaitQueue::edges):
    // more data counts, data that is still there does not.
    virtual uint64_t edges(uint32_t events) {
        auto* q = wait_queue();
        return q ? q->edges(events) : 0;
    }
    // Nanoseconds until it is readable by the clock alone, which wakes nobody
    // (a timer); at least 1. -1: never.
    virtual int64_t readable_in_ns() { return -1; }
    // The same for edges(events), which was `seen` at the last look.
    virtual int64_t edge_in_ns(uint32_t events, uint64_t seen) { return -1; }
    // Asks the host whether something became ready of which its signal has not
    // told yet, and wakes the queues if so. Not `thorough`: only for data, room
    // and connections, not for the end of a connection.
    virtual void look(bool thorough) {}

    // Host-level access for mmap.
    virtual int64_t pread_host(void* buf, uint64_t len, uint64_t offset);
    virtual int64_t pwrite_host(const void* buf, uint64_t len, uint64_t offset);
    // The host's file, when the content is exactly that.
    virtual os::File host_file() const { return os::kNoFile; }
    virtual bool mappable() const { return false; }
    // Objects that live in guest memory already (the property area): mmap
    // returns this address instead of making a copy.
    virtual uint64_t fixed_mapping() const { return 0; }
    // Device-managed mappings (e.g. Binder's receive arena).
    virtual bool has_device_mapping() const { return false; }
    virtual int64_t map_device(uint64_t length, uint32_t prot, uint32_t flags, uint64_t offset) {
        return -linux_abi::ENODEV_;
    }

    const std::string& guest_path() const { return path_; }
    void set_guest_path(std::string path) { path_ = std::move(path); }
    uint64_t inode() const { return inode_; }
    uint32_t status_flags = 0;  // O_APPEND, O_NONBLOCK, access mode
    bool nonblocking() const { return (status_flags & linux_abi::O_NONBLOCK_) != 0; }

protected:
    std::string path_;
    uint64_t inode_ = 0;
    void assign_inode(const std::string& key);
};

// O_APPEND as on Linux, for the HLE runtime, which calls this before the app
// runs: pwrite appends too, two that append at once do not overwrite each
// other, and sendfile refuses such a target. Without it (the ART-based mode)
// write asks for the size of the file and then writes there.
void use_linux_append();

// A host file (or directory) reached through a mount.
class HostFile : public OpenFile {
public:
    HostFile(os::File handle, std::wstring host_path, bool directory, bool read_only);
    ~HostFile() override;
    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t pread(GuestThread& t, uint64_t buf, uint64_t len, int64_t offset) override;
    int64_t pwrite(GuestThread& t, uint64_t buf, uint64_t len, int64_t offset) override;
    int64_t lseek(int64_t offset, int whence) override;
    int64_t stat(linux_abi::kstat& st) override;
    int64_t getdents64(uint64_t buf, uint64_t len) override;
    int64_t truncate(int64_t length) override;
    int64_t sync() override;
    int64_t fallocate(int mode, int64_t offset, int64_t length) override;
    int64_t pread_host(void* buf, uint64_t len, uint64_t offset) override;
    int64_t pwrite_host(const void* buf, uint64_t len, uint64_t offset) override;
    bool mappable() const override { return !directory_; }
    os::File host_file() const override { return directory_ ? os::kNoFile : handle_; }
    os::File handle() const { return handle_; }
    const std::wstring& host_path() const { return host_path_; }
    bool read_only() const { return read_only_; }
    int64_t position() const { return position_; }
    // For inotify (file_watch.h): that it is open, read and closed is told from now on.
    void report_use() { reports_use_ = true; }
    void report(uint32_t event);

private:
    void load_directory();
    os::File handle_;
    std::wstring host_path_;
    bool directory_;
    bool read_only_;
    std::mutex lock_;
    int64_t position_ = 0;
    // Whether this write appends as on Linux (use_linux_append).
    bool linux_append() const;
    // Directory listing state.
    struct Entry {
        std::string name;
        uint8_t type;
        uint64_t inode;
    };
    std::vector<Entry> entries_;
    bool listed_ = false;
    bool reports_use_ = false;
    std::atomic<uint64_t> unwatched_{0};  // watch::generation() when nobody watched it
};

// Read-only content generated at open time (/proc, /sys, synthetic dirs).
class MemoryFile : public OpenFile {
public:
    MemoryFile(std::string content, bool directory = false, std::vector<std::pair<std::string, uint8_t>> children = {});
    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t pread(GuestThread& t, uint64_t buf, uint64_t len, int64_t offset) override;
    int64_t lseek(int64_t offset, int whence) override;
    int64_t stat(linux_abi::kstat& st) override;
    int64_t getdents64(uint64_t buf, uint64_t len) override;
    int64_t pread_host(void* buf, uint64_t len, uint64_t offset) override;
    bool mappable() const override { return !directory_; }

private:
    std::mutex lock_;
    std::string content_;
    bool directory_;
    std::vector<std::pair<std::string, uint8_t>> children_;
    int64_t position_ = 0;
};

// /dev/null, /dev/zero, /dev/urandom, /dev/random, /dev/tty...
class DeviceFile : public OpenFile {
public:
    explicit DeviceFile(std::string kind) : kind_(std::move(kind)) {}
    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t pread(GuestThread& t, uint64_t buf, uint64_t len, int64_t) override { return read(t, buf, len); }
    int64_t stat(linux_abi::kstat& st) override;
    int64_t lseek(int64_t, int) override { return 0; }
    int64_t ioctl(GuestThread& t, uint64_t request, uint64_t arg) override;
    int64_t pread_host(void* buf, uint64_t len, uint64_t) override;
    bool mappable() const override { return kind_ == "zero"; }

private:
    std::string kind_;
};

// stdout/stderr: lines go to the log.
class ConsoleFile : public OpenFile {
public:
    explicit ConsoleFile(int which) : which_(which) {}
    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t stat(linux_abi::kstat& st) override;
    int64_t ioctl(GuestThread& t, uint64_t request, uint64_t arg) override;

private:
    int which_;
};

// Linux's shutdown(2), for the HLE runtime, which calls this before it makes a
// socket: the threads that wait on the socket wake, and what they and later
// calls get is what Linux gives; the timeouts of local sockets count, too.
// Without it (the ART-based mode) shutdown is the host's and wakes nobody.
void use_linux_shutdown();
bool linux_shutdown();

using OpenFiles = std::vector<std::shared_ptr<OpenFile>>;

// Pipes made from now on keep their bytes in a block (pipe_bytes.h). The HLE
// runtime turns this on, unless AXRB_DIRECT_PIPE_BLOCKS is 0.
void use_pipe_blocks(bool on);
bool pipe_blocks();

// Byte pipe shared by a read end and a write end (also socketpair halves).
struct PipeBuffer {
    std::mutex lock;
    PipeBytes bytes{pipe_blocks()};
    bool writer_closed = false;
    bool reader_closed = false;
    // The end itself is still open, but was shut down (use_linux_shutdown).
    bool writer_shut = false;
    bool reader_shut = false;
    size_t capacity = 65536;
    // SOCK_DGRAM and SOCK_SEQPACKET (linux_sockets.h) keep the messages apart:
    // `messages` has the lengths of those in `bytes`.
    int type = linux_abi::SOCK_STREAM_;
    std::deque<size_t> messages;
    bool reader_gone = false;  // closed, not only shut down
    // Open files on their way (SCM_RIGHTS, linux_sockets.h) and the place of
    // their message in all that was ever sent: bytes of a stream, or messages.
    struct Passed {
        uint64_t begin, end;
        OpenFiles files;
    };
    std::deque<Passed> passed;
    uint64_t taken = 0;                        // how much was read so far
    static inline std::atomic<size_t> on_way;  // files in all buffers
    void pass(size_t n, OpenFiles& files);     // with the next `n` that are written, unless no reader is left
    // How much of the next `n` bytes one read gets: it ends where a message with files does.
    size_t reach(size_t n) const { return passed.empty() ? n : static_cast<size_t>(std::min<uint64_t>(n, passed.front().end - taken)); }
    // The reader gets the next `n`: the files that came with them.
    // The caller closes them without holding `lock`: they may be this socket's.
    OpenFiles take(size_t n, bool peek = false);
    bool empty() const { return type == linux_abi::SOCK_STREAM_ ? bytes.empty() : messages.empty(); }
    bool fits(size_t message) const { return bytes.size() + message <= capacity && messages.size() < 2400; }  // (as Android's init.rc sets it)
    WaitQueue waiters;
};

class PipeFile : public OpenFile {
public:
    PipeFile(std::shared_ptr<PipeBuffer> in, std::shared_ptr<PipeBuffer> out, bool socket);
    ~PipeFile() override;
    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t writev(GuestThread& t, const std::vector<linux_abi::kiovec>& vecs) override;
    int64_t readv(GuestThread& t, const std::vector<linux_abi::kiovec>& vecs) override;
    int64_t stat(linux_abi::kstat& st) override;
    int64_t ioctl(GuestThread& t, uint64_t request, uint64_t arg) override;
    uint32_t poll_mask() override;
    WaitQueue* write_queue() override { return in_ && out_ ? &out_->waiters : nullptr; }
    WaitQueue* wait_queue() override;
    void wait_queues(uint32_t events, std::vector<WaitQueue>& out) override;
    bool tells() const override { return true; }
    uint64_t edges(uint32_t events) override;
    void shutdown(int how);
    size_t room();  // bytes that a write takes without waiting
    bool is_socket() const { return socket_; }
    // sendmsg() on a socket, with MSG_NOSIGNAL and MSG_DONTWAIT; `files` are sent along.
    int64_t send(GuestThread& t, const std::vector<linux_abi::kiovec>& vecs, int flags, OpenFiles files = {});
    // recvmsg(), with MSG_PEEK, MSG_DONTWAIT and MSG_TRUNC (also in `out_flags`).
    // Without `files`, those that came along are closed.
    int64_t receive(GuestThread& t, const std::vector<linux_abi::kiovec>& vecs, int flags, int& out_flags, OpenFiles* files = nullptr);
    int type() const { return in_ ? in_->type : out_->type; }
    int64_t rcvtimeo_ns_ = 0;
    int64_t sndtimeo_ns_ = 0;

private:
    int64_t put(GuestThread& t, uint64_t buf, uint64_t len, int flags);
    int64_t put(GuestThread& t, const std::vector<uint8_t>& data, int flags, OpenFiles& files);
    int64_t send_message(GuestThread& t, const std::vector<linux_abi::kiovec>& vecs, int flags, OpenFiles& files);
    uint32_t socket_mask();
    std::shared_ptr<PipeBuffer> in_;   // what we read
    std::shared_ptr<PipeBuffer> out_;  // what we write
    bool socket_;
    // A combined queue: waiters on either direction.
    WaitQueue queue_;
};

class EventFile : public OpenFile {
public:
    EventFile(uint64_t initial, bool semaphore) : counter_(initial), semaphore_(semaphore) {}
    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t write(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t stat(linux_abi::kstat& st) override;
    uint32_t poll_mask() override;
    WaitQueue* wait_queue() override { return &waiters_; }
    bool tells() const override { return true; }

private:
    std::mutex lock_;
    uint64_t counter_;
    bool semaphore_;
    WaitQueue waiters_;
};

class TimerFile : public OpenFile {
public:
    explicit TimerFile(int clock) : clock_(clock) {}
    int64_t read(GuestThread& t, uint64_t buf, uint64_t len) override;
    int64_t stat(linux_abi::kstat& st) override;
    uint32_t poll_mask() override;
    WaitQueue* wait_queue() override { return &waiters_; }
    uint64_t edges(uint32_t events) override;
    int64_t readable_in_ns() override;
    int64_t edge_in_ns(uint32_t events, uint64_t seen) override;
    int64_t settime(int flags, const linux_abi::kitimerspec& value, linux_abi::kitimerspec* old);
    int64_t gettime(linux_abi::kitimerspec& out);

private:
    uint64_t expirations_locked();
    uint64_t edges_locked();
    std::mutex lock_;
    int clock_;
    uint64_t edges_ = 0;
    bool told_ = false;        // edges_ counts that it expired since it was set or read
    int64_t next_ns_ = 0;      // absolute monotonic ns of the next expiry (0 = disarmed)
    int64_t interval_ns_ = 0;
    WaitQueue waiters_;
};

// A thread in wait() keeps the files open that it waits for, except after
// use_linux_epoll().
class EpollFile : public OpenFile {
public:
    struct Interest {
        std::weak_ptr<OpenFile> file;
        uint32_t events;
        uint64_t data;
        bool disabled = false;  // EPOLLONESHOT fired
        // For LinuxEpollFile and EPOLLET: due if the file is ready, whatever
        // happened before (after EPOLL_CTL_ADD and _MOD); otherwise only if
        // its edges() are not `seen` any more.
        bool armed = true;
        uint64_t seen = 0;
        uint64_t counted = 0;  // the file's edges() that this epoll's own edges() counted
        std::vector<WaitQueue> heard;  // the queues where LinuxEpollFile's list listens for it
    };
    virtual int64_t ctl(int op, int fd, const linux_abi::kepoll_event* event);
    virtual int64_t wait(GuestThread& t, uint64_t events, int max, int64_t deadline_ticks);
    int64_t stat(linux_abi::kstat& st) override;
    uint32_t poll_mask() override;
    int64_t readable_in_ns() override;

protected:
    std::mutex lock_;
    std::map<int, Interest> interests_;
    uint64_t changes_ = 0;  // of the interests, so that a wait sees new ones
    WaitQueue waiters_;     // in wait(), for a change of the interests
};

// What epoll_create1 makes after use_linux_epoll(): EPOLLET reports an entry
// once for each edge, and a waiting thread does not keep the files open. That
// is for an epoll with an entry that asks for it or is an epoll itself, or with
// many entries; any other one waits as EpollFile does.
class LinuxEpollFile final : public EpollFile {
public:
    ~LinuxEpollFile() override;
    int64_t ctl(int op, int fd, const linux_abi::kepoll_event* event) override;
    int64_t wait(GuestThread& t, uint64_t events, int max, int64_t deadline_ticks) override;
    uint32_t poll_mask() override;
    int64_t readable_in_ns() override;
    void wait_queues(uint32_t events, std::vector<WaitQueue>& out) override;
    uint64_t edges(uint32_t events) override;
    int64_t edge_in_ns(uint32_t events, uint64_t seen) override;
    void look(bool thorough) override;

private:
    void look_locked(bool thorough);
    void count(Interest& interest, OpenFile& file);
    // An epoll with many entries has a list as Linux has: their queues put them
    // on it, and a wait asks only who is there. A look(true) puts all on it.
    struct List final : WaitQueue::Listener {
        explicit List(WaitQueue queue) : waiters(std::move(queue)) {}
        void changed(int fd) override {
            add({&fd, 1});
            waiters.wake_all(0);
        }
        void add(std::span<const int> more) {
            std::lock_guard<std::mutex> held(lock);
            for (int fd : more)
                if (known.insert(fd).second) fds.push_back(fd);
        }
        bool has(int fd) {
            std::lock_guard<std::mutex> held(lock);
            return known.count(fd) != 0;
        }
        std::vector<int> take() {
            std::lock_guard<std::mutex> held(lock);
            known.clear();
            return std::exchange(fds, {});
        }
        std::mutex lock;
        std::vector<int> fds;           // in the order in which they have their turn
        std::unordered_set<int> known;  // the same
        WaitQueue waiters;              // the epoll's
    };
    void listen(int fd, Interest& interest);
    void unlisten(int fd, Interest& interest);
    std::shared_ptr<List> list_;
    std::set<int> asked_;  // the entries that every wait puts there: those that do not tell()
    int strays_ = 0;       // how often a look(true) found one that was not there, since the last that was

    std::atomic<bool> edge_{false}, once_{false};  // had an entry for wait(), or one with EPOLLONESHOT
    uint64_t edges_ = 0;  // of the interests, see edges()
    int first_ = 0;       // where wait() begins without a list_: the entry there was no room for
    // The next look(true) of a wait(), in monotonic_ns(), the time to the one
    // after it, and the least one.
    int64_t look_ns_ = 0, pause_ns_ = 0, least_pause_ns_ = 100'000'000;
    std::atomic<bool> quick_{false};  // the last wait() took some microseconds only
};

// The process's descriptor table.
class FdTable {
public:
    int install(std::shared_ptr<OpenFile> file, bool cloexec, int minimum = 0);
    int install_at(int fd, std::shared_ptr<OpenFile> file, bool cloexec);
    std::shared_ptr<OpenFile> get(int fd);
    int close(int fd);
    bool cloexec(int fd);
    void set_cloexec(int fd, bool value);
    std::vector<int> list();

private:
    std::mutex lock_;
    std::vector<std::shared_ptr<OpenFile>> files_;
    std::vector<bool> cloexec_;
};

FdTable& fds();

// sendfile as on Linux, for the HLE runtime, which calls this before the app
// runs: into anything that can be written to, and the source moves on by what
// was sent. Without it (the ART-based mode) only files can be written to.
void use_linux_sendfile();

// Device nodes with a host implementation beyond DeviceFile's.
void register_device(const std::string& name, std::function<std::shared_ptr<OpenFile>()> make);
std::shared_ptr<OpenFile> make_device(const std::string& name);

// Opens a guest path (absolute) the way openat would.
int64_t open_path(GuestThread& t, const std::string& path, uint32_t flags, uint32_t mode, std::shared_ptr<OpenFile>& out);
// Resolves a path argument relative to a directory descriptor.
int64_t path_at(int dirfd, uint64_t path_addr, std::string& out, bool allow_empty = false);
int64_t stat_path(const std::string& path, bool follow, linux_abi::kstat& st);
uint64_t inode_for(const std::string& key);

}  // namespace axrb
