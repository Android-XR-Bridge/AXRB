// stdio: FILE streams over file descriptors (and funopen callbacks), the
// printf/scanf family and temporary files.
//
// A guest FILE is a 152-byte object (bionic's sizeof(FILE)) in guest memory;
// the standard streams are the three entries of __sF, as old NDK code
// addresses them directly. The object holds a pointer to the host Stream.

#include "libc.h"

#include "../log.h"

#include <mutex>
#include <set>

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

constexpr size_t kFileSize = 152;
constexpr uint32_t kMagic = 0x41585246;  // "AXRF"

struct Stream {
    std::recursive_mutex lock;
    int fd = -1;
    bool readable = false, writable = false;
    bool append = false;  // writes go to the end of the file, wherever the position is
    bool eof = false, error = false;
    int buffering = 0;  // 0 full, 1 line, 2 none
    // Read buffer: [read_pos, read_end) of `buffer` is unread input.
    std::vector<uint8_t> buffer;
    size_t read_pos = 0, read_end = 0;
    std::string pending;  // buffered output
    std::vector<int> unread;  // ungetc stack
    // funopen
    uint64_t cookie = 0, read_fn = 0, write_fn = 0, seek_fn = 0, close_fn = 0;
    bool callbacks = false;
};

struct GuestFile {
    uint32_t magic;
    uint32_t reserved;
    Stream* stream;
    uint8_t rest[kFileSize - 16];
};
static_assert(sizeof(GuestFile) == kFileSize);

std::mutex g_streams_lock;
std::set<GuestFile*> g_streams;
uint64_t g_sF = 0;

Stream* stream_of(uint64_t file) {
    auto* f = reinterpret_cast<GuestFile*>(untag(file));
    if (!f || f->magic != kMagic) return nullptr;
    return f->stream;
}

GuestFile* new_file(Stream* stream, GuestFile* at = nullptr) {
    auto* f = at ? at : static_cast<GuestFile*>(gcalloc(1, sizeof(GuestFile)));
    f->magic = kMagic;
    f->stream = stream;
    std::lock_guard<std::mutex> held(g_streams_lock);
    g_streams.insert(f);
    return f;
}

// read or write for a stream. Interrupted by a signal whose handler has
// SA_RESTART it is made again behind the handler: the stream's function cannot
// be, part of its work is done.
int64_t stream_call(u64 nr, const Stream& s, u64 data, size_t n) {
    const u64 fd = static_cast<u64>(static_cast<i64>(s.fd));
    i64 r;
    while ((r = sys_raw(nr, fd, data, n)) == -EINTR_ && !host_call_in_jit() && restarts_after_signal(self(), nr, fd, 0, 0))
        deliver_signals_now(self());
    if (r >= 0) return r;
    set_errno(static_cast<int>(-r));
    return -1;
}

int64_t raw_write(Stream& s, const uint8_t* data, size_t n) {
    size_t done = 0;
    while (done < n) {
        int64_t r;
        if (s.callbacks) {
            if (!s.write_fn) return -1;
            r = static_cast<int32_t>(call_guest(self(), s.write_fn, {s.cookie, reinterpret_cast<u64>(data + done), n - done}));
        } else {
            r = stream_call(64, s, reinterpret_cast<u64>(data + done), n - done);
        }
        if (r <= 0) {
            s.error = true;
            return -1;
        }
        done += static_cast<size_t>(r);
    }
    return static_cast<int64_t>(done);
}

int64_t raw_read(Stream& s, uint8_t* data, size_t n) {
    if (s.callbacks) {
        if (!s.read_fn) return -1;
        return static_cast<int32_t>(call_guest(self(), s.read_fn, {s.cookie, reinterpret_cast<u64>(data), n}));
    }
    return stream_call(63, s, reinterpret_cast<u64>(data), n);
}

bool flush_locked(Stream& s) {
    if (s.pending.empty()) return true;
    std::string out;
    out.swap(s.pending);
    return raw_write(s, reinterpret_cast<const uint8_t*>(out.data()), out.size()) >= 0;
}

// Discards read-ahead before a seek or write, moving the descriptor back.
void drop_read_buffer(Stream& s) {
    const size_t unread = s.read_end - s.read_pos + s.unread.size();
    if (unread && !s.callbacks) sys(62, static_cast<u64>(static_cast<i64>(s.fd)), static_cast<u64>(-static_cast<int64_t>(unread)), 1);
    s.read_pos = s.read_end = 0;
    s.unread.clear();
}

