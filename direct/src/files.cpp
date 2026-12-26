#include "files.h"

#include "cpu.h"
#include "file_watch.h"
#include "log.h"
#include "memory.h"
#include "platform/host_fs.h"
#include "platform/os.h"
#include "sigmask_wait.h"
#include "linux_sockets.h"
#include "time_math.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <set>

namespace axrb {
using namespace linux_abi;

// ---------------------------------------------------------------------------
// Helpers

uint64_t inode_for(const std::string& key) {
    // FNV-1a: stable across opens, distinct enough for directory listings.
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : key) h = (h ^ c) * 1099511628211ull;
    return (h & 0x7fffffffffffull) | 1;
}

void OpenFile::assign_inode(const std::string& key) { inode_ = inode_for(key); }

static void fill_stat(kstat& st, const os::FileInfo& info, const std::string& key) {
    std::memset(&st, 0, sizeof st);
    st.st_dev = 0xfd01;
    st.st_ino = inode_for(key);
    st.st_mode = info.directory ? (S_IFDIR_ | 0771) : (S_IFREG_ | 0660);
    st.st_nlink = info.links;
    st.st_uid = process().uid;
    st.st_gid = process().gid;
    st.st_size = info.directory ? 4096 : static_cast<int64_t>(info.size);
    st.st_blksize = 4096;
    st.st_blocks = (st.st_size + 511) / 512;
    const int64_t m = info.modified_ns, a = info.accessed_ns, c = std::max(info.modified_ns, info.created_ns);
    st.st_mtime_sec = m / 1000000000;
    st.st_mtime_nsec = static_cast<uint64_t>(m % 1000000000);
    st.st_atime_sec = a / 1000000000;
    st.st_atime_nsec = static_cast<uint64_t>(a % 1000000000);
    st.st_ctime_sec = c / 1000000000;
    st.st_ctime_nsec = static_cast<uint64_t>(c % 1000000000);
}

static void fill_simple_stat(kstat& st, uint32_t mode, int64_t size, uint64_t ino) {
    std::memset(&st, 0, sizeof st);
    st.st_dev = 0x3;
    st.st_ino = ino;
    st.st_mode = mode;
    st.st_nlink = (mode & S_IFMT_) == S_IFDIR_ ? 2 : 1;
    st.st_uid = (mode & S_IFMT_) == S_IFCHR_ ? 0 : process().uid;
    st.st_gid = (mode & S_IFMT_) == S_IFCHR_ ? 0 : process().gid;
    st.st_size = size;
    st.st_blksize = 4096;
    st.st_blocks = (size + 511) / 512;
    int64_t now = realtime_ns();
    st.st_mtime_sec = st.st_atime_sec = st.st_ctime_sec = now / 1000000000;
}

static bool guest_buffer_ready(uint64_t buf, uint64_t len, bool write) {
    if (!len) return true;
    if (!address_space().populate(buf, len)) return false;
    return address_space().check(buf, len, write ? PROT_WRITE_ : PROT_READ_) ||
           !address_space().overlaps_guest(buf, len);
}

// ---------------------------------------------------------------------------
// OpenFile defaults

