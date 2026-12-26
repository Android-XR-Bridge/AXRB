// host_fs.h on macOS and Linux.

#include "host_fs.h"

#include "../linux.h"
#include "text.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <unistd.h>
#ifdef __APPLE__
#include <stdio.h>  // renamex_np
#endif

#include <algorithm>
#include <cstdlib>

namespace axrb::os {
using namespace linux_abi;

namespace {

int descriptor(File file) { return static_cast<int>(reinterpret_cast<intptr_t>(file)); }
File file_of(int descriptor) { return reinterpret_cast<File>(static_cast<intptr_t>(descriptor)); }

// Linux's numbers: macOS counts differently above 34.
int64_t linux_errno(int error) {
    switch (error) {
        case EPERM: return -EPERM_;
        case ENOENT: return -ENOENT_;
        case EINTR: return -EINTR_;
        case EBADF: return -EBADF_;
        case EAGAIN: return -EAGAIN_;
        case ENOMEM: return -ENOMEM_;
        case EACCES: return -EACCES_;
        case EFAULT: return -EFAULT_;
        case EBUSY: return -EACCES_;
        case EEXIST: return -EEXIST_;
        case EXDEV: return -EXDEV_;
        case ENOTDIR: return -ENOTDIR_;
        case EISDIR: return -EISDIR_;
        case EINVAL: return -EINVAL_;
        case EMFILE:
        case ENFILE: return -EMFILE_;
        case ESPIPE: return -ESPIPE_;
        case EROFS: return -EROFS_;
        case EPIPE: return -EPIPE_;
        case ENOSPC:
        case EDQUOT: return -ENOSPC_;
        case ENAMETOOLONG: return -ENAMETOOLONG_;
        case ENOTEMPTY: return -ENOTEMPTY_;
        case ELOOP: return -ELOOP_;
        default: return -EIO_;
    }
}

int64_t ns(const timespec& t) { return static_cast<int64_t>(t.tv_sec) * 1000000000 + t.tv_nsec; }

FileInfo info_of(const struct stat& st) {
    FileInfo info;
    info.directory = S_ISDIR(st.st_mode);
    info.size = static_cast<uint64_t>(st.st_size);
    info.links = static_cast<uint32_t>(st.st_nlink);
#ifdef __APPLE__
    info.modified_ns = ns(st.st_mtimespec);
    info.accessed_ns = ns(st.st_atimespec);
    info.created_ns = ns(st.st_birthtimespec);
#else
    info.modified_ns = ns(st.st_mtim);
    info.accessed_ns = ns(st.st_atim);
    info.created_ns = ns(st.st_ctim);
#endif
    return info;
}

// A chunk of a transfer: macOS refuses more than INT_MAX bytes in one call.
constexpr uint64_t kChunk = 64ull << 20;

ssize_t write_at(int fd, const void* data, size_t bytes, uint64_t offset) {
    if (offset != kFileEnd) return pwrite(fd, data, bytes, static_cast<off_t>(offset));
#ifdef RWF_APPEND
    const iovec part{const_cast<void*>(data), bytes};
    const ssize_t n = pwritev2(fd, &part, 1, 0, RWF_APPEND);
    if (n >= 0 || (errno != EOPNOTSUPP && errno != ENOSYS)) return n;
#endif
    // Without such a call another writer can still come in between.
    struct stat st{};
    return fstat(fd, &st) == 0 ? pwrite(fd, data, bytes, st.st_size) : -1;
}

}  // namespace

std::string native_path(const std::wstring& path) {
    std::string out = narrow(path);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

int64_t last_errno() { return linux_errno(errno); }

void set_file_read_ahead(bool) {}

int64_t file_open(const std::wstring& path, const OpenHow& how, File& out) {
    int flags = O_CLOEXEC | (how.write ? (how.read ? O_RDWR : O_WRONLY) : O_RDONLY);
    if (how.create && !how.directory) flags |= O_CREAT | (how.exclusive ? O_EXCL : 0);
    if (how.truncate && how.write) flags |= O_TRUNC;
    int fd;
    do fd = open(native_path(path).c_str(), flags, 0644);
    while (fd < 0 && errno == EINTR);
    out = file_of(fd);
    return fd < 0 ? last_errno() : 0;
}

void file_close(File file) { close(descriptor(file)); }

int64_t file_read(File file, void* buffer, uint64_t bytes, uint64_t offset) {
    uint64_t done = 0;
    while (done < bytes) {
        const ssize_t n = pread(descriptor(file), static_cast<uint8_t*>(buffer) + done, std::min(bytes - done, kChunk),
                                static_cast<off_t>(offset + done));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return done ? static_cast<int64_t>(done) : last_errno();
        if (n == 0) break;
        done += static_cast<uint64_t>(n);
    }
    return static_cast<int64_t>(done);
}

int64_t file_write(File file, const void* buffer, uint64_t bytes, uint64_t offset) {
    uint64_t done = 0;
    while (done < bytes) {
        const ssize_t n = write_at(descriptor(file), static_cast<const uint8_t*>(buffer) + done, std::min(bytes - done, kChunk),
                                   offset == kFileEnd ? offset : offset + done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return done ? static_cast<int64_t>(done) : last_errno();
        if (n == 0) break;
        done += static_cast<uint64_t>(n);
    }
    return static_cast<int64_t>(done);
}

int64_t file_size(File file) {
    struct stat st{};
    return fstat(descriptor(file), &st) == 0 ? static_cast<int64_t>(st.st_size) : 0;
}

int64_t file_resize(File file, uint64_t bytes) { return ftruncate(descriptor(file), static_cast<off_t>(bytes)) == 0 ? 0 : last_errno(); }
void file_sync(File file) { fsync(descriptor(file)); }

int64_t file_info(File file, FileInfo& out) {
    struct stat st{};
    if (fstat(descriptor(file), &st) != 0) return last_errno();
    out = info_of(st);
    return 0;
}

bool file_id(File file, FileId& out) {
    struct stat st{};
    if (fstat(descriptor(file), &st) != 0) return false;
    out = {static_cast<uint64_t>(st.st_dev), static_cast<uint64_t>(st.st_ino)};
    return true;
}

int64_t file_temporary(File& out, std::wstring& path) {
    std::string name = native_path(temporary_directory()) + "axrb-memfd-XXXXXX";
    const int fd = mkstemp(name.data());
    if (fd < 0) return -ENOMEM_;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    unlink(name.c_str());
    out = file_of(fd);
    path = widen(name);
    return 0;
}

int64_t file_until_exit(const std::wstring& path, File& out) {
    return file_open(path, {.read = true, .write = true, .create = true, .truncate = true}, out);
}

int64_t path_info(const std::wstring& path, FileInfo& out) {
    struct stat st{};
    if (stat(native_path(path).c_str(), &st) != 0) return last_errno();
    out = info_of(st);
    return 0;
}

bool path_exists(const std::wstring& path, bool* directory) {
    FileInfo info;
    if (path_info(path, info) != 0) return false;
    if (directory) *directory = info.directory;
    return true;
}

// stat() is the quick way.
int64_t quick_path_info(const std::wstring& path, FileInfo& out, bool* certain) {
    struct stat st{};
    const bool found = stat(native_path(path).c_str(), &st) == 0;
    const int64_t error = found ? 0 : last_errno();
    if (certain) *certain = found ? S_ISREG(st.st_mode) || S_ISDIR(st.st_mode) : error == -ENOENT_;
    if (found) out = info_of(st);
    return error;
}

bool quick_path_exists(const std::wstring& path, bool* directory) { return path_exists(path, directory); }

int64_t remove_file(const std::wstring& path) { return unlink(native_path(path).c_str()) == 0 ? 0 : last_errno(); }
int64_t remove_empty_directory(const std::wstring& path) { return rmdir(native_path(path).c_str()) == 0 ? 0 : last_errno(); }

int64_t rename_path(const std::wstring& from, const std::wstring& to, bool replace) {
    const std::string a = native_path(from), b = native_path(to);
    if (replace) return rename(a.c_str(), b.c_str()) == 0 ? 0 : last_errno();
#ifdef __APPLE__
    if (renamex_np(a.c_str(), b.c_str(), RENAME_EXCL) == 0) return 0;
#else
    if (renameat2(AT_FDCWD, a.c_str(), AT_FDCWD, b.c_str(), RENAME_NOREPLACE) == 0) return 0;
#endif
    // File systems without it: the caller has looked whether the target exists.
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOSYS) return last_errno();
    return rename(a.c_str(), b.c_str()) == 0 ? 0 : last_errno();
}

int64_t make_directory(const std::wstring& path) { return mkdir(native_path(path).c_str(), 0755) == 0 ? 0 : last_errno(); }

bool write_file_atomically(const std::wstring& temp, const std::wstring& target, const void* data, size_t size) {
    const std::string from = native_path(temp);
    const int fd = open(from.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    bool ok = true;
    for (size_t done = 0; ok && done < size;) {
        const ssize_t written = write(fd, static_cast<const char*>(data) + done, std::min<size_t>(size - done, 64u << 20));
        if (written < 0 && errno == EINTR) continue;
        ok = written > 0;
        if (ok) done += static_cast<size_t>(written);
    }
    ok = ok && fsync(fd) == 0;
    close(fd);
    ok = ok && rename(from.c_str(), native_path(target).c_str()) == 0;
    if (!ok) unlink(from.c_str());
    return ok;
}

bool read_file(const std::wstring& path, uint64_t limit, std::string& out) {
    const int fd = open(native_path(path).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && static_cast<uint64_t>(st.st_size) <= limit;
    if (ok) {
        out.resize(static_cast<size_t>(st.st_size));
        for (size_t done = 0; ok && done < out.size();) {
            const ssize_t got = read(fd, out.data() + done, std::min<size_t>(out.size() - done, 64u << 20));
            if (got < 0 && errno == EINTR) continue;
            ok = got > 0;
            if (ok) done += static_cast<size_t>(got);
        }
    }
    close(fd);
    return ok;
}

void make_directories(const std::wstring& path) {
    std::error_code ignored;
    std::filesystem::create_directories(fs_path(path), ignored);
}

void list_directory(const std::wstring& path, const std::function<void(const std::wstring&, bool)>& each) {
    const std::string dir = native_path(path);
    DIR* open = opendir(dir.c_str());
    if (!open) return;
    while (const dirent* entry = readdir(open)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        bool directory = entry->d_type == DT_DIR;
        if (entry->d_type == DT_UNKNOWN || entry->d_type == DT_LNK) {
            struct stat st{};
            directory = stat((dir + "/" + name).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
        }
        each(widen(name), directory);
    }
    closedir(open);
}

DiskSpace disk_space() {
    struct statvfs st{};
    if (statvfs(".", &st) != 0) return {};
    const uint64_t unit = st.f_frsize ? st.f_frsize : st.f_bsize;
    return {st.f_blocks * unit, st.f_bfree * unit, st.f_bavail * unit};
}

std::wstring full_path(const std::wstring& path) {
    std::error_code error;
    const std::filesystem::path full = std::filesystem::absolute(fs_path(path), error).lexically_normal();
    return error ? path : widen(full.string());
}

std::wstring temporary_directory() {
    // TMPDIR is the user's own folder on macOS.
    const char* dir = std::getenv("TMPDIR");
    std::string out = dir && *dir ? dir : "/tmp";
    if (out.back() != '/') out += '/';
    return widen(out);
}

std::FILE* open_stdio(const std::wstring& path, const char* mode) { return std::fopen(native_path(path).c_str(), mode); }

}  // namespace axrb::os