size_t write_locked(Stream& s, const uint8_t* data, size_t n) {
    if (!s.writable) {
        s.error = true;
        set_errno(EBADF_);
        return 0;
    }
    if (s.read_end != s.read_pos || !s.unread.empty()) drop_read_buffer(s);
    if (s.buffering == 2) return raw_write(s, data, n) < 0 ? 0 : n;
    s.pending.append(reinterpret_cast<const char*>(data), n);
    if (s.pending.size() >= 8192 || (s.buffering == 1 && std::memchr(data, '\n', n))) {
        if (!flush_locked(s)) return 0;
    }
    return n;
}

bool fill_locked(Stream& s) {
    if (s.read_pos < s.read_end) return true;
    if (s.eof) return false;
    if (!s.pending.empty()) flush_locked(s);
    if (s.buffer.size() < 4096) s.buffer.resize(4096);
    const int64_t r = raw_read(s, s.buffer.data(), s.buffer.size());
    if (r <= 0) {
        if (r == 0) s.eof = true;
        else s.error = true;
        return false;
    }
    s.read_pos = 0;
    s.read_end = static_cast<size_t>(r);
    return true;
}

int getc_locked(Stream& s) {
    if (!s.unread.empty()) {
        const int c = s.unread.back();
        s.unread.pop_back();
        return c;
    }
    if (!s.readable) {
        s.error = true;
        return -1;
    }
    if (!fill_locked(s)) return -1;
    return s.buffer[s.read_pos++];
}

size_t read_locked(Stream& s, uint8_t* out, size_t n) {
    size_t done = 0;
    while (done < n && !s.unread.empty()) {
        out[done++] = static_cast<uint8_t>(s.unread.back());
        s.unread.pop_back();
    }
    while (done < n) {
        if (s.read_pos < s.read_end) {
            const size_t take = std::min(n - done, s.read_end - s.read_pos);
            std::memcpy(out + done, s.buffer.data() + s.read_pos, take);
            s.read_pos += take;
            done += take;
            continue;
        }
        if (s.eof || !s.readable) break;
        // Large reads go straight to the descriptor.
        if (n - done >= 4096) {
            if (!s.pending.empty()) flush_locked(s);
            const int64_t r = raw_read(s, out + done, n - done);
            if (r <= 0) {
                if (r == 0) s.eof = true;
                else s.error = true;
                break;
            }
            done += static_cast<size_t>(r);
            continue;
        }
        if (!fill_locked(s)) break;
    }
    return done;
}

bool parse_mode(const char* mode, int& flags, bool& readable, bool& writable, bool& append) {
    if (!mode) return false;
    readable = writable = append = false;
    switch (mode[0]) {
        case 'r': flags = O_RDONLY_; readable = true; break;
        case 'w': flags = O_WRONLY_ | O_CREAT_ | O_TRUNC_; writable = true; break;
        case 'a': flags = O_WRONLY_ | O_CREAT_ | O_APPEND_; writable = true; append = true; break;
        default: return false;
    }
    for (const char* p = mode + 1; *p; ++p) {
        if (*p == '+') {
            flags = (flags & ~O_ACCMODE_) | O_RDWR_;
            readable = writable = true;
        } else if (*p == 'e') {
            flags |= O_CLOEXEC_;
        } else if (*p == 'x') {
            flags |= O_EXCL_;
        }
    }
    return true;
}

uint64_t fdopen_(int fd, const char* mode) {
    int flags;
    bool r, w, a;
    if (!parse_mode(mode, flags, r, w, a)) {
        set_errno(EINVAL_);
        return 0;
    }
    const i64 has = sys(25, static_cast<u64>(static_cast<i64>(fd)), F_GETFL_);
    if (has < 0) return 0;
    if ((has & O_ACCMODE_) != O_RDWR_ && (has & O_ACCMODE_) != (flags & O_ACCMODE_)) {
        set_errno(EINVAL_);
        return 0;
    }
    // "a" makes the descriptor append. Its position stays, so "a+" reads from there.
    if (a && !(has & O_APPEND_) && sys(25, static_cast<u64>(static_cast<i64>(fd)), F_SETFL_, static_cast<u64>(has | O_APPEND_)) < 0) return 0;
    auto* s = new Stream();
    s->fd = fd;
    s->readable = r;
    s->writable = w;
    s->append = a || (has & O_APPEND_);
    return reinterpret_cast<uint64_t>(new_file(s));
}

uint64_t fopen_(const char* path, const char* mode) {
    int flags;
    bool r, w, a;
    if (!parse_mode(mode, flags, r, w, a)) {
        set_errno(EINVAL_);
        return 0;
    }
    const i64 fd = sys(56, static_cast<u64>(static_cast<i64>(AT_FDCWD_)), reinterpret_cast<u64>(path), static_cast<u64>(flags | O_LARGEFILE_), 0666);
    if (fd < 0) return 0;
    if (a) sys(62, static_cast<u64>(fd), 0, 2);  // "a+" reads from the end, too, and ftell says where that is
    return fdopen_(static_cast<int>(fd), mode);
}