int64_t OpenFile::read(GuestThread&, uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::write(GuestThread&, uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::pread(GuestThread&, uint64_t, uint64_t, int64_t) { return -ESPIPE_; }
int64_t OpenFile::pwrite(GuestThread&, uint64_t, uint64_t, int64_t) { return -ESPIPE_; }
int64_t OpenFile::lseek(int64_t, int) { return -ESPIPE_; }
int64_t OpenFile::stat(kstat& st) {
    fill_simple_stat(st, S_IFREG_ | 0600, 0, inode_);
    return 0;
}
int64_t OpenFile::ioctl(GuestThread&, uint64_t, uint64_t) { return -ENOTTY_; }
int64_t OpenFile::getdents64(uint64_t, uint64_t) { return -ENOTDIR_; }
int64_t OpenFile::truncate(int64_t) { return -EINVAL_; }
int64_t OpenFile::fallocate(int, int64_t, int64_t) { return -EOPNOTSUPP_; }
int64_t OpenFile::pread_host(void*, uint64_t, uint64_t) { return -ENODEV_; }
int64_t OpenFile::pwrite_host(const void*, uint64_t, uint64_t) { return -ENODEV_; }

// ---------------------------------------------------------------------------
// HostFile

HostFile::HostFile(os::File handle, std::wstring host_path, bool directory, bool read_only)
    : handle_(handle), host_path_(std::move(host_path)), directory_(directory), read_only_(read_only) {}

HostFile::~HostFile() {
    if (handle_ == os::kNoFile) return;
    const bool writes = (status_flags & O_ACCMODE_) != O_RDONLY_;
    if (!writes || !watch::generation()) {
        os::file_close(handle_);
        if (reports_use_) report(IN_CLOSE_NOWRITE_);
        return;
    }
    watch::Change change(host_path_);
    os::file_close(handle_);
    if (reports_use_) change.add(IN_CLOSE_WRITE_, false);
}

void HostFile::report(uint32_t event) {
    const uint64_t now = watch::generation();
    if (!now || now == unwatched_.load(std::memory_order_relaxed)) return;
    if (!watch::tell(host_path_, directory_, event)) unwatched_.store(now, std::memory_order_relaxed);
}

int64_t HostFile::pread_host(void* buf, uint64_t len, uint64_t offset) {
    if (directory_) return -EISDIR_;
    return os::file_read(handle_, buf, len, offset);
}

int64_t HostFile::pwrite_host(const void* buf, uint64_t len, uint64_t offset) {
    if (directory_) return -EISDIR_;
    if (read_only_) return -EBADF_;
    return os::file_write(handle_, buf, len, offset);
}

int64_t HostFile::read(GuestThread& t, uint64_t buf, uint64_t len) {
    std::lock_guard<std::mutex> held(lock_);
    int64_t got = pread(t, buf, len, position_);
    if (got > 0) position_ += got;
    return got;
}

static bool g_linux_append = false;
void use_linux_append() { g_linux_append = true; }
bool HostFile::linux_append() const { return g_linux_append && (status_flags & O_APPEND_); }

int64_t HostFile::write(GuestThread& t, uint64_t buf, uint64_t len) {
    std::lock_guard<std::mutex> held(lock_);
    const bool appends = linux_append();
    if ((status_flags & O_APPEND_) && !appends) position_ = os::file_size(handle_);
    int64_t wrote = pwrite(t, buf, len, position_);
    if (wrote > 0) position_ = appends ? os::file_size(handle_) : position_ + wrote;
    return wrote;
}

int64_t HostFile::pread(GuestThread&, uint64_t buf, uint64_t len, int64_t offset) {
    if (directory_) return -EISDIR_;
    if ((status_flags & O_ACCMODE_) == O_WRONLY_) return -EBADF_;
    if (offset < 0) return -EINVAL_;
    if (!guest_buffer_ready(buf, len, true)) return -EFAULT_;
    const int64_t got = pread_host(reinterpret_cast<void*>(buf), len, static_cast<uint64_t>(offset));
    if (got > 0) report(IN_ACCESS_);
    return got;
}

int64_t HostFile::pwrite(GuestThread&, uint64_t buf, uint64_t len, int64_t offset) {
    if (directory_) return -EISDIR_;
    if ((status_flags & O_ACCMODE_) == O_RDONLY_) return -EBADF_;
    if (offset < 0) return -EINVAL_;
    if (linux_append()) offset = static_cast<int64_t>(os::kFileEnd);  // wherever the caller wants it, as on Linux
    if (!guest_buffer_ready(buf, len, false)) return -EFAULT_;
    const int64_t wrote = pwrite_host(reinterpret_cast<const void*>(buf), len, static_cast<uint64_t>(offset));
    if (wrote > 0) report(IN_MODIFY_);
    return wrote;
}

int64_t HostFile::lseek(int64_t offset, int whence) {
    std::lock_guard<std::mutex> held(lock_);
    int64_t base;
    switch (whence) {
        case 0: base = 0; break;
        case 1: base = position_; break;
        case 2: {
            if (directory_) {
                base = 0;
                break;
            }
            base = os::file_size(handle_);
            break;
        }
        case 3:   // SEEK_DATA
        case 4: { // SEEK_HOLE: no sparse files, data everywhere
            const int64_t size = os::file_size(handle_);
            if (offset >= size) return -ENXIO_;
            position_ = whence == 3 ? offset : size;
            return position_;
        }
        default: return -EINVAL_;
    }
    if (base + offset < 0) return -EINVAL_;
    position_ = base + offset;
    if (directory_ && position_ == 0) listed_ = false;
    return position_;
}

int64_t HostFile::stat(kstat& st) {
    os::FileInfo info;
    if (int64_t e = os::file_info(handle_, info)) return e;
    fill_stat(st, info, path_);
    if (read_only_) {
        st.st_uid = st.st_gid = 0;
        st.st_mode = directory_ ? (S_IFDIR_ | 0755) : (S_IFREG_ | 0644);
    }
    return 0;
}

void HostFile::load_directory() {
    entries_.clear();
    entries_.push_back({".", DT_DIR_, inode_for(path_)});
    entries_.push_back({"..", DT_DIR_, inode_for(Vfs::normalize(path_, ".."))});
    std::set<std::string> seen;
    os::list_directory(host_path_, [&](const std::wstring& host_name, bool directory) {
        std::string name = unescape_component(host_name);
        entries_.push_back({name, static_cast<uint8_t>(directory ? DT_DIR_ : DT_REG_), inode_for(path_ + "/" + name)});
        seen.insert(std::move(name));
    });
    for (auto& [name, type] : vfs().virtual_children(path_))
        if (!seen.count(name)) entries_.push_back({name, type, inode_for(path_ + "/" + name)});
    listed_ = true;
}

static int64_t emit_dirents(uint64_t buf, uint64_t len, int64_t& position,
                            const std::function<bool(size_t, std::string&, uint8_t&, uint64_t&)>& entry_at) {
    uint64_t used = 0;
    std::vector<uint8_t> out;
    for (;;) {
        std::string name;
        uint8_t type;
        uint64_t ino;
        if (!entry_at(static_cast<size_t>(position), name, type, ino)) break;
        size_t reclen = (19 + name.size() + 1 + 7) & ~size_t(7);
        if (used + reclen > len) {
            if (!used) return -EINVAL_;
            break;
        }
        size_t at = out.size();
        out.resize(at + reclen, 0);
        int64_t next = position + 1;
        uint16_t rl = static_cast<uint16_t>(reclen);
        std::memcpy(&out[at], &ino, 8);
        std::memcpy(&out[at + 8], &next, 8);
        std::memcpy(&out[at + 16], &rl, 2);
        out[at + 18] = type;
        std::memcpy(&out[at + 19], name.data(), name.size());
        used += reclen;
        ++position;
    }
    if (used && !guest_write(buf, out.data(), used)) return -EFAULT_;
    return static_cast<int64_t>(used);
}

int64_t HostFile::getdents64(uint64_t buf, uint64_t len) {
    if (!directory_) return -ENOTDIR_;
    std::lock_guard<std::mutex> held(lock_);
    if (!listed_ || position_ == 0) load_directory();
    report(IN_ACCESS_);
    return emit_dirents(buf, len, position_, [&](size_t i, std::string& name, uint8_t& type, uint64_t& ino) {
        if (i >= entries_.size()) return false;
        name = entries_[i].name;
        type = entries_[i].type;
        ino = entries_[i].inode;
        return true;
    });
}

int64_t HostFile::truncate(int64_t length) {
    if (directory_) return -EISDIR_;
    if (read_only_) return -EROFS_;
    watch::Change change(host_path_);
    os::FileId id;
    const int64_t e = address_space().has_file_views() && os::file_id(handle_, id)
                          ? address_space().resize_file(handle_, id, static_cast<uint64_t>(length))
                          : os::file_resize(handle_, static_cast<uint64_t>(length));
    if (!e) change.add(IN_MODIFY_, false);
    return e;
}

int64_t HostFile::sync() {
    if (directory_ || read_only_) return 0;
    watch::Change change(host_path_);
    os::file_sync(handle_);
    return 0;
}

int64_t HostFile::fallocate(int mode, int64_t offset, int64_t length) {
    if (mode != 0 && mode != 1) return -EOPNOTSUPP_;  // only plain and KEEP_SIZE
    if (read_only_) return -EBADF_;
    if (mode == 0 && offset + length > os::file_size(handle_)) return truncate(offset + length);
    report(IN_MODIFY_);
    return 0;
}

// ---------------------------------------------------------------------------
// MemoryFile

MemoryFile::MemoryFile(std::string content, bool directory, std::vector<std::pair<std::string, uint8_t>> children)
    : content_(std::move(content)), directory_(directory), children_(std::move(children)) {}

int64_t MemoryFile::pread_host(void* buf, uint64_t len, uint64_t offset) {
    if (offset >= content_.size()) return 0;
    uint64_t n = std::min<uint64_t>(len, content_.size() - offset);
    std::memcpy(buf, content_.data() + offset, n);
    return static_cast<int64_t>(n);
}

int64_t MemoryFile::pread(GuestThread&, uint64_t buf, uint64_t len, int64_t offset) {
    if (directory_) return -EISDIR_;
    if (offset < 0) return -EINVAL_;
    if (static_cast<uint64_t>(offset) >= content_.size()) return 0;
    uint64_t n = std::min<uint64_t>(len, content_.size() - offset);
    if (!guest_write(buf, content_.data() + offset, n)) return -EFAULT_;
    return static_cast<int64_t>(n);
}

int64_t MemoryFile::read(GuestThread& t, uint64_t buf, uint64_t len) {
    std::lock_guard<std::mutex> held(lock_);
    int64_t got = pread(t, buf, len, position_);
    if (got > 0) position_ += got;
    return got;
}

int64_t MemoryFile::write(GuestThread&, uint64_t, uint64_t len) {
    // /proc/self/... writes (oom_score_adj, timerslack_ns) are accepted and ignored.
    return static_cast<int64_t>(len);
}

int64_t MemoryFile::lseek(int64_t offset, int whence) {
    std::lock_guard<std::mutex> held(lock_);
    int64_t base = whence == 0 ? 0 : whence == 1 ? position_ : whence == 2 ? static_cast<int64_t>(content_.size()) : -1;
    if (base < 0 || base + offset < 0) return -EINVAL_;
    position_ = base + offset;
    return position_;
}

int64_t MemoryFile::stat(kstat& st) {
    if (directory_) fill_simple_stat(st, S_IFDIR_ | 0555, 0, inode_);
    else fill_simple_stat(st, S_IFREG_ | 0444, path_.rfind("/proc/", 0) == 0 ? 0 : static_cast<int64_t>(content_.size()), inode_);
    return 0;
}

int64_t MemoryFile::getdents64(uint64_t buf, uint64_t len) {
    if (!directory_) return -ENOTDIR_;
    std::lock_guard<std::mutex> held(lock_);
    return emit_dirents(buf, len, position_, [&](size_t i, std::string& name, uint8_t& type, uint64_t& ino) {
        if (i == 0) {
            name = ".";
            type = DT_DIR_;
        } else if (i == 1) {
            name = "..";
            type = DT_DIR_;
        } else if (i - 2 < children_.size()) {
            name = children_[i - 2].first;
            type = children_[i - 2].second;
        } else {
            return false;
        }
        ino = inode_for(path_ + "/" + name);
        return true;
    });
}

// ---------------------------------------------------------------------------
// Devices and the console

int64_t DeviceFile::pread_host(void* buf, uint64_t len, uint64_t) {
    std::memset(buf, 0, len);
    return static_cast<int64_t>(len);
}

int64_t DeviceFile::read(GuestThread&, uint64_t buf, uint64_t len) {
    if (kind_ == "null") return 0;
    if (!guest_buffer_ready(buf, len, true)) return -EFAULT_;
    if (kind_ == "zero") {
        std::vector<uint8_t> zeros(static_cast<size_t>(std::min<uint64_t>(len, 1 << 20)));
        uint64_t done = 0;
        while (done < len) {
            uint64_t n = std::min<uint64_t>(zeros.size(), len - done);
            if (!guest_write(buf + done, zeros.data(), n)) return -EFAULT_;
            done += n;
        }
        return static_cast<int64_t>(len);
    }
    if (kind_ == "urandom" || kind_ == "random") {
        std::vector<uint8_t> bytes(static_cast<size_t>(std::min<uint64_t>(len, 1 << 20)));
        os::random_bytes(bytes.data(), bytes.size());
        if (!guest_write(buf, bytes.data(), bytes.size())) return -EFAULT_;
        return static_cast<int64_t>(bytes.size());
    }
    return 0;
}

int64_t DeviceFile::write(GuestThread&, uint64_t, uint64_t len) { return static_cast<int64_t>(len); }

int64_t DeviceFile::stat(kstat& st) {
    uint64_t rdev = kind_ == "null" ? 0x103 : kind_ == "zero" ? 0x105 : kind_ == "random" ? 0x108 : 0x109;
    fill_simple_stat(st, S_IFCHR_ | 0666, 0, inode_);
    st.st_rdev = rdev;
    return 0;
}

int64_t DeviceFile::ioctl(GuestThread&, uint64_t request, uint64_t) {
    if (request == FIONBIO_ || request == FIOCLEX_ || request == FIONCLEX_) return 0;
    return -ENOTTY_;
}

int64_t ConsoleFile::read(GuestThread&, uint64_t, uint64_t) { return 0; }

int64_t ConsoleFile::write(GuestThread&, uint64_t buf, uint64_t len) {
    std::string text(static_cast<size_t>(std::min<uint64_t>(len, 1 << 20)), '\0');
    if (!guest_read(buf, text.data(), text.size())) return -EFAULT_;
    log_raw(text.data(), text.size());
    return static_cast<int64_t>(len);
}

int64_t ConsoleFile::stat(kstat& st) {
    fill_simple_stat(st, S_IFIFO_ | 0600, 0, 0x100 + which_);
    return 0;
}

int64_t ConsoleFile::ioctl(GuestThread&, uint64_t, uint64_t) { return -ENOTTY_; }

// ---------------------------------------------------------------------------
// Pipes

static bool g_linux_shutdown = false;
void use_linux_shutdown() { g_linux_shutdown = true; }
bool linux_shutdown() { return g_linux_shutdown; }

namespace {
bool g_pipe_blocks = false;
}
void use_pipe_blocks(bool on) { g_pipe_blocks = on; }
bool pipe_blocks() { return g_pipe_blocks; }

PipeFile::PipeFile(std::shared_ptr<PipeBuffer> in, std::shared_ptr<PipeBuffer> out, bool socket)
    : in_(std::move(in)), out_(std::move(out)), socket_(socket) {}

void PipeBuffer::pass(size_t n, OpenFiles& files) {
    if (files.empty() || reader_gone) return;
    const uint64_t begin = taken + (type == SOCK_STREAM_ ? bytes.size() : messages.size());
    on_way += files.size();
    passed.push_back({begin, begin + n, std::move(files)});
    files.clear();
}

OpenFiles PipeBuffer::take(size_t n, bool peek) {
    // (In a stream MSG_PEEK shows them on Linux before the reader has come to them.)
    if (peek) return !passed.empty() && (passed.front().begin == taken || type == SOCK_STREAM_) ? passed.front().files : OpenFiles();
    taken += n;
    if (passed.empty() || passed.front().begin >= taken) return {};
    OpenFiles files = std::move(passed.front().files);
    passed.pop_front();
    on_way -= files.size();
    return files;
}

// Closes files that nobody received. One of them may be a socket with files on
// their way to it, and so on: they are closed one after another, not nested.
static void close_unread(std::deque<PipeBuffer::Passed> passed) {
    static thread_local OpenFiles* closing = nullptr;
    OpenFiles files;
    OpenFiles& all = closing ? *closing : files;
    for (PipeBuffer::Passed& p : passed) {
        PipeBuffer::on_way -= p.files.size();
        all.insert(all.end(), std::make_move_iterator(p.files.begin()), std::make_move_iterator(p.files.end()));
    }
    if (closing) return;
    closing = &files;
    while (!files.empty()) {
        const std::shared_ptr<OpenFile> last = std::move(files.back());
        files.pop_back();
    }
    closing = nullptr;
}

PipeFile::~PipeFile() {
    if (in_) {
        std::deque<PipeBuffer::Passed> unread;
        {
            std::lock_guard<std::mutex> held(in_->lock);
            in_->reader_gone = true;
            unread.swap(in_->passed);
        }
        if (!unread.empty()) close_unread(std::move(unread));
    }
    if (socket_ && linux_shutdown()) {
        shutdown(SHUT_RDWR_);
        return;
    }
    if (out_) {
        std::lock_guard<std::mutex> held(out_->lock);
        out_->writer_closed = true;
        out_->waiters.wake_all();
    }
    if (in_) {
        std::lock_guard<std::mutex> held(in_->lock);
        in_->reader_closed = true;
        in_->waiters.wake_all();
    }
}

WaitQueue* PipeFile::wait_queue() { return in_ ? &in_->waiters : (out_ ? &out_->waiters : nullptr); }

void PipeFile::wait_queues(uint32_t events, std::vector<WaitQueue>& out) {
    if (in_) out.push_back(in_->waiters);
    if (out_ && (!in_ || (events & kWriteEvents))) out.push_back(out_->waiters);
}

// Each queue serves both ends: ours are the data of one and the space of the other.
uint64_t PipeFile::edges(uint32_t events) {
    return (in_ ? in_->waiters.edges(events & ~kWriteEvents) : 0) + (out_ ? out_->waiters.edges(events & ~kReadEvents) : 0);
}

uint32_t PipeFile::poll_mask() {
    if (socket_ && linux_shutdown()) return socket_mask();
    uint32_t mask = 0;
    if (in_) {
        std::lock_guard<std::mutex> held(in_->lock);
        if (!in_->bytes.empty()) mask |= POLLIN_ | POLLRDNORM_;
        if (in_->writer_closed) mask |= POLLHUP_ | (socket_ ? POLLIN_ | POLLRDHUP_ : 0);
    }
    if (out_) {
        std::lock_guard<std::mutex> held(out_->lock);
        if (out_->reader_closed) mask |= POLLERR_ | (socket_ ? POLLHUP_ : 0);
        else if (out_->bytes.size() < out_->capacity) mask |= POLLOUT_ | POLLWRNORM_;
    }
    return mask;
}

// Linux's unix_poll(): POLLHUP only when both directions have ended.
uint32_t PipeFile::socket_mask() {
    uint32_t mask = 0;
    bool ended, broken;
    {
        std::lock_guard<std::mutex> held(in_->lock);
        // (A datagram socket does not learn that its peer has gone.)
        ended = (in_->writer_closed && in_->type != SOCK_DGRAM_) || in_->reader_shut;
        if (!in_->empty() || ended) mask |= POLLIN_ | POLLRDNORM_;
    }
    {
        std::lock_guard<std::mutex> held(out_->lock);
        broken = (out_->reader_closed && out_->type != SOCK_DGRAM_) || out_->writer_shut;
        // Messages need more than some room: as on Linux, a quarter in use is the most.
        const bool room = out_->type == SOCK_STREAM_ ? out_->bytes.size() < out_->capacity : out_->bytes.size() <= out_->capacity / 4 && out_->fits(0);
        if (room || broken) mask |= POLLOUT_ | POLLWRNORM_;
    }
    if (ended) mask |= POLLRDHUP_ | (broken ? POLLHUP_ : 0);
    return mask;
}

// When a wait of `ns` from now ends, for block_until (0: never).
static int64_t deadline_in(int64_t ns) { return ns ? add_time(ticks_now(), scale_time(ns, ticks_per_second(), 1000000000)) : 0; }

int64_t PipeFile::read(GuestThread& t, uint64_t buf, uint64_t len) {
    if (!in_) return -EBADF_;
    if (!len) return 0;
    if (in_->type != SOCK_STREAM_ || (socket_ && linux_sockets)) return readv(t, {{buf, len}});
    const int64_t deadline = deadline_in(rcvtimeo_ns_);
    for (;;) {
        {
            std::lock_guard<std::mutex> held(in_->lock);
            if (!in_->bytes.empty()) {
                size_t n = static_cast<size_t>(std::min<uint64_t>(len, in_->bytes.size()));
                const std::vector<uint8_t> chunk = in_->bytes.front(n);
                if (!guest_write(buf, chunk.data(), n)) return -EFAULT_;
                // Like Linux: any space is news for a socket, but only the
                // first for a full pipe.
                const bool space = socket_ || in_->bytes.size() >= in_->capacity;
                in_->bytes.drop(n);
                in_->waiters.wake_all(space ? POLLOUT_ : 0);  // writers waiting for space
                return static_cast<int64_t>(n);
            }
            if (in_->writer_closed || in_->reader_shut) return 0;
        }
        if (nonblocking()) return -EAGAIN_;
        in_->waiters.add(&t);
        int64_t r = block_until(t, [&] {
            std::lock_guard<std::mutex> held(in_->lock);
            return !in_->bytes.empty() || in_->writer_closed || in_->reader_shut;
        }, deadline, "pipe read");
        in_->waiters.remove(&t);
        if (r < 0) return r == -ETIMEDOUT_ ? -EAGAIN_ : r;
    }
}

int64_t PipeFile::readv(GuestThread& t, const std::vector<kiovec>& vecs) {
    if (!in_) return -EBADF_;
    if (!linux_sockets) return OpenFile::readv(t, vecs);
    int unused = 0;
    return receive(t, vecs, 0, unused);
}

int64_t PipeFile::receive(GuestThread& t, const std::vector<kiovec>& vecs, int flags, int& out_flags, OpenFiles* files) {
    if (!in_) return -EBADF_;
    const bool messages = in_->type != SOCK_STREAM_;
    uint64_t room = 0;
    for (const kiovec& v : vecs) room += v.len;
    if (!room && !messages) return 0;
    const int64_t deadline = deadline_in(rcvtimeo_ns_);
    const bool may_wait = !nonblocking() && !(flags & MSG_DONTWAIT_);
    OpenFiles lost;  // descriptors that come along with what read() reads
    for (;;) {
        {
            std::lock_guard<std::mutex> held(in_->lock);
            if (!in_->empty()) {
                const size_t available = messages ? in_->messages.front() : in_->reach(in_->bytes.size());
                const auto n = static_cast<size_t>(std::min<uint64_t>(room, available));
                const std::vector<uint8_t> chunk = in_->bytes.front(n);
                size_t done = 0;
                for (const kiovec& v : vecs) {
                    const auto part = static_cast<size_t>(std::min<uint64_t>(v.len, n - done));
                    if (part && !guest_write(v.base, chunk.data() + done, part)) return -EFAULT_;
                    done += part;
                }
                (files ? *files : lost) = in_->take(messages ? 1 : n, (flags & MSG_PEEK_) != 0);
                if (messages && available > n) out_flags |= MSG_TRUNC_;
                if (!(flags & MSG_PEEK_)) {
                    const bool space = socket_ || in_->bytes.size() >= in_->capacity;  // as in read()
                    // What does not fit of a message is lost.
                    in_->bytes.drop(messages ? available : n);
                    if (messages) in_->messages.pop_front();
                    in_->waiters.wake_all(space ? POLLOUT_ : 0);  // writers waiting for space
                }
                return static_cast<int64_t>(messages && (flags & MSG_TRUNC_) ? available : n);
            }
            // (A datagram socket that is shut down says so only to who waits.)
            if (in_->type == SOCK_DGRAM_ ? in_->reader_shut && may_wait : in_->writer_closed || in_->reader_shut) return 0;
        }
        if (!may_wait) return -EAGAIN_;
        in_->waiters.add(&t);
        const int64_t r = block_until(t, [&] {
            std::lock_guard<std::mutex> held(in_->lock);
            return !in_->empty() || in_->reader_shut || (in_->writer_closed && in_->type != SOCK_DGRAM_);
        }, deadline, "pipe read");
        in_->waiters.remove(&t);
        if (r < 0) return r == -ETIMEDOUT_ ? -EAGAIN_ : r;
    }
}

int64_t PipeFile::write(GuestThread& t, uint64_t buf, uint64_t len) {
    if (out_ && out_->type != SOCK_STREAM_) return send(t, {{buf, len}}, 0);
    return put(t, buf, len, 0);
}

int64_t PipeFile::writev(GuestThread& t, const std::vector<kiovec>& vecs) {
    if (out_ && out_->type != SOCK_STREAM_) return send(t, vecs, 0);
    return OpenFile::writev(t, vecs);
}

// One message, whole or not at all.
int64_t PipeFile::send_message(GuestThread& t, const std::vector<kiovec>& vecs, int flags, OpenFiles& files) {
    std::vector<uint8_t> data;
    for (const kiovec& v : vecs) {
        if (v.len > out_->capacity) return -EMSGSIZE_;
        const size_t at = data.size();
        data.resize(at + static_cast<size_t>(v.len));
        if (v.len && !guest_read(v.base, data.data() + at, static_cast<size_t>(v.len))) return -EFAULT_;
    }
    if (data.size() + 32 > out_->capacity) return -EMSGSIZE_;
    const int64_t deadline = deadline_in(sndtimeo_ns_);
    for (;;) {
        {
            std::lock_guard<std::mutex> held(out_->lock);
            // (Without SIGPIPE, which is for streams.)
            if (out_->type == SOCK_DGRAM_ && out_->reader_gone && !out_->writer_shut) return -ECONNREFUSED_;
            if (out_->reader_closed || out_->writer_shut) return -EPIPE_;
            if (out_->fits(data.size())) {
                out_->pass(1, files);
                out_->bytes.append(data.data(), data.size());
                out_->messages.push_back(data.size());
                out_->waiters.wake_all(POLLIN_);
                return static_cast<int64_t>(data.size());
            }
        }
        if (nonblocking() || (flags & MSG_DONTWAIT_)) return -EAGAIN_;
        out_->waiters.add(&t);
        const int64_t r = block_until(t, [&] {
            std::lock_guard<std::mutex> held(out_->lock);
            return out_->reader_closed || out_->writer_shut || out_->fits(data.size());
        }, deadline, "pipe write");
        out_->waiters.remove(&t);
        if (r < 0) return r == -ETIMEDOUT_ ? -EAGAIN_ : r;
    }
}

int64_t PipeFile::send(GuestThread& t, const std::vector<kiovec>& vecs, int flags, OpenFiles files) {
    if (out_ && out_->type != SOCK_STREAM_) return send_message(t, vecs, flags, files);
    if (!files.empty()) {  // they go with the whole of it
        std::vector<uint8_t> data;
        for (const kiovec& v : vecs) {
            const size_t at = data.size();
            data.resize(at + static_cast<size_t>(v.len));
            if (v.len && !guest_read(v.base, data.data() + at, static_cast<size_t>(v.len))) return -EFAULT_;
        }
        return put(t, data, flags, files);
    }
    int64_t done = 0;
    for (const kiovec& v : vecs) {
        const int64_t r = put(t, v.base, v.len, done ? flags | MSG_NOSIGNAL_ : flags);
        if (r < 0) return done ? done : r;
        done += r;
        if (static_cast<uint64_t>(r) < v.len) break;
    }
    return done;
}

int64_t PipeFile::put(GuestThread& t, uint64_t buf, uint64_t len, int flags) {
    if (!out_) return -EBADF_;
    std::vector<uint8_t> data(static_cast<size_t>(len));
    if (len && !guest_read(buf, data.data(), data.size())) return -EFAULT_;
    OpenFiles none;
    return put(t, data, flags, none);
}

int64_t PipeFile::put(GuestThread& t, const std::vector<uint8_t>& data, int flags, OpenFiles& files) {
    const int64_t deadline = deadline_in(sndtimeo_ns_);
    const uint64_t len = data.size();
    uint64_t done = 0;
    while (done < len) {
        {
            std::lock_guard<std::mutex> held(out_->lock);
            if (out_->reader_closed || out_->writer_shut) {
                if (done) return static_cast<int64_t>(done);
                if (flags & MSG_NOSIGNAL_) return -EPIPE_;
                ksiginfo info{};
                info.si_signo = SIGPIPE_;
                info.si_code = SI_USER_;
                send_signal(t, SIGPIPE_, info);
                return -EPIPE_;
            }
            size_t space = out_->capacity > out_->bytes.size() ? out_->capacity - out_->bytes.size() : 0;
            if (space) {
                size_t n = static_cast<size_t>(std::min<uint64_t>(space, len - done));
                if (!files.empty()) {
                    // Whoever gets the descriptors gets the message with them: like
                    // Linux, this splits only a long one, whatever room is left.
                    n = static_cast<size_t>(std::min<uint64_t>(len - done, 32768));
                    out_->pass(n, files);
                }
                out_->bytes.append(data.data() + done, n);
                done += n;
                out_->waiters.wake_all(POLLIN_);
                continue;
            }
        }
        if (nonblocking() || (flags & MSG_DONTWAIT_)) return done ? static_cast<int64_t>(done) : -EAGAIN_;
        out_->waiters.add(&t);
        int64_t r = block_until(t, [&] {
            std::lock_guard<std::mutex> held(out_->lock);
            return out_->reader_closed || out_->writer_shut || out_->bytes.size() < out_->capacity;
        }, deadline, "pipe write");
        out_->waiters.remove(&t);
        if (r < 0) return done ? static_cast<int64_t>(done) : r == -ETIMEDOUT_ ? -EAGAIN_ : r;
    }
    return static_cast<int64_t>(done);
}

size_t PipeFile::room() {
    if (!out_) return 0;
    std::lock_guard<std::mutex> held(out_->lock);
    return !out_->reader_closed && out_->bytes.size() < out_->capacity ? out_->capacity - out_->bytes.size() : 0;
}

void PipeFile::shutdown(int how) {
    if (socket_ && linux_shutdown()) {
        // Both directions first, then the wakes: a thread that waits for
        // POLLHUP looks once. Each end watches both queues, so one of them
        // counts for edges(): Linux's unix_shutdown() tells each end once.
        if (how != SHUT_RD_) {
            std::lock_guard<std::mutex> held(out_->lock);
            out_->writer_closed = out_->writer_shut = true;
        }
        if (how != SHUT_WR_) {
            std::lock_guard<std::mutex> held(in_->lock);
            in_->reader_closed = in_->reader_shut = true;
        }
        out_->waiters.wake_all();
        in_->waiters.wake_all(0);
        return;
    }
    if ((how == SHUT_WR_ || how == SHUT_RDWR_) && out_) {
        std::lock_guard<std::mutex> held(out_->lock);
        out_->writer_closed = true;
        out_->waiters.wake_all();
    }
    if ((how == SHUT_RD_ || how == SHUT_RDWR_) && in_) {
        std::lock_guard<std::mutex> held(in_->lock);
        in_->reader_closed = true;
        in_->waiters.wake_all();
    }
}

int64_t PipeFile::stat(kstat& st) {
    fill_simple_stat(st, (socket_ ? S_IFSOCK_ : S_IFIFO_) | 0600, 0, inode_ ? inode_ : reinterpret_cast<uint64_t>(this) >> 4);
    return 0;
}

int64_t PipeFile::ioctl(GuestThread&, uint64_t request, uint64_t arg) {
    if (request == FIONREAD_ && in_) {
        std::lock_guard<std::mutex> held(in_->lock);
        int32_t n = static_cast<int32_t>(in_->bytes.size());
        if (in_->type == SOCK_DGRAM_) n = in_->messages.empty() ? 0 : static_cast<int32_t>(in_->messages.front());
        return guest_write(arg, &n, 4) ? 0 : -EFAULT_;
    }
    if (request == FIONBIO_) {
        int32_t on = 0;
        guest_read(arg, &on, 4);
        if (on) status_flags |= O_NONBLOCK_;
        else status_flags &= ~O_NONBLOCK_;
        return 0;
    }
    return -ENOTTY_;
}

// ---------------------------------------------------------------------------
// eventfd

uint32_t EventFile::poll_mask() {
    std::lock_guard<std::mutex> held(lock_);
    uint32_t mask = POLLOUT_ | POLLWRNORM_;
    if (counter_) mask |= POLLIN_ | POLLRDNORM_;
    return mask;
}

int64_t EventFile::read(GuestThread& t, uint64_t buf, uint64_t len) {
    if (len < 8) return -EINVAL_;
    for (;;) {
        {
            std::lock_guard<std::mutex> held(lock_);
            if (counter_) {
                uint64_t value = semaphore_ ? 1 : counter_;
                counter_ -= value;
                if (!guest_write(buf, &value, 8)) return -EFAULT_;
                waiters_.wake_all(POLLOUT_);
                return 8;
            }
        }
        if (nonblocking()) return -EAGAIN_;
        waiters_.add(&t);
        int64_t r = block_until(t, [&] {
            std::lock_guard<std::mutex> held(lock_);
            return counter_ != 0;
        }, 0, "eventfd read");
        waiters_.remove(&t);
        if (r < 0) return r;
    }
}

int64_t EventFile::write(GuestThread&, uint64_t buf, uint64_t len) {
    if (len < 8) return -EINVAL_;
    uint64_t value = 0;
    if (!guest_read(buf, &value, 8)) return -EFAULT_;
    if (value == ~0ull) return -EINVAL_;
    std::lock_guard<std::mutex> held(lock_);
    if (counter_ + value < counter_ || counter_ + value == ~0ull) return -EAGAIN_;
    counter_ += value;
    waiters_.wake_all(POLLIN_);
    return 8;
}

int64_t EventFile::stat(kstat& st) {
    fill_simple_stat(st, 0600, 0, reinterpret_cast<uint64_t>(this) >> 4);
    return 0;
}

// ---------------------------------------------------------------------------
// timerfd

uint64_t TimerFile::expirations_locked() {
    if (!next_ns_) return 0;
    int64_t now = clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns();
    if (now < next_ns_) return 0;
    if (!interval_ns_) {
        next_ns_ = 0;
        return 1;
    }
    uint64_t count = static_cast<uint64_t>((now - next_ns_) / interval_ns_) + 1;
    next_ns_ += static_cast<int64_t>(count) * interval_ns_;
    return count;
}

uint32_t TimerFile::poll_mask() {
    std::lock_guard<std::mutex> held(lock_);
    if (!next_ns_) return 0;
    int64_t now = clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns();
    return now >= next_ns_ ? (POLLIN_ | POLLRDNORM_) : 0;
}

int64_t TimerFile::readable_in_ns() {
    std::lock_guard<std::mutex> held(lock_);
    if (!next_ns_) return -1;
    return std::max<int64_t>(1, next_ns_ - (clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns()));
}

// An interval timer that is not read expires many times, but Linux tells of
// the first only.
uint64_t TimerFile::edges_locked() {
    if (!told_ && next_ns_ && (clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns()) >= next_ns_) {
        told_ = true;
        ++edges_;
    }
    return edges_;
}

uint64_t TimerFile::edges(uint32_t events) {
    if (!(events & kReadEvents)) return 0;
    std::lock_guard<std::mutex> held(lock_);
    return edges_locked();
}

int64_t TimerFile::edge_in_ns(uint32_t events, uint64_t seen) {
    if (!(events & kReadEvents)) return -1;
    std::lock_guard<std::mutex> held(lock_);
    if (edges_locked() != seen) return 1;
    if (!next_ns_ || told_) return -1;
    return std::max<int64_t>(1, next_ns_ - (clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns()));
}

int64_t TimerFile::read(GuestThread& t, uint64_t buf, uint64_t len) {
    if (len < 8) return -EINVAL_;
    for (;;) {
        int64_t wait_ns = -1;
        {
            std::lock_guard<std::mutex> held(lock_);
            edges_locked();
            uint64_t count = expirations_locked();
            if (count) {
                told_ = false;
                return guest_write(buf, &count, 8) ? 8 : -EFAULT_;
            }
            if (next_ns_) wait_ns = next_ns_ - (clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns());
        }
        if (nonblocking()) return -EAGAIN_;
        int64_t deadline = wait_ns < 0 ? 0 : ticks_now() + std::max<int64_t>(1, wait_ns * ticks_per_second() / 1000000000);
        int64_t r = block_until(t, [&] { return poll_mask() != 0; }, deadline, "timerfd read");
        if (r == -EINTR_) return r;
    }
}

int64_t TimerFile::settime(int flags, const kitimerspec& value, kitimerspec* old) {
    std::lock_guard<std::mutex> held(lock_);
    edges_locked();
    if (old) {
        int64_t now = clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns();
        int64_t left = next_ns_ ? std::max<int64_t>(0, next_ns_ - now) : 0;
        old->it_value = {left / 1000000000, left % 1000000000};
        old->it_interval = {interval_ns_ / 1000000000, interval_ns_ % 1000000000};
    }
    int64_t v = value.it_value.tv_sec * 1000000000 + value.it_value.tv_nsec;
    interval_ns_ = value.it_interval.tv_sec * 1000000000 + value.it_interval.tv_nsec;
    if (!v) next_ns_ = 0;
    else if (flags & TIMER_ABSTIME_) next_ns_ = v;
    else next_ns_ = (clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns()) + v;
    told_ = false;
    waiters_.wake_all();
    return 0;
}

int64_t TimerFile::gettime(kitimerspec& out) {
    std::lock_guard<std::mutex> held(lock_);
    int64_t now = clock_ == CLOCK_REALTIME_ ? realtime_ns() : monotonic_ns();
    int64_t left = next_ns_ ? std::max<int64_t>(0, next_ns_ - now) : 0;
    out.it_value = {left / 1000000000, left % 1000000000};
    out.it_interval = {interval_ns_ / 1000000000, interval_ns_ % 1000000000};
    return 0;
}

int64_t TimerFile::stat(kstat& st) {
    fill_simple_stat(st, 0600, 0, reinterpret_cast<uint64_t>(this) >> 4);
    return 0;
}

// ---------------------------------------------------------------------------
// epoll

int64_t EpollFile::ctl(int op, int fd, const kepoll_event* event) {
    auto file = fds().get(fd);
    if (!file) return -EBADF_;
    if (file.get() == this) return -EINVAL_;
    std::lock_guard<std::mutex> held(lock_);
    auto it = interests_.find(fd);
    switch (op) {
        case EPOLL_CTL_ADD_:
            if (it != interests_.end() && !it->second.file.expired()) return -EEXIST_;
            interests_[fd] = {file, event->events, event->data, false};
            ++changes_;
            waiters_.wake_all();
            return 0;
        case EPOLL_CTL_MOD_:
            if (it == interests_.end()) return -ENOENT_;
            it->second.events = event->events;
            it->second.data = event->data;
            it->second.disabled = false;
            it->second.armed = true;
            if (linux_epoll()) ++changes_;  // another event can have another queue
            waiters_.wake_all();
            return 0;
        case EPOLL_CTL_DEL_:
            if (it == interests_.end()) return -ENOENT_;
            interests_.erase(it);
            return 0;
        default: return -EINVAL_;
    }
}

uint32_t EpollFile::poll_mask() {
    std::lock_guard<std::mutex> held(lock_);
    for (auto& [fd, interest] : interests_) {
        auto file = interest.file.lock();
        if (file && !interest.disabled && (file->poll_mask() & (interest.events | POLLERR_ | POLLHUP_))) return POLLIN_;
    }
    return 0;
}

// The earlier of two readable_in_ns().
static int64_t sooner(int64_t a, int64_t b) { return a < 0 ? b : b < 0 ? a : std::min(a, b); }

int64_t EpollFile::readable_in_ns() {
    std::lock_guard<std::mutex> held(lock_);
    int64_t first = -1;
    for (auto& [fd, interest] : interests_) {
        if (interest.disabled || !(interest.events & POLLIN_)) continue;
        if (auto file = interest.file.lock()) first = sooner(first, file->readable_in_ns());
    }
    return first;
}

int64_t EpollFile::wait(GuestThread& t, uint64_t events, int max, int64_t deadline) {
    if (max <= 0) return -EINVAL_;
    std::vector<kepoll_event> ready;
    // Registered with everything watched, so readiness changes wake us; also
    // with what another thread adds during the wait, as the kernel's epoll is.
    std::vector<std::shared_ptr<OpenFile>> watched;
    // With Linux's epoll the queues instead: a file that another thread closes
    // is closed at once, not when the wait ends.
    std::vector<WaitQueue> queues;
    uint64_t seen = ~0ull;
    auto collect = [&]() {
        ready.clear();
        std::lock_guard<std::mutex> held(lock_);
        if (seen != changes_) {
            seen = changes_;
            for (auto& [fd, in] : interests_) {
                auto file = in.file.lock();
                if (linux_epoll()) {
                    auto* q = file ? file->wait_queue() : nullptr;
                    if (!q || std::find(queues.begin(), queues.end(), *q) != queues.end()) continue;
                    q->add(&t);
                    queues.push_back(*q);
                    continue;
                }
                if (!file || std::find(watched.begin(), watched.end(), file) != watched.end()) continue;
                if (auto* q = file->wait_queue()) q->add(&t);
                watched.push_back(std::move(file));
            }
        }
        for (auto it = interests_.begin(); it != interests_.end();) {
            auto file = it->second.file.lock();
            if (!file) {
                it = interests_.erase(it);
                continue;
            }
            Interest& in = it->second;
            // One with EPOLLET came during this wait (see LinuxEpollFile::wait):
            // it is told of once, too.
            const bool edge = linux_epoll() && (in.events & EPOLLET_) != 0;
            const uint64_t edges = edge ? file->edges(in.events) : 0;
            if (edge && !in.armed && edges == in.seen) {
                ++it;
                continue;
            }
            uint32_t mask = file->poll_mask() & (in.events | EPOLLERR_ | EPOLLHUP_);
            if (mask && !in.disabled && static_cast<int>(ready.size()) < max) {
                ready.push_back({mask, 0, in.data});
                if (edge) {
                    in.armed = false;
                    in.seen = edges;
                }
                if (in.events & EPOLLONESHOT_) in.disabled = true;
            }
            ++it;
        }
        return !ready.empty();
    };
    waiters_.add(&t);
    int64_t r = 0;
    if (!collect()) {
        if (deadline == -1) r = -ETIMEDOUT_;
        else r = block_until(t, collect, deadline, "epoll_wait", [this] { return readable_in_ns(); });
    }
    waiters_.remove(&t);
    for (auto& file : watched)
        if (auto* q = file->wait_queue()) q->remove(&t);
    for (WaitQueue& q : queues) q.remove(&t);
    if (r == -EINTR_) return r;
    if (ready.empty()) return 0;
    if (!guest_write(events, ready.data(), ready.size() * sizeof(kepoll_event))) return -EFAULT_;
    return static_cast<int64_t>(ready.size());
}

int64_t EpollFile::stat(kstat& st) {
    fill_simple_stat(st, 0600, 0, reinterpret_cast<uint64_t>(this) >> 4);
    return 0;
}

// The HLE runtime's epoll (see use_linux_epoll).

uint32_t LinuxEpollFile::poll_mask() {
    std::lock_guard<std::mutex> held(lock_);
    for (auto& [fd, interest] : interests_) {
        auto file = interest.file.lock();
        if (!file || interest.disabled) continue;
        if ((interest.events & EPOLLET_) && !interest.armed && file->edges(interest.events) == interest.seen) continue;
        if (file->poll_mask() & (interest.events | POLLERR_ | POLLHUP_)) return POLLIN_;
    }
    return 0;
}

int64_t LinuxEpollFile::readable_in_ns() {
    std::lock_guard<std::mutex> held(lock_);
    int64_t first = -1;
    const auto ask = [&](Interest& interest) {
        if (interest.disabled || !(interest.events & POLLIN_)) return;
        if (auto file = interest.file.lock())
            first = sooner(first, interest.events & EPOLLET_ ? file->edge_in_ns(interest.events, interest.seen) : file->readable_in_ns());
    };
    if (list_) {
        for (int fd : asked_)
            if (auto it = interests_.find(fd); it != interests_.end()) ask(it->second);
    } else {
        for (auto& [fd, interest] : interests_) ask(interest);
    }
    return first;
}

void LinuxEpollFile::wait_queues(uint32_t, std::vector<WaitQueue>& out) {
    std::lock_guard<std::mutex> held(lock_);
    out.push_back(waiters_);
    for (auto& [fd, interest] : interests_) {
        if (list_ && !asked_.count(fd)) continue;  // the list wakes waiters_
        if (auto file = interest.file.lock()) file->wait_queues(interest.events, out);
    }
}

// For an epoll that watches this one: an edge of any interest is one of the
// epoll, and so is a new or modified interest, which wakes its own queue.
uint64_t LinuxEpollFile::edges(uint32_t events) {
    if (!(events & kReadEvents)) return 0;  // never writable
    std::lock_guard<std::mutex> held(lock_);
    for (auto& [fd, interest] : interests_) {
        auto file = interest.file.lock();
        if (file && !interest.disabled) count(interest, *file);
    }
    return edges_ + waiters_.edges(~0u);
}

void LinuxEpollFile::count(Interest& interest, OpenFile& file) {
    const uint64_t now = file.edges(interest.events);
    if (now != interest.counted) ++edges_;
    interest.counted = now;
}

int64_t LinuxEpollFile::edge_in_ns(uint32_t events, uint64_t seen) {
    if (edges(events) != seen) return 1;
    std::lock_guard<std::mutex> held(lock_);
    int64_t first = -1;
    for (auto& [fd, interest] : interests_)
        if (auto file = interest.file.lock(); file && !interest.disabled)
            first = sooner(first, file->edge_in_ns(interest.events, interest.counted));
    return first;
}

void LinuxEpollFile::look(bool thorough) {
    std::lock_guard<std::mutex> held(lock_);
    look_locked(thorough);
}

void LinuxEpollFile::look_locked(bool thorough) {
    for (auto& [fd, interest] : interests_)
        if (auto file = interest.file.lock(); file && !interest.disabled) file->look(thorough);
}

int64_t LinuxEpollFile::ctl(int op, int fd, const kepoll_event* event) {
    if (op != EPOLL_CTL_DEL_ && ((event->events & EPOLLET_) || dynamic_cast<EpollFile*>(fds().get(fd).get()))) edge_ = true;
    {
        std::lock_guard<std::mutex> held(lock_);
        if (auto it = interests_.find(fd); it != interests_.end()) {
            const auto file = it->second.file.lock();
            if (file && op == EPOLL_CTL_DEL_ && !it->second.disabled) count(it->second, *file);  // no longer possible later
            if (!file || op == EPOLL_CTL_DEL_) unlisten(fd, it->second);
            if (!file) interests_.erase(it);  // was closed, and its number is in use again
        }
    }
    const int64_t r = EpollFile::ctl(op, fd, event);
    std::lock_guard<std::mutex> held(lock_);
    if (list_) {
        if (auto it = interests_.find(fd); !r && it != interests_.end()) listen(fd, it->second);
    } else if (interests_.size() > 64) {
        list_ = std::make_shared<List>(waiters_);
        edge_ = true;
        for (auto& [other, interest] : interests_) listen(other, interest);
    }
    return r;
}

LinuxEpollFile::~LinuxEpollFile() {
    for (auto& [fd, interest] : interests_) unlisten(fd, interest);
}

// Has the entry asked at the next wait, and from then on when its queues tell.
void LinuxEpollFile::listen(int fd, Interest& interest) {
    unlisten(fd, interest);
    const auto file = interest.file.lock();
    if (!file) return;
    if (file->tells()) {
        // Those for writing, too: the end of a unix socket's other half is told there.
        file->wait_queues(interest.events | kWriteEvents, interest.heard);
        for (WaitQueue& q : interest.heard) q.listen(list_, fd, interest.events);
        list_->add({&fd, 1});
    } else {
        asked_.insert(fd);
    }
    waiters_.wake_all(0);
}

void LinuxEpollFile::unlisten(int fd, Interest& interest) {
    for (WaitQueue& q : interest.heard) q.unlisten(list_.get(), fd);
    interest.heard.clear();
    asked_.erase(fd);
}

int64_t LinuxEpollFile::wait(GuestThread& t, uint64_t events, int max, int64_t deadline) {
    if (!edge_) return EpollFile::wait(t, events, max, deadline);
    if (max <= 0) return -EINVAL_;
    std::vector<kepoll_event> ready;
    // The queues, not the files: a close by another thread takes effect at once.
    std::vector<WaitQueue> watched;
    uint64_t seen = ~0ull;
    bool nested = false;  // an epoll is watched, whose own interests change unseen
    bool few = false, cheap = false;  // to look at all entries, to collect
    auto collect = [&]() {
        ready.clear();
        std::lock_guard<std::mutex> held(lock_);
        // Sockets wait for signals from the host. Should one get lost, this look
        // finds what it was for: 100 ms after the last event, then less often,
        // and at most 2 % of the time.
        const int64_t now = monotonic_ns();
        const bool looking = look_ns_ && now >= look_ns_;
        if (looking) {
            look_locked(true);
            least_pause_ns_ = std::max<int64_t>(100'000'000, 50 * (monotonic_ns() - now));
            pause_ns_ = std::max(least_pause_ns_, std::min<int64_t>(2 * pause_ns_, 1'600'000'000));
            look_ns_ = now + pause_ns_;
        }
        few = interests_.size() <= 16;
        cheap = few || list_;
        if (seen != changes_ || nested) {
            seen = changes_;
            std::vector<WaitQueue> queues;
            const auto collect_queues = [&](Interest& in) {
                auto file = in.file.lock();
                if (!file) return;
                file->wait_queues(in.events, queues);
                nested |= dynamic_cast<EpollFile*>(file.get()) != nullptr;
            };
            if (list_) {
                for (int fd : asked_)
                    if (auto it = interests_.find(fd); it != interests_.end()) collect_queues(it->second);
            } else {
                for (auto& [fd, in] : interests_) collect_queues(in);
            }
            const auto known = watched.size();
            for (WaitQueue& q : queues) {
                const auto end = watched.begin() + static_cast<ptrdiff_t>(known);
                if (std::find(watched.begin(), end, q) != end) continue;
                q.add(&t);
                watched.push_back(std::move(q));
            }
        }
        const auto room = [&] { return static_cast<int>(ready.size()) < max; };
        std::vector<int> again;  // what stays on the list_
        const auto ask = [&](int fd, Interest& in, OpenFile& file) {
            if (in.disabled) return;
            const bool edge = (in.events & EPOLLET_) != 0;
            uint64_t edges = 0;
            if (edge) {
                edges = file.edges(in.events);
                if (!in.armed && edges == in.seen) return;
            }
            const uint32_t state = file.poll_mask(), mask = state & (in.events | EPOLLERR_ | EPOLLHUP_);
            in.armed = false;
            in.seen = edges;
            if (mask) {
                ready.push_back({mask, 0, in.data});
                if (in.events & EPOLLONESHOT_) {
                    count(in, file);  // no longer possible later
                    in.disabled = true;
                    return;
                }
            }
            // Ready still, or waiting for room: Windows tells of that only after
            // a send that found none.
            if (!edge && (mask || (in.events & ~state & kWriteEvents))) again.push_back(fd);
        };
        if (!list_) {
            auto it = interests_.lower_bound(first_);
            for (size_t left = interests_.size(); left; --left) {
                if (it == interests_.end()) it = interests_.begin();
                if (!room()) {
                    first_ = it->first;
                    break;
                }
                if (auto file = it->second.file.lock()) {
                    ask(it->first, it->second, *file);
                    ++it;
                } else {
                    it = interests_.erase(it);
                }
            }
        } else {
            std::vector<int> fds(asked_.begin(), asked_.end());
            list_->add(fds);
            fds = list_->take();
            const size_t told = fds.size();
            if (looking) {
                const std::unordered_set<int> there(fds.begin(), fds.end());
                for (auto& [fd, in] : interests_)
                    if (!there.count(fd)) fds.push_back(fd);
            }
            size_t i = 0;
            bool stray = false;
            for (; i < fds.size() && room(); ++i) {
                const auto it = interests_.find(fds[i]);
                if (it == interests_.end()) continue;
                const size_t before = ready.size();
                if (const auto file = it->second.file.lock()) {
                    ask(it->first, it->second, *file);
                    stray |= i >= told && ready.size() > before && !list_->has(it->first);
                } else {
                    unlisten(it->first, it->second);
                    interests_.erase(it);
                }
            }
            // Next time those come first that had no turn now.
            std::vector<int> rest(fds.begin() + static_cast<ptrdiff_t>(i), fds.end());
            const std::vector<int> since = list_->take();
            for (const auto& some : {rest, since, again}) list_->add(some);
            if (stray) {
                // Once can be chance: it became ready just now.
                if (++strays_ == 3) LOGW("files", "epoll events are missing; found by asking all %zu entries", interests_.size());
            } else if (i && i <= told && !ready.empty()) {
                strays_ = 0;
            }
        }
        if (!ready.empty() || !look_ns_) {
            pause_ns_ = least_pause_ns_;
            if (!look_ns_ || look_ns_ > now + pause_ns_) look_ns_ = now + pause_ns_;
        }
        return !ready.empty();
    };
    const auto next = [this] {
        const int64_t timer = readable_in_ns();
        std::lock_guard<std::mutex> held(lock_);
        return sooner(timer, std::max<int64_t>(1, look_ns_ - monotonic_ns()));
    };
    waiters_.add(&t);
    int64_t r = 0;
    if (!collect()) {
        // The signals take some microseconds. Who does not wait shall get what is
        // there; and while the events come as fast as that, it is quicker not to
        // sleep.
        constexpr int64_t kQuick = 50'000;
        const int64_t start = monotonic_ns();
        bool found = false;
        if (few && deadline == -1) {
            look(false);
            found = collect();
        } else if (cheap && quick_) {
            while (!found && monotonic_ns() - start < kQuick) found = collect();
        }
        if (!found) r = deadline == -1 ? -ETIMEDOUT_ : block_until(t, collect, deadline, "epoll_wait", next);
        if (deadline != -1) quick_ = monotonic_ns() - start < kQuick;
    }
    waiters_.remove(&t);
    for (WaitQueue& q : watched) q.remove(&t);
    if (r == -EINTR_) return r;
    if (ready.empty()) return 0;
    if (!guest_write(events, ready.data(), ready.size() * sizeof(kepoll_event))) return -EFAULT_;
    return static_cast<int64_t>(ready.size());
}

// ---------------------------------------------------------------------------
// Descriptor table

FdTable& fds() {
    static FdTable table;
    return table;
}

// Descriptors are below this; the table never grows past it.
static constexpr int kMaxFds = 65536;

int FdTable::install(std::shared_ptr<OpenFile> file, bool cloexec, int minimum) {
    std::lock_guard<std::mutex> held(lock_);
    for (size_t fd = static_cast<size_t>(std::max(0, minimum));; ++fd) {
        if (fd >= static_cast<size_t>(kMaxFds)) return static_cast<int>(-EMFILE_);
        if (fd >= files_.size()) {
            files_.resize(fd + 1);
            cloexec_.resize(fd + 1);
        }
        if (!files_[fd]) {
            files_[fd] = std::move(file);
            cloexec_[fd] = cloexec;
            return static_cast<int>(fd);
        }
    }
}

int FdTable::install_at(int fd, std::shared_ptr<OpenFile> file, bool cloexec) {
    if (fd < 0 || fd >= kMaxFds) return static_cast<int>(-EBADF_);
    std::shared_ptr<OpenFile> old;
    {
        std::lock_guard<std::mutex> held(lock_);
        if (static_cast<size_t>(fd) >= files_.size()) {
            files_.resize(static_cast<size_t>(fd) + 1);
            cloexec_.resize(static_cast<size_t>(fd) + 1);
        }
        old = std::move(files_[fd]);
        files_[fd] = std::move(file);
        cloexec_[fd] = cloexec;
    }
    if (old) old->on_close();
    return fd;  // `old` closes outside the lock
}

std::shared_ptr<OpenFile> FdTable::get(int fd) {
    std::lock_guard<std::mutex> held(lock_);
    if (fd < 0 || static_cast<size_t>(fd) >= files_.size()) return nullptr;
    return files_[fd];
}

int FdTable::close(int fd) {
    std::shared_ptr<OpenFile> old;
    {
        std::lock_guard<std::mutex> held(lock_);
        if (fd < 0 || static_cast<size_t>(fd) >= files_.size() || !files_[fd]) return static_cast<int>(-EBADF_);
        old = std::move(files_[fd]);
        files_[fd].reset();
        cloexec_[fd] = false;
    }
    old->on_close();
    return 0;
}

bool FdTable::cloexec(int fd) {
    std::lock_guard<std::mutex> held(lock_);
    return fd >= 0 && static_cast<size_t>(fd) < cloexec_.size() && cloexec_[fd];
}

void FdTable::set_cloexec(int fd, bool value) {
    std::lock_guard<std::mutex> held(lock_);
    if (fd >= 0 && static_cast<size_t>(fd) < cloexec_.size()) cloexec_[fd] = value;
}

std::vector<int> FdTable::list() {
    std::lock_guard<std::mutex> held(lock_);
    std::vector<int> out;
    for (size_t i = 0; i < files_.size(); ++i)
        if (files_[i]) out.push_back(static_cast<int>(i));
    return out;
}

// ---------------------------------------------------------------------------
// Paths

int64_t path_at(int dirfd, uint64_t path_addr, std::string& out, bool allow_empty) {
    std::string path;
    if (!guest_string(path_addr, path, 4096)) return -EFAULT_;
    if (path.empty() && !allow_empty) return -ENOENT_;
    if (!path.empty() && path[0] == '/') {
        out = Vfs::normalize("/", path);
        return 0;
    }
    std::string base;
    if (dirfd == AT_FDCWD_) {
        base = process().cwd;
    } else {
        auto dir = fds().get(dirfd);
        if (!dir) return -EBADF_;
        base = dir->guest_path();
        if (base.empty()) return -ENOTDIR_;
    }
    out = path.empty() ? base : Vfs::normalize(base, path);
    return 0;
}

namespace {
std::mutex g_devices_lock;
std::map<std::string, std::function<std::shared_ptr<OpenFile>()>> g_devices;
}  // namespace

void register_device(const std::string& name, std::function<std::shared_ptr<OpenFile>()> make) {
    std::lock_guard<std::mutex> held(g_devices_lock);
    g_devices[name] = std::move(make);
}

std::shared_ptr<OpenFile> make_device(const std::string& name) {
    {
        std::lock_guard<std::mutex> held(g_devices_lock);
        if (auto it = g_devices.find(name); it != g_devices.end()) return it->second();
    }
    return std::make_shared<DeviceFile>(name);
}

int64_t stat_path(const std::string& path, bool follow, kstat& st) {
    Resolved r;
    std::string link;
    if (!follow && vfs().readlink(path, link)) {
        fill_simple_stat(st, S_IFLNK_ | 0777, static_cast<int64_t>(link.size()), inode_for(path));
        return 0;
    }
    int e = vfs().resolve(path, follow, r);
    if (e) return e;
    switch (r.kind) {
        case Resolved::Host: {
            os::FileInfo info;
            if (int64_t error = vfs().host_info(r.host, info)) return error;
            fill_stat(st, info, r.guest);
            if (r.read_only) {
                // Read-only mounts are the system image: root-owned, as on a device.
                st.st_uid = st.st_gid = 0;
                st.st_mode = info.directory ? (S_IFDIR_ | 0755) : (S_IFREG_ | 0644);
            }
            return 0;
        }
        case Resolved::Synthetic: {
            bool proc = r.guest.rfind("/proc/", 0) == 0;
            fill_simple_stat(st, S_IFREG_ | 0444, proc ? 0 : static_cast<int64_t>(r.reader().size()), inode_for(r.guest));
            return 0;
        }
        case Resolved::SyntheticDir:
            fill_simple_stat(st, S_IFDIR_ | 0555, 0, inode_for(r.guest));
            return 0;
        case Resolved::Device:
            return make_device(r.device)->stat(st);
        default: return -ENOENT_;
    }
}

// A flag of open_path's own: inotify hears nothing of the descriptor.
static constexpr uint32_t kUnreported = 0x80000000;

int64_t open_path(GuestThread&, const std::string& path, uint32_t flags, uint32_t mode, std::shared_ptr<OpenFile>& out) {
    (void)mode;
    Resolved r;
    std::string link;
    if ((flags & O_NOFOLLOW_) && vfs().readlink(path, link) && !(flags & O_PATH_)) return -ELOOP_;
    int e = vfs().resolve(path, !(flags & O_NOFOLLOW_), r);
    uint32_t access = flags & O_ACCMODE_;
    bool wants_write = access != O_RDONLY_ || (flags & (O_CREAT_ | O_TRUNC_));
    if (e) {
        // Creating a file under a missing parent is ENOENT too.
        return e;
    }
    switch (r.kind) {
        case Resolved::Device:
            out = make_device(r.device);
            break;
        case Resolved::Synthetic:
            if (access != O_RDONLY_ && r.guest.rfind("/proc/", 0) != 0) return -EACCES_;
            out = std::make_shared<MemoryFile>(r.reader());
            break;
        case Resolved::SyntheticDir: {
            if (wants_write) return -EISDIR_;
            auto children = vfs().virtual_children(r.guest);
            for (auto& name : r.children)
                if (std::none_of(children.begin(), children.end(), [&](auto& c) { return c.first == name; }))
                    children.push_back({name, DT_UNKNOWN_});
            out = std::make_shared<MemoryFile>("", true, std::move(children));
            break;
        }
        case Resolved::Host: {
            bool directory = false;
            const bool exists = vfs().host_exists(r.host, &directory);
            if ((flags & O_DIRECTORY_) && exists && !directory) return -ENOTDIR_;
            if (directory && access != O_RDONLY_) return -EISDIR_;
            if (r.read_only && (wants_write || (!exists && (flags & O_CREAT_)))) return exists ? -EROFS_ : (flags & O_CREAT_) ? -EROFS_ : -ENOENT_;
            if (!exists && !(flags & O_CREAT_)) return -ENOENT_;
            if (exists && (flags & O_CREAT_) && (flags & O_EXCL_)) return -EEXIST_;
            os::OpenHow how;
            how.read = !(flags & O_PATH_) && (access == O_RDONLY_ || access == O_RDWR_);
            how.write = !(flags & O_PATH_) && (access == O_WRONLY_ || access == O_RDWR_);
            how.create = (flags & O_CREAT_) != 0;
            how.exclusive = (flags & O_EXCL_) != 0;
            how.truncate = (flags & O_TRUNC_) != 0;
            // Windows does not shorten a file while there are views of it: HostFile::truncate does.
            const bool empty_it = how.truncate && how.write && address_space().has_file_views();
            if (empty_it) how.truncate = false;
            how.directory = directory;
            os::File h;
            const bool created = !exists, emptied = exists && how.truncate && how.write;
            std::optional<watch::Change> change;
            if (watch::generation() && (created || emptied)) change.emplace(r.host);
            if (int64_t error = os::file_open(r.host, how, h)) return error;
            auto file = std::make_shared<HostFile>(h, r.host, directory, r.read_only);
            if (empty_it) file->truncate(0);
            if (change && created) change->add(IN_CREATE_, false);
            if (change && emptied) change->add(IN_MODIFY_, false);
            if (!(flags & (O_PATH_ | kUnreported))) {
                file->report_use();
                if (change) change->add(IN_OPEN_, false);
                else file->report(IN_OPEN_);
            }
            out = file;
            break;
        }
        default: return -ENOENT_;
    }
    out->set_guest_path(r.guest);
    out->status_flags = flags & (O_ACCMODE_ | O_APPEND_ | O_NONBLOCK_ | O_DIRECT_ | O_DSYNC_);
    return 0;
}

// ---------------------------------------------------------------------------
// System calls

int64_t OpenFile::writev(GuestThread& t, const std::vector<kiovec>& vecs) {
    int64_t total = 0;
    for (auto& v : vecs) {
        if (!v.len) continue;
        int64_t n = write(t, v.base, v.len);
        if (n < 0) return total ? total : n;
        total += n;
        if (static_cast<uint64_t>(n) < v.len) break;
    }
    return total;
}

int64_t OpenFile::readv(GuestThread& t, const std::vector<kiovec>& vecs) {
    int64_t total = 0;
    for (auto& v : vecs) {
        if (!v.len) continue;
        int64_t n = read(t, v.base, v.len);
        if (n < 0) return total ? total : n;
        total += n;
        if (static_cast<uint64_t>(n) < v.len) break;
    }
    return total;
}

static int64_t do_readv(GuestThread& t, OpenFile& file, uint64_t iov, int64_t count, int64_t offset, bool write) {
    if (count < 0 || count > 1024) return -EINVAL_;
    std::vector<kiovec> vecs(static_cast<size_t>(count));
    if (count && !guest_read(iov, vecs.data(), vecs.size() * sizeof(kiovec))) return -EFAULT_;
    if (write && offset < 0) return file.writev(t, vecs);
    if (offset < 0) return file.readv(t, vecs);
    int64_t total = 0;
    for (auto& v : vecs) {
        if (!v.len) continue;
        int64_t n;
        n = write ? file.pwrite(t, v.base, v.len, offset + total) : file.pread(t, v.base, v.len, offset + total);
        if (n < 0) return total ? total : n;
        total += n;
        if (static_cast<uint64_t>(n) < v.len) break;
    }
    return total;
}

static int64_t remove_path(const std::string& path, bool directory) {
    Resolved r;
    int e = vfs().resolve(path, false, r);
    if (e) return e;
    if (r.kind != Resolved::Host) return -EACCES_;
    if (r.read_only) return -EROFS_;
    bool is_dir = false;
    if (!os::path_exists(r.host, &is_dir)) return -ENOENT_;
    if (directory && !is_dir) return -ENOTDIR_;
    if (!directory && is_dir) return -EISDIR_;
    watch::Change change(r.host);
    const int64_t error = is_dir ? os::remove_empty_directory(r.host) : os::remove_file(r.host);
    if (!error) change.add(IN_DELETE_, is_dir);
    return error;
}

// Modes, owners and times are not kept, but who asks to change them may be watched.
static int64_t attributes_changed(int dirfd, uint64_t path_addr) {
    std::shared_ptr<OpenFile> file;
    std::string path;
    Resolved r;
    if (!watch::generation()) return 0;
    if (!path_addr) file = fds().get(dirfd);
    if (file) path = file->guest_path();
    else if (path_at(dirfd, path_addr, path)) return 0;
    bool directory = false;
    if (!vfs().resolve(path, true, r) && r.kind == Resolved::Host && os::path_exists(r.host, &directory))
        watch::tell(r.host, directory, IN_ATTRIB_);
    return 0;
}

static int64_t rename_path(const std::string& from, const std::string& to, uint32_t flags) {
    Resolved a, b;
    int e = vfs().resolve(from, false, a);
    if (e) return e;
    e = vfs().resolve(to, false, b);
    if (e) return e;
    if (a.kind != Resolved::Host || b.kind != Resolved::Host) return -EXDEV_;
    if (a.read_only || b.read_only) return -EROFS_;
    if (a.mount != b.mount) return -EXDEV_;
    const uint32_t kNoReplace = 1;
    const bool replace = !(flags & kNoReplace);
    bool from_directory = false, to_directory = false;
    if (!os::path_exists(a.host, &from_directory)) return -ENOENT_;
    const bool target = os::path_exists(b.host, &to_directory);
    if (target && !replace) return -EEXIST_;
    watch::Change change(a.host, &b.host);
    // Only succeeds when empty, as Linux requires.
    if (target && to_directory && from_directory) os::remove_empty_directory(b.host);
    const int64_t error = os::rename_path(a.host, b.host, replace);
    if (!error && a.host != b.host) change.add(IN_MOVED_FROM_, from_directory);
    return error;
}

// The queues of those who wait to write to files that have two (linux_sockets.h).
class WriteQueues {
public:
    explicit WriteQueues(GuestThread& thread) : thread_(thread) {}
    ~WriteQueues() {
        for (WaitQueue* q : queues_) q->remove(&thread_);
    }
    void add(OpenFile& file) {
        WaitQueue* q = linux_sockets ? file.write_queue() : nullptr;
        if (!q) return;
        q->add(&thread_);
        queues_.push_back(q);
    }

private:
    GuestThread& thread_;
    std::vector<WaitQueue*> queues_;
};

static int64_t poll_files(GuestThread& t, uint64_t fds_addr, uint64_t count, int64_t deadline) {
    if (count > 4096) return -EINVAL_;
    std::vector<kpollfd> polls(static_cast<size_t>(count));
    if (count && !guest_read(fds_addr, polls.data(), polls.size() * sizeof(kpollfd))) return -EFAULT_;
    std::vector<std::shared_ptr<OpenFile>> files(polls.size());
    for (size_t i = 0; i < polls.size(); ++i)
        if (polls[i].fd >= 0) files[i] = fds().get(polls[i].fd);
    int ready_count = 0;
    auto check = [&]() {
        ready_count = 0;
        for (size_t i = 0; i < polls.size(); ++i) {
            polls[i].revents = 0;
            if (polls[i].fd < 0) continue;
            if (!files[i]) {
                polls[i].revents = POLLNVAL_;
                ++ready_count;
                continue;
            }
            uint32_t mask = files[i]->poll_mask();
            polls[i].revents = static_cast<int16_t>(mask & (static_cast<uint16_t>(polls[i].events) | POLLERR_ | POLLHUP_ | POLLNVAL_));
            if (polls[i].revents) ++ready_count;
        }
        return ready_count > 0;
    };
    for (auto& f : files)
        if (f)
            if (auto* q = f->wait_queue()) q->add(&t);
    WriteQueues writers(t);
    for (size_t i = 0; i < files.size(); ++i)
        if (files[i] && (polls[i].events & (POLLOUT_ | POLLWRNORM_))) writers.add(*files[i]);
    int64_t r = 0;
    const auto next = [&] {
        int64_t first = -1;
        for (size_t i = 0; i < files.size(); ++i)
            if (files[i] && (polls[i].events & POLLIN_)) first = sooner(first, files[i]->readable_in_ns());
        return first;
    };
    if (!check() && deadline != -1) r = block_until(t, check, deadline, "poll", next);
    for (auto& f : files)
        if (f)
            if (auto* q = f->wait_queue()) q->remove(&t);
    if (r == -EINTR_) return r;
    if (count && !guest_write(fds_addr, polls.data(), polls.size() * sizeof(kpollfd))) return -EFAULT_;
    return ready_count;
}

// select(): waits for the descriptors below n that the three sets (read,
// write, exceptional; each may be absent) name. Like Linux, n is limited to
// the size of the descriptor table, where nothing above can be open, and a
// named descriptor that is not open fails the call.
static int64_t select_files(GuestThread& t, int n, const uint64_t sets[3], int64_t deadline) {
    if (n < 0) return -EINVAL_;
    n = std::min(n, kMaxFds);
    const size_t words = (static_cast<size_t>(n) + 63) / 64;
    std::vector<uint64_t> bits[3], out[3];
    for (int s = 0; s < 3; ++s) {
        bits[s].assign(words, 0);
        if (sets[s] && words && !guest_read(sets[s], bits[s].data(), words * 8)) return -EFAULT_;
        // The last word's bits from n on are not part of the set.
        if (n % 64) bits[s].back() &= (1ull << (n % 64)) - 1;
    }
    struct Selected {
        int fd;
        std::shared_ptr<OpenFile> file;
    };
    std::vector<Selected> selected;
    for (size_t w = 0; w < words; ++w)
        for (uint64_t named = bits[0][w] | bits[1][w] | bits[2][w]; named; named &= named - 1) {
            const int fd = static_cast<int>(w * 64) + std::countr_zero(named);
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            selected.push_back({fd, std::move(file)});
        }
    int count = 0;
    auto check = [&] {
        count = 0;
        for (int s = 0; s < 3; ++s) out[s].assign(words, 0);
        for (const Selected& e : selected) {
            const uint32_t mask = e.file->poll_mask();
            const size_t w = static_cast<size_t>(e.fd) / 64;
            const uint64_t bit = 1ull << (e.fd % 64);
            const bool got[3] = {(mask & (POLLIN_ | POLLHUP_ | POLLERR_)) != 0, (mask & (POLLOUT_ | POLLERR_)) != 0,
                                 (mask & POLLPRI_) != 0};
            for (int s = 0; s < 3; ++s)
                if ((bits[s][w] & bit) && got[s]) {
                    out[s][w] |= bit;
                    ++count;
                }
        }
        return count > 0;
    };
    for (const Selected& e : selected)
        if (auto* q = e.file->wait_queue()) q->add(&t);
    WriteQueues writers(t);
    for (const Selected& e : selected)
        if (bits[1][static_cast<size_t>(e.fd) / 64] & (1ull << (e.fd % 64))) writers.add(*e.file);
    int64_t r = 0;
    const auto next = [&] {
        int64_t first = -1;
        for (const Selected& e : selected)
            if (bits[0][static_cast<size_t>(e.fd) / 64] & (1ull << (e.fd % 64))) first = sooner(first, e.file->readable_in_ns());
        return first;
    };
    if (!check() && deadline != -1) r = block_until(t, check, deadline, "select", next);
    for (const Selected& e : selected)
        if (auto* q = e.file->wait_queue()) q->remove(&t);
    if (r == -EINTR_) return r;
    for (int s = 0; s < 3; ++s)
        if (sets[s] && words && !guest_write(sets[s], out[s].data(), words * 8)) return -EFAULT_;
    return count;
}

// Whether delivering `signal` runs a handler or ends the process, i.e. is
// not dropped as ignored (deliver_signals's rule).
static bool pending_signal_delivers(int signal) {
    uint64_t handler;
    {
        std::lock_guard<std::mutex> held(process().sigaction_lock);
        handler = process().actions[signal].handler;
    }
    return signal_delivers(handler, signal);
}

// The signal mask argument of ppoll, pselect6 and epoll_pwait: installs the
// set at `address` (none: the mask stays) for the wait `temporary` covers.
static int64_t install_wait_sigmask(GuestThread& t, TemporarySigmask<GuestThread>& temporary, uint64_t address, uint64_t size) {
    if (!address) return 0;
    if (size != kSigsetBytes) return -EINVAL_;
    uint64_t mask;
    if (!guest_read(address, &mask, sizeof mask)) return -EFAULT_;
    temporary.install(mask);
    take_process_signals(t);
    return 0;
}

// The end of that wait, which returned `result`.
static int64_t end_wait(GuestThread& t, TemporarySigmask<GuestThread>& temporary, int64_t result) {
    result = temporary.finish(result, -EINTR_, pending_signal_delivers);
    take_process_signals(t);
    return result;
}

// The relative timespec timeout at `address` (none: wait forever) as a
// block_until deadline.
static int64_t wait_deadline(uint64_t address, int64_t& deadline) {
    deadline = 0;
    if (!address) return 0;
    ktimespec ts;
    if (!guest_read(address, &ts, sizeof ts)) return -EFAULT_;
    return relative_deadline(ts.tv_sec, ts.tv_nsec, ticks_now(), ticks_per_second(), deadline) ? 0 : -EINVAL_;
}

static bool g_linux_sendfile = false;
void use_linux_sendfile() { g_linux_sendfile = true; }

// sendfile through the target's own write, so that it waits, stops early and
// finds a closed reader the way a write does.
static int64_t send_file(GuestThread& t, int out_fd, int in_fd, uint64_t offset_at, uint64_t count) {
    constexpr uint64_t kPiece = 256 << 10, kMost = 0x7ffff000;  // the most that Linux sends in one call
    auto out = fds().get(out_fd);
    auto in = fds().get(in_fd);
    if (!out || !in) return -EBADF_;
    int64_t from = 0;
    if (!offset_at) from = in->lseek(0, 1);
    else if (!guest_read(offset_at, &from, 8)) return -EFAULT_;
    if (from < 0 || static_cast<int64_t>(count) < 0) return -EINVAL_;
    auto* pipe = dynamic_cast<PipeFile*>(out.get());
    if (pipe && pipe->is_socket()) pipe = nullptr;
    if (!pipe && (out->status_flags & O_APPEND_)) return -EINVAL_;
    if (dynamic_cast<EventFile*>(out.get())) return -EINVAL_;
    count = std::min(count, kMost);
    std::vector<uint8_t> piece(static_cast<size_t>(std::min(count, kPiece)));
    const uint64_t buffer = reinterpret_cast<uint64_t>(piece.data());
    uint64_t sent = 0;
    int64_t result = 0;
    while (sent < count) {
        uint64_t n = std::min<uint64_t>(piece.size(), count - sent);
        if (pipe) {
            // Only what fits: whoever reads the pipe may be the caller, later.
            const uint64_t room = pipe->room();
            if (!room && sent) break;
            n = std::min(n, std::max<uint64_t>(room, 1));
        }
        const int64_t got = result = in->pread(t, buffer, n, from + static_cast<int64_t>(sent));
        if (got <= 0) break;
        result = out->write(t, buffer, static_cast<uint64_t>(got));
        if (result <= 0) break;
        sent += static_cast<uint64_t>(result);
        if (result < got && out->nonblocking()) break;
    }
    if (!sent) return result == -EISDIR_ ? -EINVAL_ : result;
    from += static_cast<int64_t>(sent);  // what was read but not sent stays in the file
    if (!offset_at) in->lseek(from, 0);
    else if (!guest_write(offset_at, &from, 8)) return -EFAULT_;
    return static_cast<int64_t>(sent);
}

int64_t sys_files(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled) {
    handled = true;
    auto fd_arg = [&](int i) { return static_cast<int>(static_cast<int32_t>(a[i])); };
    switch (nr) {
        case 17: {  // getcwd
            std::string cwd = process().cwd;
            if (cwd.size() + 1 > a[1]) return -ERANGE_;
            if (!guest_write(a[0], cwd.c_str(), cwd.size() + 1)) return -EFAULT_;
            return static_cast<int64_t>(cwd.size() + 1);
        }
        case 23: {  // dup
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return fds().install(file, false);
        }
        case 24: {  // dup3
            int oldfd = fd_arg(0), newfd = fd_arg(1);
            if (oldfd == newfd) return -EINVAL_;
            auto file = fds().get(oldfd);
            if (!file) return -EBADF_;
            return fds().install_at(newfd, file, (a[2] & O_CLOEXEC_) != 0);
        }
        case 25: {  // fcntl
            int fd = fd_arg(0);
            auto file = fds().get(fd);
            if (!file) return -EBADF_;
            switch (static_cast<int>(a[1])) {
                case F_DUPFD_: return fds().install(file, false, static_cast<int>(a[2]));
                case F_DUPFD_CLOEXEC_: return fds().install(file, true, static_cast<int>(a[2]));
                case F_GETFD_: return fds().cloexec(fd) ? FD_CLOEXEC_ : 0;
                case F_SETFD_: fds().set_cloexec(fd, (a[2] & FD_CLOEXEC_) != 0); return 0;
                case F_GETFL_: return file->status_flags | O_LARGEFILE_;
                case F_SETFL_:
                    file->status_flags = (file->status_flags & ~(O_APPEND_ | O_NONBLOCK_)) |
                                         (static_cast<uint32_t>(a[2]) & (O_APPEND_ | O_NONBLOCK_));
                    return 0;
                case F_GETLK_:
                case F_OFD_GETLK_: {
                    kflock lock{};
                    if (!guest_read(a[2], &lock, sizeof lock)) return -EFAULT_;
                    lock.l_type = 2;  // F_UNLCK: nobody else holds locks in this process model
                    return guest_write(a[2], &lock, sizeof lock) ? 0 : -EFAULT_;
                }
                case F_SETLK_:
                case F_SETLKW_:
                case F_OFD_SETLK_:
                case F_OFD_SETLKW_: return 0;
                case F_GETPIPE_SZ_: return 65536;
                case F_SETPIPE_SZ_: return static_cast<int64_t>(a[2]);
                case F_ADD_SEALS_: return 0;
                case F_GET_SEALS_: return 0;
                case F_SETOWN_: case F_GETOWN_: case F_SETSIG_: case F_GETSIG_: return 0;
                default:
                    LOGW("files", "fcntl cmd %llu unsupported", (unsigned long long)a[1]);
                    return -EINVAL_;
            }
        }
        case 29: {  // ioctl
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            if (a[1] == FIOCLEX_) { fds().set_cloexec(fd_arg(0), true); return 0; }
            if (a[1] == FIONCLEX_) { fds().set_cloexec(fd_arg(0), false); return 0; }
            return file->ioctl(t, a[1], a[2]);
        }
        case 32: return 0;  // flock
        case 33: return -EPERM_;  // mknodat
        case 34: {  // mkdirat
            std::string path;
            if (int64_t e = path_at(fd_arg(0), a[1], path)) return e;
            Resolved r;
            if (int e = vfs().resolve(path, true, r)) return e;
            if (r.kind != Resolved::Host) return -EEXIST_;
            if (r.read_only) return os::path_exists(r.host) ? -EEXIST_ : -EROFS_;
            watch::Change change(r.host);
            const int64_t error = os::make_directory(r.host);
            if (!error) change.add(IN_CREATE_, true);
            return error;
        }
        case 35: {  // unlinkat
            std::string path;
            if (int64_t e = path_at(fd_arg(0), a[1], path)) return e;
            return remove_path(path, (a[2] & AT_REMOVEDIR_) != 0);
        }
        case 36:  // symlinkat
        case 37:  // linkat
            return -EPERM_;
        case 38:    // renameat
        case 276: { // renameat2
            std::string from, to;
            if (int64_t e = path_at(fd_arg(0), a[1], from)) return e;
            if (int64_t e = path_at(fd_arg(2), a[3], to)) return e;
            return rename_path(from, to, nr == 276 ? static_cast<uint32_t>(a[4]) : 0);
        }
        case 43:    // statfs
        case 44: {  // fstatfs
            kstatfs st{};
            st.f_type = 0xef53;  // ext4
            st.f_bsize = 4096;
            st.f_frsize = 4096;
            const os::DiskSpace disk = os::disk_space();
            st.f_blocks = disk.total / 4096;
            st.f_bfree = disk.free / 4096;
            st.f_bavail = disk.available / 4096;
            st.f_files = 1 << 22;
            st.f_ffree = 1 << 21;
            st.f_namelen = 255;
            return guest_write(a[1], &st, sizeof st) ? 0 : -EFAULT_;
        }
        case 45: {  // truncate
            std::string path;
            if (int64_t e = path_at(AT_FDCWD_, a[0], path)) return e;
            std::shared_ptr<OpenFile> file;
            if (int64_t e = open_path(t, path, O_WRONLY_ | kUnreported, 0, file)) return e;
            return file->truncate(static_cast<int64_t>(a[1]));
        }
        case 46: {  // ftruncate
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->truncate(static_cast<int64_t>(a[1]));
        }
        case 47: {  // fallocate
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->fallocate(static_cast<int>(a[1]), static_cast<int64_t>(a[2]), static_cast<int64_t>(a[3]));
        }
        case 48:     // faccessat
        case 439: {  // faccessat2
            std::string path;
            if (int64_t e = path_at(fd_arg(0), a[1], path, nr == 439 && (a[3] & AT_EMPTY_PATH_))) return e;
            kstat st;
            if (int64_t e = stat_path(path, !(nr == 439 && (a[3] & AT_SYMLINK_NOFOLLOW_)), st)) return e;
            uint32_t mode = static_cast<uint32_t>(a[2]);
            if (mode & ~7u) return -EINVAL_;
            if (mode & 2) {
                Resolved resolved;
                if (int64_t e = vfs().resolve(path, !(nr == 439 && (a[3] & AT_SYMLINK_NOFOLLOW_)), resolved)) return e;
                if (resolved.read_only) return -EROFS_;
            }
            uint32_t allowed = (st.st_mode >> (st.st_uid == process().uid ? 6 : st.st_gid == process().gid ? 3 : 0)) & 7;
            if (process().uid == 0) allowed = 6 | ((st.st_mode & 0111) ? 1 : 0);
            if (mode & ~allowed) return -EACCES_;
            return 0;
        }
        case 49: {  // chdir
            std::string path;
            if (int64_t e = path_at(AT_FDCWD_, a[0], path)) return e;
            kstat st;
            if (int64_t e = stat_path(path, true, st)) return e;
            if ((st.st_mode & S_IFMT_) != S_IFDIR_) return -ENOTDIR_;
            process().cwd = path;
            return 0;
        }
        case 50: {  // fchdir
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            process().cwd = file->guest_path();
            return 0;
        }
        case 52: case 55: return attributes_changed(fd_arg(0), 0);     // fchmod, fchown
        case 53: case 54: return attributes_changed(fd_arg(0), a[1]);  // fchmodat, fchownat
        case 56: {  // openat
            std::string path;
            if (int64_t e = path_at(fd_arg(0), a[1], path)) return e;
            std::shared_ptr<OpenFile> file;
            uint32_t flags = static_cast<uint32_t>(a[2]);
            int64_t e = open_path(t, path, flags, static_cast<uint32_t>(a[3]), file);
            TRACE("files", "openat %s flags %o -> %lld", path.c_str(), flags, (long long)e);
            if (e) return e;
            return fds().install(file, (flags & O_CLOEXEC_) != 0);
        }
        case 57: return fds().close(fd_arg(0));  // close
        case 59: {  // pipe2
            auto buffer = std::make_shared<PipeBuffer>();
            auto reader = std::make_shared<PipeFile>(buffer, nullptr, false);
            auto writer = std::make_shared<PipeFile>(nullptr, buffer, false);
            bool cloexec = (a[1] & O_CLOEXEC_) != 0;
            if (a[1] & O_NONBLOCK_) {
                reader->status_flags |= O_NONBLOCK_;
                writer->status_flags |= O_NONBLOCK_;
            }
            writer->status_flags |= O_WRONLY_;
            int pair[2] = {fds().install(reader, cloexec), fds().install(writer, cloexec)};
            if (!guest_write(a[0], pair, sizeof pair)) {
                fds().close(pair[0]);
                fds().close(pair[1]);
                return -EFAULT_;
            }
            return 0;
        }
        case 61: {  // getdents64
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->getdents64(a[1], a[2]);
        }
        case 62: {  // lseek
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->lseek(static_cast<int64_t>(a[1]), static_cast<int>(a[2]));
        }
        case 63: {  // read
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->read(t, a[1], a[2]);
        }
        case 64: {  // write
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->write(t, a[1], a[2]);
        }
        case 65: case 66: {  // readv, writev
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return do_readv(t, *file, a[1], static_cast<int64_t>(a[2]), -1, nr == 66);
        }
        case 67: {  // pread64
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->pread(t, a[1], a[2], static_cast<int64_t>(a[3]));
        }
        case 68: {  // pwrite64
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->pwrite(t, a[1], a[2], static_cast<int64_t>(a[3]));
        }
        case 69: case 70: {  // preadv, pwritev
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return do_readv(t, *file, a[1], static_cast<int64_t>(a[2]), static_cast<int64_t>(a[3]), nr == 70);
        }
        case 71: {  // sendfile
            if (g_linux_sendfile) return send_file(t, fd_arg(0), fd_arg(1), a[2], a[3]);
            auto out = fds().get(fd_arg(0));
            auto in = fds().get(fd_arg(1));
            if (!out || !in) return -EBADF_;
            if (g_linux_append && (out->status_flags & O_APPEND_)) return -EINVAL_;
            int64_t offset = -1;
            if (a[2] && !guest_read(a[2], &offset, 8)) return -EFAULT_;
            uint64_t count = std::min<uint64_t>(a[3], 1 << 24);
            std::vector<uint8_t> data(static_cast<size_t>(count));
            int64_t got = offset >= 0 ? in->pread_host(data.data(), count, static_cast<uint64_t>(offset)) : -1;
            if (offset < 0) {
                // Through a scratch guest buffer would be needed for stream reads; files are the common case.
                kstat st;
                in->stat(st);
                int64_t position = in->lseek(0, 1);
                got = in->pread_host(data.data(), count, static_cast<uint64_t>(position));
                if (got > 0) in->lseek(position + got, 0);
            }
            if (got <= 0) return got;
            if (auto file = std::dynamic_pointer_cast<HostFile>(in)) file->report(IN_ACCESS_);
            // Write via a host-side path when possible.
            int64_t written = out->pwrite_host(data.data(), static_cast<uint64_t>(got), static_cast<uint64_t>(out->lseek(0, 1)));
            if (written > 0) out->lseek(written, 1);
            if (auto file = std::dynamic_pointer_cast<HostFile>(out); file && written > 0) file->report(IN_MODIFY_);
            if (offset >= 0 && a[2]) {
                offset += got;
                guest_write(a[2], &offset, 8);
            }
            return written;
        }
        case 72: {  // pselect6
            int64_t deadline;
            if (int64_t e = wait_deadline(a[4], deadline)) return e;
            // The sixth argument points at {const sigset_t* set; size_t size}.
            uint64_t sigset[2] = {0, 0};
            if (a[5] && !guest_read(a[5], sigset, sizeof sigset)) return -EFAULT_;
            TemporarySigmask<GuestThread> temporary(t);
            if (int64_t e = install_wait_sigmask(t, temporary, sigset[0], sigset[1])) return e;
            const uint64_t sets[3] = {a[1], a[2], a[3]};
            return end_wait(t, temporary, select_files(t, fd_arg(0), sets, deadline));
        }
        case 73: {  // ppoll
            int64_t deadline;
            if (int64_t e = wait_deadline(a[2], deadline)) return e;
            TemporarySigmask<GuestThread> temporary(t);
            if (int64_t e = install_wait_sigmask(t, temporary, a[3], a[4])) return e;
            return end_wait(t, temporary, poll_files(t, a[0], a[1], deadline));
        }
        case 78: {  // readlinkat
            std::string path;
            if (int64_t e = path_at(fd_arg(0), a[1], path)) return e;
            std::string target;
            if (!vfs().readlink(path, target)) {
                kstat st;
                if (int64_t e = stat_path(path, false, st)) return e;
                return -EINVAL_;
            }
            uint64_t n = std::min<uint64_t>(target.size(), a[3]);
            if (!guest_write(a[2], target.data(), n)) return -EFAULT_;
            return static_cast<int64_t>(n);
        }
        case 79: {  // newfstatat
            uint32_t flags = static_cast<uint32_t>(a[3]);
            kstat st;
            std::string path;
            if (int64_t e = path_at(fd_arg(0), a[1], path, (flags & AT_EMPTY_PATH_) != 0)) return e;
            std::string raw;
            guest_string(a[1], raw);
            if (raw.empty() && (flags & AT_EMPTY_PATH_)) {
                auto file = fds().get(fd_arg(0));
                if (!file) return -EBADF_;
                if (int64_t e = file->stat(st)) return e;
            } else if (int64_t e = stat_path(path, !(flags & AT_SYMLINK_NOFOLLOW_), st)) {
                TRACE("files", "stat %s -> %lld", path.c_str(), (long long)e);
                return e;
            }
            return guest_write(a[2], &st, sizeof st) ? 0 : -EFAULT_;
        }
        case 80: {  // fstat
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            kstat st;
            if (int64_t e = file->stat(st)) return e;
            return guest_write(a[1], &st, sizeof st) ? 0 : -EFAULT_;
        }
        case 81: return 0;  // sync
        case 82: case 83: {  // fsync, fdatasync
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            return file->sync();
        }
        case 84: return 0;  // sync_file_range
        case 85: {  // timerfd_create
            auto file = std::make_shared<TimerFile>(static_cast<int>(a[0]));
            if (a[1] & O_NONBLOCK_) file->status_flags |= O_NONBLOCK_;
            return fds().install(file, (a[1] & O_CLOEXEC_) != 0);
        }
        case 86: {  // timerfd_settime
            auto timer = std::dynamic_pointer_cast<TimerFile>(fds().get(fd_arg(0)));
            if (!timer) return -EINVAL_;
            kitimerspec value{}, old{};
            if (!guest_read(a[2], &value, sizeof value)) return -EFAULT_;
            timer->settime(static_cast<int>(a[1]), value, a[3] ? &old : nullptr);
            if (a[3]) guest_write(a[3], &old, sizeof old);
            return 0;
        }
        case 87: {  // timerfd_gettime
            auto timer = std::dynamic_pointer_cast<TimerFile>(fds().get(fd_arg(0)));
            if (!timer) return -EINVAL_;
            kitimerspec value{};
            timer->gettime(value);
            return guest_write(a[1], &value, sizeof value) ? 0 : -EFAULT_;
        }
        case 88: return attributes_changed(fd_arg(0), a[1]);  // utimensat
        case 19: {  // eventfd2
            auto file = std::make_shared<EventFile>(a[0] & 0xffffffffull, (a[1] & 1) != 0);
            if (a[1] & O_NONBLOCK_) file->status_flags |= O_NONBLOCK_;
            return fds().install(file, (a[1] & O_CLOEXEC_) != 0);
        }
        case 20: {  // epoll_create1
            std::shared_ptr<EpollFile> file = linux_epoll() ? std::make_shared<LinuxEpollFile>() : std::make_shared<EpollFile>();
            return fds().install(file, (a[0] & O_CLOEXEC_) != 0);
        }
        case 21: {  // epoll_ctl
            auto ep = std::dynamic_pointer_cast<EpollFile>(fds().get(fd_arg(0)));
            if (!ep) return -EINVAL_;
            kepoll_event event{};
            if (static_cast<int>(a[1]) != EPOLL_CTL_DEL_ && !guest_read(a[3], &event, sizeof event)) return -EFAULT_;
            return ep->ctl(static_cast<int>(a[1]), fd_arg(2), &event);
        }
        case 22: {  // epoll_pwait
            // Like Linux, the mask is checked (and installed) before the descriptor.
            TemporarySigmask<GuestThread> temporary(t);
            if (int64_t e = install_wait_sigmask(t, temporary, a[4], a[5])) return e;
            auto file = fds().get(fd_arg(0));
            auto ep = std::dynamic_pointer_cast<EpollFile>(file);
            if (!ep) return end_wait(t, temporary, file ? -EINVAL_ : -EBADF_);
            int timeout = static_cast<int>(a[3]);
            int64_t deadline = timeout < 0 ? 0 : timeout == 0 ? -1 : ticks_now() + static_cast<int64_t>(timeout) * ticks_per_second() / 1000;
            return end_wait(t, temporary, ep->wait(t, a[1], static_cast<int>(a[2]), deadline));
        }
        case 291: {  // statx
            std::string path;
            uint32_t flags = static_cast<uint32_t>(a[2]);
            if (int64_t e = path_at(fd_arg(0), a[1], path, (flags & AT_EMPTY_PATH_) != 0)) return e;
            kstat st;
            std::string raw;
            guest_string(a[1], raw);
            if (raw.empty() && (flags & AT_EMPTY_PATH_)) {
                auto file = fds().get(fd_arg(0));
                if (!file) return -EBADF_;
                if (int64_t e = file->stat(st)) return e;
            } else if (int64_t e = stat_path(path, !(flags & AT_SYMLINK_NOFOLLOW_), st)) {
                return e;
            }
            kstatx sx{};
            sx.stx_mask = 0x7ff;
            sx.stx_blksize = static_cast<uint32_t>(st.st_blksize);
            sx.stx_nlink = st.st_nlink;
            sx.stx_uid = st.st_uid;
            sx.stx_gid = st.st_gid;
            sx.stx_mode = static_cast<uint16_t>(st.st_mode);
            sx.stx_ino = st.st_ino;
            sx.stx_size = static_cast<uint64_t>(st.st_size);
            sx.stx_blocks = static_cast<uint64_t>(st.st_blocks);
            sx.stx_atime = {st.st_atime_sec, static_cast<uint32_t>(st.st_atime_nsec), 0};
            sx.stx_mtime = {st.st_mtime_sec, static_cast<uint32_t>(st.st_mtime_nsec), 0};
            sx.stx_ctime = {st.st_ctime_sec, static_cast<uint32_t>(st.st_ctime_nsec), 0};
            sx.stx_btime = sx.stx_ctime;
            sx.stx_dev_major = 253;
            sx.stx_dev_minor = 1;
            return guest_write(a[4], &sx, sizeof sx) ? 0 : -EFAULT_;
        }
        case 279: {  // memfd_create
            std::string name;
            guest_string(a[0], name, 256);
            os::File h;
            std::wstring host;
            if (int64_t error = os::file_temporary(h, host)) return error;
            auto file = std::make_shared<HostFile>(h, host, false, false);
            file->set_guest_path("/memfd:" + name + " (deleted)");
            file->status_flags = O_RDWR_;
            return fds().install(file, (a[1] & 1) != 0);
        }
        case 285: return -EXDEV_;  // copy_file_range: callers fall back to read/write
        case 436: {  // close_range
            uint32_t first = static_cast<uint32_t>(a[0]), last = static_cast<uint32_t>(a[1]);
            for (int fd : fds().list())
                if (static_cast<uint32_t>(fd) >= first && static_cast<uint32_t>(fd) <= last) {
                    if (a[2] & 4) fds().set_cloexec(fd, true);  // CLOSE_RANGE_CLOEXEC
                    else fds().close(fd);
                }
            return 0;
        }
        case 26: {  // inotify_init1
            std::shared_ptr<OpenFile> file;
            if (!watch::enabled()) file = std::make_shared<EventFile>(0, false);  // never reports changes
            else if (static_cast<uint32_t>(a[0]) & ~(O_NONBLOCK_ | O_CLOEXEC_)) return -EINVAL_;
            else file = watch::make_inotify();
            if (a[0] & O_NONBLOCK_) file->status_flags |= O_NONBLOCK_;
            return fds().install(file, (a[0] & O_CLOEXEC_) != 0);
        }
        case 27: {  // inotify_add_watch
            if (!watch::enabled()) return 1;
            auto file = fds().get(fd_arg(0));
            if (!file) return -EBADF_;
            std::string path;
            if (int64_t e = path_at(AT_FDCWD_, a[1], path)) return e;
            return watch::add(file, path, static_cast<uint32_t>(a[2]));
        }
        case 28: {  // inotify_rm_watch
            if (!watch::enabled()) return 0;
            auto file = fds().get(fd_arg(0));
            return file ? watch::remove(file, fd_arg(1)) : -EBADF_;
        }
        case 5: case 6: case 7: return -EOPNOTSUPP_;   // setxattr family
        case 8: case 9: case 10: return -ENODATA_;     // getxattr family
        case 11: case 12: case 13: return 0;           // listxattr family: none
        case 14: case 15: case 16: return -ENODATA_;   // removexattr family
        case 213: return 0;  // readahead
        case 223: return 0;  // fadvise64
        case 74: return -ENOSYS_;  // signalfd4
        default:
            handled = false;
            return 0;
    }
}

}  // namespace axrb