int fflush_(uint64_t file);

int fclose_(uint64_t file) {
    auto* f = reinterpret_cast<GuestFile*>(untag(file));
    Stream* s = stream_of(file);
    if (!s) {
        set_errno(EBADF_);
        return -1;
    }
    int result = 0;
    {
        std::lock_guard<std::recursive_mutex> held(s->lock);
        if (!flush_locked(*s)) result = -1;
        if (s->callbacks) {
            if (s->close_fn && static_cast<int32_t>(call_guest(self(), s->close_fn, {s->cookie})) < 0) result = -1;
        } else if (s->fd >= 0 && sys(57, static_cast<u64>(static_cast<i64>(s->fd))) < 0) {
            result = -1;
        }
    }
    {
        std::lock_guard<std::mutex> held(g_streams_lock);
        g_streams.erase(f);
    }
    const bool standard = g_sF && reinterpret_cast<uint64_t>(f) >= g_sF && reinterpret_cast<uint64_t>(f) < g_sF + 3 * kFileSize;
    f->magic = 0;
    delete s;
    if (!standard) gfree(f);
    return result;
}

uint64_t freopen_(const char* path, const char* mode, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s) {
        set_errno(EBADF_);
        return 0;
    }
    int flags;
    bool r, w, a;
    if (!parse_mode(mode, flags, r, w, a)) {
        set_errno(EINVAL_);
        return 0;
    }
    std::lock_guard<std::recursive_mutex> held(s->lock);
    flush_locked(*s);
    // No path: the same file in another mode. What cannot be opened again (the console, a pipe) stays as it is.
    const std::string same = "/proc/self/fd/" + std::to_string(s->fd);
    if (!path) flags &= ~O_CREAT_;
    const i64 fd = sys(56, static_cast<u64>(static_cast<i64>(AT_FDCWD_)), reinterpret_cast<u64>(path ? path : same.c_str()), static_cast<u64>(flags | O_LARGEFILE_), 0666);
    if (fd < 0) return path ? 0 : file;
    if (a) sys(62, static_cast<u64>(fd), 0, 2);
    if (s->fd >= 0) {
        sys(24, static_cast<u64>(fd), static_cast<u64>(static_cast<i64>(s->fd)), 0);
        sys(57, static_cast<u64>(fd));
    } else {
        s->fd = static_cast<int>(fd);
    }
    s->readable = r;
    s->writable = w;
    s->append = a;
    s->eof = s->error = false;
    s->read_pos = s->read_end = 0;
    s->unread.clear();
    return file;
}

int fflush_(uint64_t file) {
    if (!file) {
        flush_all_streams();
        return 0;
    }
    Stream* s = stream_of(file);
    if (!s) {
        set_errno(EBADF_);
        return -1;
    }
    std::lock_guard<std::recursive_mutex> held(s->lock);
    return flush_locked(*s) ? 0 : -1;
}

size_t fwrite_(const void* data, size_t size, size_t count, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s || !size || !count) return 0;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    const size_t n = write_locked(*s, static_cast<const uint8_t*>(data), size * count);
    return n / size;
}
size_t fwrite_chk_(const void* data, size_t size, size_t count, uint64_t file, size_t) { return fwrite_(data, size, count, file); }

size_t fread_(void* out, size_t size, size_t count, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s || !size || !count) return 0;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    const size_t n = read_locked(*s, static_cast<uint8_t*>(out), size * count);
    return n / size;
}
size_t fread_chk_(void* out, size_t size, size_t count, uint64_t file, size_t) { return fread_(out, size, count, file); }

int fgetc_(uint64_t file) {
    Stream* s = stream_of(file);
    if (!s) return -1;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    return getc_locked(*s);
}
int getchar_() { return fgetc_(g_sF); }
int fputc_(int c, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s) return -1;
    const uint8_t byte = static_cast<uint8_t>(c);
    std::lock_guard<std::recursive_mutex> held(s->lock);
    return write_locked(*s, &byte, 1) == 1 ? byte : -1;
}
int putchar_(int c) { return fputc_(c, g_sF + kFileSize); }
int fputs_(const char* text, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s) return -1;
    const size_t n = std::strlen(text);
    std::lock_guard<std::recursive_mutex> held(s->lock);
    return write_locked(*s, reinterpret_cast<const uint8_t*>(text), n) == n ? 1 : -1;
}
int puts_(const char* text) {
    const uint64_t out = g_sF + kFileSize;
    if (fputs_(text, out) < 0) return -1;
    return fputc_('\n', out) < 0 ? -1 : 1;
}
char* fgets_(char* out, int size, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s || size <= 0) return nullptr;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    int n = 0;
    while (n < size - 1) {
        const int c = getc_locked(*s);
        if (c < 0) break;
        out[n++] = static_cast<char>(c);
        if (c == '\n') break;
    }
    if (!n) return nullptr;
    out[n] = 0;
    return out;
}
char* fgets_chk_(char* out, int size, uint64_t file, size_t) { return fgets_(out, size, file); }
int ungetc_(int c, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s || c < 0) return -1;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    s->unread.push_back(c & 0xff);
    s->eof = false;
    return c & 0xff;
}
int feof_(uint64_t file) {
    Stream* s = stream_of(file);
    return s && s->eof && s->unread.empty() && s->read_pos == s->read_end;
}
int ferror_(uint64_t file) {
    Stream* s = stream_of(file);
    return s && s->error;
}
void clearerr_(uint64_t file) {
    if (Stream* s = stream_of(file)) s->eof = s->error = false;
}
int fileno_(uint64_t file) {
    Stream* s = stream_of(file);
    if (!s) {
        set_errno(EBADF_);
        return -1;
    }
    return s->fd;
}

int64_t ftello_(uint64_t file) {
    Stream* s = stream_of(file);
    if (!s) {
        set_errno(EBADF_);
        return -1;
    }
    std::lock_guard<std::recursive_mutex> held(s->lock);
    if (s->callbacks) {
        if (!s->seek_fn) return -1;
        flush_locked(*s);
        const int64_t at = static_cast<int64_t>(call_guest(self(), s->seek_fn, {s->cookie, 0, 1}));
        return at - static_cast<int64_t>(s->read_end - s->read_pos + s->unread.size());
    }
    if (s->append) flush_locked(*s);
    const i64 at = sys(62, static_cast<u64>(static_cast<i64>(s->fd)), 0, 1);
    if (at < 0) return -1;
    return at + static_cast<int64_t>(s->pending.size()) - static_cast<int64_t>(s->read_end - s->read_pos + s->unread.size());
}
int64_t ftell_(uint64_t file) { return ftello_(file); }
int fseeko_(uint64_t file, int64_t offset, int whence) {
    Stream* s = stream_of(file);
    if (!s) {
        set_errno(EBADF_);
        return -1;
    }
    std::lock_guard<std::recursive_mutex> held(s->lock);
    if (whence == 1) offset = ftello_(file) + offset, whence = 0;
    flush_locked(*s);
    s->read_pos = s->read_end = 0;
    s->unread.clear();
    s->eof = false;
    if (s->callbacks) {
        if (!s->seek_fn) return -1;
        return static_cast<int64_t>(call_guest(self(), s->seek_fn, {s->cookie, static_cast<u64>(offset), static_cast<u64>(whence)})) < 0 ? -1 : 0;
    }
    return sys(62, static_cast<u64>(static_cast<i64>(s->fd)), static_cast<u64>(offset), static_cast<u64>(whence)) < 0 ? -1 : 0;
}
int fseek_(uint64_t file, int64_t offset, int whence) { return fseeko_(file, offset, whence); }
void rewind_(uint64_t file) {
    fseeko_(file, 0, 0);
    clearerr_(file);
}
int fgetpos_(uint64_t file, int64_t* pos) {
    const int64_t at = ftello_(file);
    if (at < 0) return -1;
    *pos = at;
    return 0;
}
int fsetpos_(uint64_t file, const int64_t* pos) { return fseeko_(file, *pos, 0); }

int setvbuf_(uint64_t file, u64, int mode, size_t) {
    Stream* s = stream_of(file);
    if (!s) return -1;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    s->buffering = mode == 2 ? 2 : mode == 1 ? 1 : 0;  // _IONBF 2, _IOLBF 1, _IOFBF 0
    return 0;
}
void setbuf_(uint64_t file, u64 buffer) { setvbuf_(file, buffer, buffer ? 0 : 2, 0); }
void setbuffer_(uint64_t file, u64 buffer, size_t) { setvbuf_(file, buffer, buffer ? 0 : 2, 0); }
int setlinebuf_(uint64_t file) { return setvbuf_(file, 0, 1, 0); }
int fpurge_(uint64_t file) {
    Stream* s = stream_of(file);
    if (!s) return -1;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    s->pending.clear();
    s->read_pos = s->read_end = 0;
    s->unread.clear();
    return 0;
}
void flockfile_(uint64_t file) {
    if (Stream* s = stream_of(file)) s->lock.lock();
}
int ftrylockfile_(uint64_t file) {
    Stream* s = stream_of(file);
    return s && s->lock.try_lock() ? 0 : -1;
}
void funlockfile_(uint64_t file) {
    if (Stream* s = stream_of(file)) s->lock.unlock();
}
int fwide_(uint64_t, int mode) { return mode; }

uint64_t funopen_(u64 cookie, u64 read_fn, u64 write_fn, u64 seek_fn, u64 close_fn) {
    if (!read_fn && !write_fn) {
        set_errno(EINVAL_);
        return 0;
    }
    auto* s = new Stream();
    s->callbacks = true;
    s->cookie = cookie;
    s->read_fn = read_fn;
    s->write_fn = write_fn;
    s->seek_fn = seek_fn;
    s->close_fn = close_fn;
    s->readable = read_fn != 0;
    s->writable = write_fn != 0;
    return reinterpret_cast<uint64_t>(new_file(s));
}

int64_t getdelim_(char** line, size_t* capacity, int delim, uint64_t file) {
    Stream* s = stream_of(file);
    if (!s || !line || !capacity) {
        set_errno(EINVAL_);
        return -1;
    }
    std::lock_guard<std::recursive_mutex> held(s->lock);
    std::string text;
    for (;;) {
        const int c = getc_locked(*s);
        if (c < 0) break;
        text += static_cast<char>(c);
        if (c == delim) break;
    }
    if (text.empty()) return -1;
    if (!*line || *capacity < text.size() + 1) {
        const size_t want = text.size() + 1 < 120 ? 120 : text.size() + 1;
        char* grown = static_cast<char*>(grealloc(*line, want));
        if (!grown) {
            set_errno(ENOMEM_);
            return -1;
        }
        *line = grown;
        *capacity = want;
    }
    std::memcpy(*line, text.data(), text.size());
    (*line)[text.size()] = 0;
    return static_cast<int64_t>(text.size());
}
int64_t getline_(char** line, size_t* capacity, uint64_t file) { return getdelim_(line, capacity, '\n', file); }

// --- formatted output ----------------------------------------------------------

int write_formatted(uint64_t file, const std::string& text) {
    Stream* s = stream_of(file);
    if (!s) {
        set_errno(EBADF_);
        return -1;
    }
    std::lock_guard<std::recursive_mutex> held(s->lock);
    return write_locked(*s, reinterpret_cast<const uint8_t*>(text.data()), text.size()) == text.size()
               ? static_cast<int>(text.size())
               : -1;
}
int fprintf_(uint64_t file, const char* fmt, VarArgs& args) { return write_formatted(file, format(fmt, args)); }
int printf_(const char* fmt, VarArgs& args) { return write_formatted(g_sF + kFileSize, format(fmt, args)); }
int vfprintf_(uint64_t file, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return write_formatted(file, format(fmt, args));
}
int vprintf_(const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return write_formatted(g_sF + kFileSize, format(fmt, args));
}
int dprintf_(int fd, const char* fmt, VarArgs& args) {
    const std::string text = format(fmt, args);
    return static_cast<int>(sys(64, static_cast<u64>(static_cast<i64>(fd)), reinterpret_cast<u64>(text.data()), text.size()));
}
int vdprintf_(int fd, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    const std::string text = format(fmt, args);
    return static_cast<int>(sys(64, static_cast<u64>(static_cast<i64>(fd)), reinterpret_cast<u64>(text.data()), text.size()));
}

int store(char* out, size_t size, const std::string& text) {
    if (size) {
        const size_t n = std::min(size - 1, text.size());
        std::memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return static_cast<int>(text.size());
}
int sprintf_(char* out, const char* fmt, VarArgs& args) { return store(out, SIZE_MAX, format(fmt, args)); }
int snprintf_(char* out, size_t size, const char* fmt, VarArgs& args) { return store(out, size, format(fmt, args)); }
int vsprintf_(char* out, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return store(out, SIZE_MAX, format(fmt, args));
}
int vsnprintf_(char* out, size_t size, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return store(out, size, format(fmt, args));
}
int sprintf_chk_(char* out, int, size_t, const char* fmt, VarArgs& args) { return store(out, SIZE_MAX, format(fmt, args)); }
int snprintf_chk_(char* out, size_t size, int, size_t, const char* fmt, VarArgs& args) { return store(out, size, format(fmt, args)); }
int vsprintf_chk_(char* out, int, size_t, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return store(out, SIZE_MAX, format(fmt, args));
}
int vsnprintf_chk_(char* out, size_t size, int, size_t, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return store(out, size, format(fmt, args));
}
int asprintf_(char** out, const char* fmt, VarArgs& args) {
    const std::string text = format(fmt, args);
    *out = static_cast<char*>(gmalloc(text.size() + 1));
    std::memcpy(*out, text.c_str(), text.size() + 1);
    return static_cast<int>(text.size());
}
int vasprintf_(char** out, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    const std::string text = format(fmt, args);
    *out = static_cast<char*>(gmalloc(text.size() + 1));
    std::memcpy(*out, text.c_str(), text.size() + 1);
    return static_cast<int>(text.size());
}

// --- formatted input -----------------------------------------------------------

int sscanf_(const char* input, const char* fmt, VarArgs& args) { return scan(input, fmt, args); }
int vsscanf_(const char* input, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return scan(input, fmt, args);
}
// The characters of a locked stream, for scan(). The stream itself moves on
// when the piece that was lent to scan() is settled.
class LockedStream final : public ScanInput {
public:
    explicit LockedStream(Stream& s) : s_(s) {}
    ~LockedStream() { settle(); }
    void give_back(std::string_view text) override {
        settle();
        for (size_t i = text.size(); i; --i) s_.unread.push_back(static_cast<uint8_t>(text[i - 1]));
        s_.eof = false;  // as ungetc
    }
    void fail() override { s_.error = true; }

private:
    bool more() override {
        settle();
        if (!s_.unread.empty()) {
            last_ = s_.unread.back();
            at_ = &last_, end_ = at_ + 1;
            return true;
        }
        if (!s_.readable) s_.error = true;
        if (!s_.readable || !fill_locked(s_)) return false;
        at_ = s_.buffer.data() + s_.read_pos, end_ = s_.buffer.data() + s_.read_end;
        return true;
    }
    void settle() {
        if (end_ == &last_ + 1) {
            if (at_ == end_) s_.unread.pop_back();
        } else if (end_) {
            s_.read_pos = static_cast<size_t>(at_ - s_.buffer.data());
        }
        at_ = end_ = nullptr;
    }

    Stream& s_;
    uint8_t last_ = 0;  // the piece, where it is a character given back
};
int scan_stream(uint64_t file, const char* fmt, ArgSource& args) {
    Stream* s = stream_of(file);
    if (!s) return -1;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    if (!old_scanf()) {
        LockedStream stream(*s);
        return scan(stream, fmt, args);
    }
    // One line at a time: numbers in the lines after it are not found.
    std::string line;
    for (;;) {
        const int c = getc_locked(*s);
        if (c < 0) break;
        line += static_cast<char>(c);
        if (c == '\n') break;
    }
    if (line.empty()) return -1;
    size_t consumed = 0;
    const int r = scan(line.c_str(), fmt, args, &consumed);
    for (size_t i = line.size(); i > consumed; --i) s->unread.push_back(static_cast<uint8_t>(line[i - 1]));
    return r;
}
int fscanf_(uint64_t file, const char* fmt, VarArgs& args) { return scan_stream(file, fmt, args); }
int vfscanf_(uint64_t file, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return scan_stream(file, fmt, args);
}
int scanf_(const char* fmt, VarArgs& args) { return scan_stream(g_sF, fmt, args); }

// --- stdio_ext.h ---------------------------------------------------------------

template <class F>
int about_stream(uint64_t file, F f) {
    Stream* s = stream_of(file);
    if (!s) return 0;
    std::lock_guard<std::recursive_mutex> held(s->lock);
    return f(*s);
}
uint64_t fbufsize_(uint64_t file) { return static_cast<uint64_t>(about_stream(file, [](Stream& s) { return s.buffering == 2 ? 1 : 8192; })); }
int flbf_(uint64_t file) { return about_stream(file, [](Stream& s) { return s.buffering == 1; }); }
uint64_t fpending_(uint64_t file) {
    return static_cast<uint64_t>(about_stream(file, [](Stream& s) { return static_cast<int>(s.pending.size()); }));
}
int freadable_(uint64_t file) { return about_stream(file, [](Stream& s) { return s.readable; }); }
int fwritable_(uint64_t file) { return about_stream(file, [](Stream& s) { return s.writable; }); }
int freading_(uint64_t file) { return about_stream(file, [](Stream& s) { return !s.writable || s.read_pos < s.read_end; }); }
int fwriting_(uint64_t file) { return about_stream(file, [](Stream& s) { return !s.readable || !s.pending.empty(); }); }
void fseterr_(uint64_t file) { about_stream(file, [](Stream& s) { return s.error = true; }); }
int fsetlocking_(uint64_t, int) { return 1; }  // FSETLOCKING_INTERNAL
void flushlbf_() { flush_all_streams(); }

// --- misc ------------------------------------------------------------------------

void perror_(const char* prefix) {
    const std::string text = (prefix && *prefix ? std::string(prefix) + ": " : std::string()) + error_string(get_errno()) + "\n";
    write_formatted(g_sF + 2 * kFileSize, text);
}

int make_temp(char* tmpl, int suffix, bool directory, int flags) {
    const size_t n = std::strlen(tmpl);
    if (n < static_cast<size_t>(6 + suffix)) {
        set_errno(EINVAL_);
        return -1;
    }
    char* x = tmpl + n - suffix - 6;
    if (std::memcmp(x, "XXXXXX", 6) != 0) {
        set_errno(EINVAL_);
        return -1;
    }
    static const char chars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (int attempt = 0; attempt < 100; ++attempt) {
        uint8_t random[6];
        os::random_bytes(random, 6);
        for (int i = 0; i < 6; ++i) x[i] = chars[random[i] % 62];
        i64 r;
        if (directory) r = sys_raw(34, static_cast<u64>(static_cast<i64>(AT_FDCWD_)), reinterpret_cast<u64>(tmpl), 0700);
        else r = sys_raw(56, static_cast<u64>(static_cast<i64>(AT_FDCWD_)), reinterpret_cast<u64>(tmpl),
                         static_cast<u64>(O_RDWR_ | O_CREAT_ | O_EXCL_ | flags), 0600);
        if (r >= 0) return directory ? 0 : static_cast<int>(r);
        if (r != -EEXIST_) {
            set_errno(static_cast<int>(-r));
            return -1;
        }
    }
    set_errno(EEXIST_);
    return -1;
}
int mkstemp_(char* t) { return make_temp(t, 0, false, 0); }
int mkstemp64_(char* t) { return make_temp(t, 0, false, 0); }
int mkostemp_(char* t, int flags) { return make_temp(t, 0, false, flags); }
int mkstemps_(char* t, int suffix) { return make_temp(t, suffix, false, 0); }
char* mkdtemp_(char* t) { return make_temp(t, 0, true, 0) == 0 ? t : nullptr; }
char* mktemp_(char* t) {
    const int fd = make_temp(t, 0, false, 0);
    if (fd < 0) return nullptr;
    sys(57, static_cast<u64>(fd));
    sys(35, static_cast<u64>(static_cast<i64>(AT_FDCWD_)), reinterpret_cast<u64>(t), 0);
    return t;
}
uint64_t tmpfile_() {
    char name[] = "/data/local/tmp/tmp.XXXXXX";
    const int fd = make_temp(name, 0, false, 0);
    if (fd < 0) return 0;
    sys(35, static_cast<u64>(static_cast<i64>(AT_FDCWD_)), reinterpret_cast<u64>(name), 0);
    return fdopen_(fd, "w+");
}

}  // namespace

void flush_all_streams() {
    std::vector<GuestFile*> files;
    {
        std::lock_guard<std::mutex> held(g_streams_lock);
        files.assign(g_streams.begin(), g_streams.end());
    }
    for (GuestFile* f : files) {
        if (f->magic != kMagic) continue;
        std::lock_guard<std::recursive_mutex> held(f->stream->lock);
        flush_locked(*f->stream);
    }
}

void register_libc_stdio(HostLibrary& lib) {
    // The standard streams: __sF[0..2], and stdin/stdout/stderr pointing at them.
    g_sF = lib.data("__sF", 3 * kFileSize, 16);
    for (int i = 0; i < 3; ++i) {
        auto* s = new Stream();
        s->fd = i;
        s->readable = i == 0;
        s->writable = i != 0;
        s->buffering = i == 0 ? 0 : i == 1 ? 1 : 2;
        new_file(s, reinterpret_cast<GuestFile*>(g_sF + i * kFileSize));
    }
    *reinterpret_cast<uint64_t*>(lib.data("stdin", 8, 8)) = g_sF;
    *reinterpret_cast<uint64_t*>(lib.data("stdout", 8, 8)) = g_sF + kFileSize;
    *reinterpret_cast<uint64_t*>(lib.data("stderr", 8, 8)) = g_sF + 2 * kFileSize;

    constexpr auto R = HostCallMode::RunLoop;  // funopen streams call guest code
    lib.fn<&fopen_>("fopen");
    lib.fn<&fopen_>("fopen64");
    lib.fn<&fdopen_>("fdopen");
    lib.fn<&freopen_>("freopen", R);
    lib.fn<&freopen_>("freopen64", R);
    lib.fn<&fclose_>("fclose", R);
    lib.fn<&fflush_>("fflush", R);
    lib.fn<&fflush_>("fflush_unlocked", R);
    lib.fn<&fwrite_>("fwrite", R);
    lib.fn<&fwrite_>("fwrite_unlocked", R);
    lib.fn<&fwrite_chk_>("__fwrite_chk", R);
    lib.fn<&fread_>("fread", R);
    lib.fn<&fread_>("fread_unlocked", R);
    lib.fn<&fread_chk_>("__fread_chk", R);
    lib.fn<&fgetc_>("fgetc", R);
    lib.fn<&fgetc_>("getc", R);
    lib.fn<&fgetc_>("getc_unlocked", R);
    lib.fn<&fgetc_>("fgetc_unlocked", R);
    lib.fn<&getchar_>("getchar", R);
    lib.fn<&getchar_>("getchar_unlocked", R);
    lib.fn<&fputc_>("fputc", R);
    lib.fn<&fputc_>("putc", R);
    lib.fn<&fputc_>("putc_unlocked", R);
    lib.fn<&fputc_>("fputc_unlocked", R);
    lib.fn<&putchar_>("putchar", R);
    lib.fn<&putchar_>("putchar_unlocked", R);
    lib.fn<&fputs_>("fputs", R);
    lib.fn<&fputs_>("fputs_unlocked", R);
    lib.fn<&puts_>("puts", R);
    lib.fn<&fgets_>("fgets", R);
    lib.fn<&fgets_>("fgets_unlocked", R);
    lib.fn<&fgets_chk_>("__fgets_chk", R);
    lib.fn<&ungetc_>("ungetc");
    lib.fn<&feof_>("feof");
    lib.fn<&feof_>("feof_unlocked");
    lib.fn<&ferror_>("ferror");
    lib.fn<&ferror_>("ferror_unlocked");
    lib.fn<&clearerr_>("clearerr");
    lib.fn<&clearerr_>("clearerr_unlocked");
    lib.fn<&fileno_>("fileno");
    lib.fn<&fileno_>("fileno_unlocked");
    lib.fn<&ftell_>("ftell", R);
    lib.fn<&ftello_>("ftello", R);
    lib.fn<&ftello_>("ftello64", R);
    lib.fn<&fseek_>("fseek", R);
    lib.fn<&fseeko_>("fseeko", R);
    lib.fn<&fseeko_>("fseeko64", R);
    lib.fn<&rewind_>("rewind", R);
    lib.fn<&fgetpos_>("fgetpos", R);
    lib.fn<&fgetpos_>("fgetpos64", R);
    lib.fn<&fsetpos_>("fsetpos", R);
    lib.fn<&fsetpos_>("fsetpos64", R);
    lib.fn<&setvbuf_>("setvbuf");
    lib.fn<&setbuf_>("setbuf");
    lib.fn<&setbuffer_>("setbuffer");
    lib.fn<&setlinebuf_>("setlinebuf");
    lib.fn<&fpurge_>("fpurge");
    lib.fn<&fpurge_>("__fpurge");
    lib.fn<&flockfile_>("flockfile");
    lib.fn<&ftrylockfile_>("ftrylockfile");
    lib.fn<&funlockfile_>("funlockfile");
    lib.fn<&fwide_>("fwide");
    lib.fn<&funopen_>("funopen");
    lib.fn<&funopen_>("funopen64");
    lib.fn<&getdelim_>("getdelim", R);
    lib.fn<&getline_>("getline", R);
    lib.fn<&fprintf_>("fprintf", R);
    lib.fn<&printf_>("printf", R);
    lib.fn<&vfprintf_>("vfprintf", R);
    lib.fn<&vprintf_>("vprintf", R);
    lib.fn<&dprintf_>("dprintf");
    lib.fn<&vdprintf_>("vdprintf");
    lib.fn<&sprintf_>("sprintf");
    lib.fn<&snprintf_>("snprintf");
    lib.fn<&vsprintf_>("vsprintf");
    lib.fn<&vsnprintf_>("vsnprintf");
    lib.fn<&sprintf_chk_>("__sprintf_chk");
    lib.fn<&snprintf_chk_>("__snprintf_chk");
    lib.fn<&vsprintf_chk_>("__vsprintf_chk");
    lib.fn<&vsnprintf_chk_>("__vsnprintf_chk");
    lib.fn<&asprintf_>("asprintf");
    lib.fn<&vasprintf_>("vasprintf");
    lib.fn<&sscanf_>("sscanf");
    lib.fn<&vsscanf_>("vsscanf");
    lib.fn<&fscanf_>("fscanf", R);
    lib.fn<&vfscanf_>("vfscanf", R);
    lib.fn<&scanf_>("scanf", R);
    lib.fn<&perror_>("perror", R);
    lib.fn<&fbufsize_>("__fbufsize");
    lib.fn<&flbf_>("__flbf");
    lib.fn<&fpending_>("__fpending");
    lib.fn<&freadable_>("__freadable");
    lib.fn<&fwritable_>("__fwritable");
    lib.fn<&freading_>("__freading");
    lib.fn<&fwriting_>("__fwriting");
    lib.fn<&fseterr_>("__fseterr");
    lib.fn<&fsetlocking_>("__fsetlocking");
    lib.fn<&flushlbf_>("_flushlbf", R);
    lib.fn<&mkstemp_>("mkstemp");
    lib.fn<&mkstemp64_>("mkstemp64");
    lib.fn<&mkostemp_>("mkostemp");
    lib.fn<&mkstemps_>("mkstemps");
    lib.fn<&mkdtemp_>("mkdtemp");
    lib.fn<&mktemp_>("mktemp");
    lib.fn<&tmpfile_>("tmpfile");
    lib.fn<&tmpfile_>("tmpfile64");
}

}  // namespace axrb::hle::libc
