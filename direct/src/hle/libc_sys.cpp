// System-call wrappers of libc (unistd, fcntl, stat, dirent, xattr, ...):
// they forward to AXRB's Linux system-call layer with the same arguments the
// guest's bionic would have used, so structure layouts are the kernel's.

#include "libc.h"

#include "../cpu.h"

#include "../files.h"
#include "../log.h"
#include "../vfs.h"

#include <algorithm>

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

constexpr u64 kAtFdcwd = static_cast<u64>(static_cast<i64>(AT_FDCWD_));

}  // namespace

i64 statfs_error(u64 number, u64 subject) {
    // Parts of an Android device that exist there for every app, but not here or not whole.
    constexpr const char* kDeviceOnly[] = {"/apex", "/cache", "/data/user", "/mnt", "/odm", "/product",
                                           "/storage/self", "/system", "/system_ext", "/vendor"};
    if (number == 44) return std::min<i64>(sys_raw(25, subject, F_GETFD_), 0);
    kstat st;
    const i64 found = sys_raw(79, kAtFdcwd, subject, reinterpret_cast<u64>(&st), 0);
    if (found != -ENOENT_) return found;
    const char* const path = reinterpret_cast<const char*>(subject);
    const bool device_only = std::any_of(std::begin(kDeviceOnly), std::end(kDeviceOnly), [&](const char* folder) {
        const size_t n = std::strlen(folder);
        return !std::strncmp(path, folder, n) && (!path[n] || path[n] == '/');
    });
    return device_only ? 0 : found;
}

namespace {

int open_(u64 path, int flags, VarArgs& rest) {
    const u64 mode = (flags & O_CREAT_) || (flags & O_TMPFILE_) == O_TMPFILE_ ? rest.next_int() : 0;
    return static_cast<int>(sys(56, kAtFdcwd, path, static_cast<u64>(flags | O_LARGEFILE_), mode));
}
int open_2_(u64 path, int flags) { return static_cast<int>(sys(56, kAtFdcwd, path, static_cast<u64>(flags | O_LARGEFILE_), 0)); }
int openat_(int dirfd, u64 path, int flags, VarArgs& rest) {
    const u64 mode = (flags & O_CREAT_) || (flags & O_TMPFILE_) == O_TMPFILE_ ? rest.next_int() : 0;
    return static_cast<int>(sys(56, static_cast<u64>(static_cast<i64>(dirfd)), path, static_cast<u64>(flags | O_LARGEFILE_), mode));
}
int creat_(u64 path, u64 mode) { return static_cast<int>(sys(56, kAtFdcwd, path, O_CREAT_ | O_WRONLY_ | O_TRUNC_, mode)); }
int fcntl_(int fd, int cmd, VarArgs& rest) {
    return static_cast<int>(sys(25, static_cast<u64>(static_cast<i64>(fd)), static_cast<u64>(cmd), rest.next_int()));
}
int ioctl_(int fd, int request, VarArgs& rest) {
    return static_cast<int>(sys(29, static_cast<u64>(static_cast<i64>(fd)), static_cast<u64>(static_cast<uint32_t>(request)), rest.next_int()));
}
int stat_(u64 path, u64 buf) { return static_cast<int>(sys(79, kAtFdcwd, path, buf, 0)); }
int lstat_(u64 path, u64 buf) { return static_cast<int>(sys(79, kAtFdcwd, path, buf, AT_SYMLINK_NOFOLLOW_)); }
int access_(u64 path, int mode) { return static_cast<int>(sys(48, kAtFdcwd, path, static_cast<u64>(mode), 0)); }
int mkdir_(u64 path, u64 mode) { return static_cast<int>(sys(34, kAtFdcwd, path, mode)); }
int unlink_(u64 path) { return static_cast<int>(sys(35, kAtFdcwd, path, 0)); }
int rmdir_(u64 path) { return static_cast<int>(sys(35, kAtFdcwd, path, AT_REMOVEDIR_)); }
int remove_(u64 path) {
    const i64 r = sys_raw(35, kAtFdcwd, path, 0);
    if (r == -EISDIR_) return static_cast<int>(sys(35, kAtFdcwd, path, AT_REMOVEDIR_));
    if (r < 0) {
        set_errno(static_cast<int>(-r));
        return -1;
    }
    return 0;
}
int rename_(u64 from, u64 to) { return static_cast<int>(sys(38, kAtFdcwd, from, kAtFdcwd, to)); }
int link_(u64 from, u64 to) { return static_cast<int>(sys(37, kAtFdcwd, from, kAtFdcwd, to, 0)); }
int symlink_(u64 target, u64 path) { return static_cast<int>(sys(36, target, kAtFdcwd, path)); }
i64 readlink_(u64 path, u64 buf, u64 size) { return sys(78, kAtFdcwd, path, buf, size); }
int chmod_(u64 path, u64 mode) { return static_cast<int>(sys(53, kAtFdcwd, path, mode)); }
int chown_(u64 path, u64 uid, u64 gid) { return static_cast<int>(sys(54, kAtFdcwd, path, uid, gid, 0)); }
int lchown_(u64 path, u64 uid, u64 gid) { return static_cast<int>(sys(54, kAtFdcwd, path, uid, gid, AT_SYMLINK_NOFOLLOW_)); }
int mkfifo_(u64 path, u64 mode) { return static_cast<int>(sys(33, kAtFdcwd, path, mode | S_IFIFO_, 0)); }
int mknod_(u64 path, u64 mode, u64 dev) { return static_cast<int>(sys(33, kAtFdcwd, path, mode, dev)); }
int pipe_(u64 fds) { return static_cast<int>(sys(59, fds, 0)); }
int dup2_(int from, int to) {
    if (from == to) return sys(25, static_cast<u64>(static_cast<i64>(from)), F_GETFD_) < 0 ? -1 : to;
    return static_cast<int>(sys(24, static_cast<u64>(static_cast<i64>(from)), static_cast<u64>(static_cast<i64>(to)), 0));
}
int futimens_(int fd, u64 times) { return static_cast<int>(sys(88, static_cast<u64>(static_cast<i64>(fd)), 0, times, 0)); }
int utimes_(u64 path, u64 tv) {
    // struct timeval[2] -> struct timespec[2]
    if (!tv) return static_cast<int>(sys(88, kAtFdcwd, path, 0, 0));
    const int64_t* t = reinterpret_cast<const int64_t*>(tv);
    int64_t ts[4] = {t[0], t[1] * 1000, t[2], t[3] * 1000};
    return static_cast<int>(sys(88, kAtFdcwd, path, reinterpret_cast<u64>(ts), 0));
}
int utime_(u64 path, u64 times) {
    if (!times) return static_cast<int>(sys(88, kAtFdcwd, path, 0, 0));
    const int64_t* t = reinterpret_cast<const int64_t*>(times);  // actime, modtime
    int64_t ts[4] = {t[0], 0, t[1], 0};
    return static_cast<int>(sys(88, kAtFdcwd, path, reinterpret_cast<u64>(ts), 0));
}
int isatty_(int fd) {
    uint8_t termios[60];
    if (sys_raw(29, static_cast<u64>(static_cast<i64>(fd)), TCGETS_, reinterpret_cast<u64>(termios)) == 0) return 1;
    set_errno(ENOTTY_);
    return 0;
}
int tcgetattr_(int fd, u64 termios) { return static_cast<int>(sys(29, static_cast<u64>(static_cast<i64>(fd)), TCGETS_, termios)); }
int tcsetattr_(int fd, int, u64 termios) { return static_cast<int>(sys(29, static_cast<u64>(static_cast<i64>(fd)), 0x5402, termios)); }
int ttyname_r_(int, u64, u64) { return ENOTTY_; }
u64 getcwd_(u64 buf, u64 size) {
    bool allocated = false;
    if (!buf) {
        size = size ? size : 4096;
        buf = reinterpret_cast<u64>(gmalloc(size));
        allocated = true;
    }
    if (sys(17, buf, size) < 0) {
        if (allocated) gfree(reinterpret_cast<void*>(buf));
        return 0;
    }
    return buf;
}

u64 realpath_(const char* path, char* resolved) {
    if (!path) {
        set_errno(EINVAL_);
        return 0;
    }
    if (!*path) {
        set_errno(ENOENT_);
        return 0;
    }
    Resolved out;
    const std::string absolute = Vfs::normalize(process().cwd, path);
    const int r = vfs().resolve(absolute, true, out);
    if (r < 0 || out.kind == Resolved::None) {
        set_errno(r < 0 ? -r : ENOENT_);
        return 0;
    }
    if (out.kind == Resolved::Host && !os::path_exists(out.host)) {
        set_errno(ENOENT_);
        return 0;
    }
    std::string result = out.guest.empty() ? "/" : out.guest;
    if (result.size() >= 4096) {
        set_errno(ENAMETOOLONG_);
        return 0;
    }
    if (!resolved) resolved = static_cast<char*>(gmalloc(4096));
    std::memcpy(resolved, result.c_str(), result.size() + 1);
    return reinterpret_cast<u64>(resolved);
}

// --- dirent ----------------------------------------------------------------

struct Dir {
    int fd;
    int pad;
    uint64_t position;  // bytes consumed in buffer
    uint64_t length;    // bytes in buffer
    int64_t offset;     // d_off of the last entry returned (telldir)
    uint8_t buffer[8192];
};

u64 fdopendir_(int fd) {
    auto* dir = static_cast<Dir*>(gcalloc(1, sizeof(Dir)));
    if (!dir) {
        set_errno(ENOMEM_);
        return 0;
    }
    dir->fd = fd;
    return reinterpret_cast<u64>(dir);
}
u64 opendir_(u64 path) {
    const i64 fd = sys(56, kAtFdcwd, path, O_RDONLY_ | O_DIRECTORY_ | O_CLOEXEC_, 0);
    if (fd < 0) return 0;
    return fdopendir_(static_cast<int>(fd));
}
u64 readdir_(Dir* dir) {
    if (!dir) {
        set_errno(EBADF_);
        return 0;
    }
    if (dir->position >= dir->length) {
        const int saved = get_errno();
        const i64 n = sys(61, static_cast<u64>(static_cast<i64>(dir->fd)), reinterpret_cast<u64>(dir->buffer), sizeof dir->buffer);
        if (n <= 0) {
            if (n == 0) set_errno(saved);
            return 0;
        }
        dir->length = static_cast<uint64_t>(n);
        dir->position = 0;
    }
    // linux_dirent64 is bionic's struct dirent.
    uint8_t* entry = dir->buffer + dir->position;
    uint16_t reclen;
    std::memcpy(&reclen, entry + 16, 2);
    std::memcpy(&dir->offset, entry + 8, 8);
    dir->position += reclen;
    return reinterpret_cast<u64>(entry);
}
int readdir_r_(Dir* dir, u64 entry, u64* result) {
    const int saved = get_errno();
    set_errno(0);
    const u64 next = readdir_(dir);
    const int e = get_errno();
    set_errno(saved);
    if (!next) {
        *result = 0;
        return e;
    }
    uint16_t reclen;
    std::memcpy(&reclen, reinterpret_cast<void*>(next + 16), 2);
    std::memcpy(reinterpret_cast<void*>(entry), reinterpret_cast<void*>(next), std::min<size_t>(reclen, 280));
    *result = entry;
    return 0;
}
int closedir_(Dir* dir) {
    if (!dir) {
        set_errno(EINVAL_);
        return -1;
    }
    const int fd = dir->fd;
    gfree(dir);
    return static_cast<int>(sys(57, static_cast<u64>(static_cast<i64>(fd))));
}
void rewinddir_(Dir* dir) {
    sys(62, static_cast<u64>(static_cast<i64>(dir->fd)), 0, 0);
    dir->position = dir->length = 0;
    dir->offset = 0;
}
int dirfd_(Dir* dir) { return dir->fd; }
int64_t telldir_(Dir* dir) { return dir->offset; }
void seekdir_(Dir* dir, int64_t offset) {
    sys(62, static_cast<u64>(static_cast<i64>(dir->fd)), static_cast<u64>(offset), 0);
    dir->position = dir->length = 0;
    dir->offset = offset;
}

// --- identity, misc ----------------------------------------------------------

int gethostname_(char* name, size_t length) {
    // struct utsname: six 65-byte fields; nodename is the second.
    char uts[65 * 6];
    if (sys(160, reinterpret_cast<u64>(uts)) < 0) return -1;
    const size_t n = std::strlen(uts + 65);
    if (n + 1 > length) {
        set_errno(ENAMETOOLONG_);
        return -1;
    }
    std::memcpy(name, uts + 65, n + 1);
    return 0;
}

int getpagesize_() { return 4096; }
int getdtablesize_() { return 1024; }

i64 sysconf_(int name) {
    switch (name) {
        case 0x0000: return 2097152;                 // ARG_MAX
        case 0x0005: return 4096;                    // CHILD_MAX
        case 0x0006: return 100;                     // CLK_TCK
        case 0x0009: return 2048;                    // LINE_MAX
        case 0x000a: return 65536;                   // NGROUPS_MAX
        case 0x000b: return 32768;                   // OPEN_MAX
        case 0x001b: return 20;                      // STREAM_MAX
        case 0x001c: return 6;                       // TZNAME_MAX
        case 0x0026: return 1024;                    // IOV_MAX
        case 0x0027: case 0x0028: return 4096;       // PAGESIZE
        case 0x0034: return 32;                      // RTSIG_MAX
        case 0x0037: return 4096;                    // SIGQUEUE_MAX
        case 0x0047: case 0x0048: return 1024;       // GETGR/GETPW_R_SIZE_MAX
        case 0x0049: return 256;                     // LOGIN_NAME_MAX
        case 0x004b: return 128;                     // THREAD_KEYS_MAX
        case 0x004c: return 16384;                   // THREAD_STACK_MIN
        case 0x004e: return 32;                      // TTY_NAME_MAX
        case 0x0060: case 0x0061: return guest_cpu_count();  // NPROCESSORS_CONF/ONLN
        // PHYS_PAGES and AVPHYS_PAGES: sysinfo's total and free memory (bionic's sysinfo.cpp).
        case 0x0062: return static_cast<i64>(guest_total_memory() / 4096);
        case 0x0063: return static_cast<i64>(guest_memory().free / 4096);
        case 0x0064: return 200809;                  // MONOTONIC_CLOCK
        case 0x006f: return 255;                     // HOST_NAME_MAX
        case 0x0079: return 40;                      // SYMLOOP_MAX
        case 0x0092: return 64 * 1024;               // LEVEL1_DCACHE_SIZE
        case 0x0093: return 4;                       // LEVEL1_DCACHE_ASSOC
        case 0x0094: return 64;                      // LEVEL1_DCACHE_LINESIZE
        default:
            if (name >= 0x008f && name <= 0x00a0) return name % 3 == 1 ? 64 : 0;
            set_errno(EINVAL_);
            return -1;
    }
}

i64 pathconf_(u64, int name) {
    switch (name) {
        case 3: return 255;      // _PC_NAME_MAX
        case 4: return 4096;     // _PC_PATH_MAX
        case 1: return 32000;    // _PC_LINK_MAX
        case 5: return 4096;     // _PC_PIPE_BUF
        default: return -1;
    }
}
i64 fpathconf_(int, int name) { return pathconf_(0, name); }

int getgroups_(int size, u64 list) { return static_cast<int>(sys(158, static_cast<u64>(size), list)); }
int setgroups_(u64 size, u64 list) { return static_cast<int>(sys(159, size, list)); }
int fork_() {
    set_errno(ENOSYS_);
    return -1;
}
int exec_fail_(u64) {
    set_errno(ENOSYS_);
    return -1;
}
int wait_(u64 status) { return static_cast<int>(sys(260, static_cast<u64>(-1), status, 0, 0)); }
int waitpid_(int pid, u64 status, int options) {
    return static_cast<int>(sys(260, static_cast<u64>(static_cast<i64>(pid)), status, static_cast<u64>(options), 0));
}
u64 popen_(u64, u64) {
    set_errno(ENOSYS_);
    return 0;
}
int system_(u64 command) { return command ? -1 : 0; }
int lockf_(int fd, int cmd, int64_t length) {
    // F_ULOCK 0, F_LOCK 1, F_TLOCK 2, F_TEST 3: advisory locks are not shared
    // with another process here, so they always succeed.
    (void)fd;
    (void)cmd;
    (void)length;
    return 0;
}
int posix_fallocate_(int fd, int64_t offset, int64_t length) {
    const i64 r = sys_raw(47, static_cast<u64>(static_cast<i64>(fd)), 0, static_cast<u64>(offset), static_cast<u64>(length));
    return r < 0 ? static_cast<int>(-r) : 0;
}
int posix_fadvise_(int, int64_t, int64_t, int) { return 0; }
int ptrace_(int, VarArgs&) {
    set_errno(EPERM_);
    return -1;
}
int chroot_(u64) {
    set_errno(EPERM_);
    return -1;
}
int nice_(int increment) { return increment; }
// The kernel returns 20 - nice.
int getpriority_(int which, int who) {
    const i64 r = sys(141, static_cast<u64>(which), static_cast<u64>(static_cast<i64>(who)));
    return r < 0 ? -1 : static_cast<int>(20 - r);
}
int pause_() {
    const uint64_t none = 0;  // bionic's pause waits with every signal unblocked
    return static_cast<int>(sys(133, reinterpret_cast<u64>(&none), 8));
}
int alarm_(unsigned seconds) {
    // struct itimerval { interval, value } of timevals.
    int64_t next[4] = {0, 0, static_cast<int64_t>(seconds), 0}, old[4] = {};
    sys(103, 0, reinterpret_cast<u64>(next), reinterpret_cast<u64>(old));
    return static_cast<int>(old[2] + (old[3] ? 1 : 0));
}
int getlogin_r_(char* name, size_t size) {
    if (size < 7) return ERANGE_;
    std::memcpy(name, "u0_a123", 8);
    return 0;
}
u64 getlogin_() {
    static u64 name = [] {
        u64 at = guest_static(16);
        std::memcpy(reinterpret_cast<void*>(at), "u0_a123", 8);
        return at;
    }();
    return name;
}
int sendfile_(int out, int in, u64 offset, u64 count) {
    return static_cast<int>(sys(71, static_cast<u64>(static_cast<i64>(out)), static_cast<u64>(static_cast<i64>(in)), offset, count));
}
int syncfs_(int) { return 0; }

// struct statvfs (bionic LP64) from the kernel's struct statfs.
struct KStatfs {
    int64_t type, bsize;
    uint64_t blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    int64_t namelen, frsize, flags, spare[4];
};
struct GuestStatvfs {
    uint64_t bsize, frsize, blocks, bfree, bavail, files, ffree, favail, fsid, flag, namemax;
    uint32_t reserved[6];
};
static_assert(sizeof(KStatfs) == 120 && sizeof(GuestStatvfs) == 112);
void to_statvfs(const KStatfs& k, GuestStatvfs* v) {
    std::memset(v, 0, sizeof *v);
    v->bsize = static_cast<uint64_t>(k.bsize);
    v->frsize = static_cast<uint64_t>(k.frsize ? k.frsize : k.bsize);
    v->blocks = k.blocks;
    v->bfree = k.bfree;
    v->bavail = k.bavail;
    v->files = k.files;
    v->ffree = k.ffree;
    v->favail = k.ffree;
    v->fsid = static_cast<uint32_t>(k.fsid[0]) | static_cast<uint64_t>(static_cast<uint32_t>(k.fsid[1])) << 32;
    v->flag = static_cast<uint64_t>(k.flags);
    v->namemax = static_cast<uint64_t>(k.namelen);
}
int checked_statfs(u64 number, u64 subject, u64 out) {
    const i64 error = statfs_error(number, subject);
    if (!error) return static_cast<int>(sys(number, subject, out));
    set_errno(static_cast<int>(-error));
    return -1;
}
int statfs_(u64 path, u64 out) { return checked_statfs(43, path, out); }
int fstatfs_(int fd, u64 out) { return checked_statfs(44, static_cast<u64>(static_cast<i64>(fd)), out); }
int statvfs_(u64 path, GuestStatvfs* out) {
    KStatfs k{};
    if (statfs_(path, reinterpret_cast<u64>(&k)) < 0) return -1;
    to_statvfs(k, out);
    return 0;
}
int fstatvfs_(int fd, GuestStatvfs* out) {
    KStatfs k{};
    if (fstatfs_(fd, reinterpret_cast<u64>(&k)) < 0) return -1;
    to_statvfs(k, out);
    return 0;
}

// syscall(2): any Linux system call, from the run loop (clone, exit and
// rt_sigreturn change the thread's state).
// Inside translated code for the calls that never block or deliver signals
// (memory probes, ids, clocks, futex wakes); the run loop for every other.
// `a1` is the call's second argument: the futex operation.
bool syscall_runs_in_jit(u64 nr, u64 a1) {
    switch (nr) {
        case 98: {                       // futex: the wakes only (see fast_syscall)
            // They take a bucket's lock for a moment and set events, as the
            // InJit pthread functions' wakes do. Every wait, requeue, wake-op
            // and PI operation blocks or is rare: the run loop.
            const int cmd = static_cast<int>(a1) & 127;
            return cmd == FUTEX_WAKE_ || cmd == FUTEX_WAKE_BITSET_;
        }
        case 270: case 271:              // process_vm_readv/writev
        case 172: case 173: case 178:    // getpid, getppid, gettid
        case 113: case 114: case 169:    // clock_gettime, clock_getres, gettimeofday
        case 174: case 175: case 176: case 177:  // getuid, geteuid, getgid, getegid
        case 167: case 96: case 99:      // prctl, set_tid_address, set_robust_list
        case 124:                        // sched_yield
            return true;
        default:
            return false;
    }
}
// Decides that from the registers (x0 the number, x2 the futex operation)
// before syscall_ is called: a call for the run loop goes there directly.
bool syscall_gate(const HostCall& call) { return syscall_runs_in_jit(call.x(0), call.x(2)); }
i64 syscall_(u64 nr, VarArgs& rest) {
    u64 a[6];
    for (u64& v : a) v = rest.next_int();
    if (nr == 43 || nr == 44) return checked_statfs(nr, a[0], a[1]);
    // Never taken with the gate set (register_libc_sys): it made this choice.
    if (host_call_in_jit() && !syscall_runs_in_jit(nr, a[1])) throw RetryInRunLoop{};
    return sys(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
}
void sync_() {}

}  // namespace

int64_t system_limit(int name) { return sysconf_(name); }

void register_libc_sys(HostLibrary& lib) {
    lib.fn<&syscall_>("syscall");
    set_host_call_gate(lib.lookup("syscall"), &syscall_gate);
    lib.fn<&open_>("open");
    lib.fn<&open_>("open64");
    lib.fn<&open_2_>("__open_2");
    lib.fn<&openat_>("openat");
    lib.fn<&openat_>("openat64");
    lib.fn<&openat_>("__openat_2");
    lib.fn<&creat_>("creat");
    lib.fn<&creat_>("creat64");
    syscall_export<57, int, int>(lib, "close");
    syscall_export<63, i64, int, u64, u64>(lib, "read");
    syscall_export<64, i64, int, u64, u64>(lib, "write");
    syscall_export<63, i64, int, u64, u64>(lib, "__read_chk");
    syscall_export<64, i64, int, u64, u64>(lib, "__write_chk");
    syscall_export<65, i64, int, u64, int>(lib, "readv");
    syscall_export<66, i64, int, u64, int>(lib, "writev");
    syscall_export<67, i64, int, u64, u64, i64>(lib, "pread");
    syscall_export<67, i64, int, u64, u64, i64>(lib, "pread64");
    syscall_export<67, i64, int, u64, u64, i64>(lib, "__pread_chk");
    syscall_export<67, i64, int, u64, u64, i64>(lib, "__pread64_chk");
    syscall_export<68, i64, int, u64, u64, i64>(lib, "pwrite");
    syscall_export<68, i64, int, u64, u64, i64>(lib, "pwrite64");
    syscall_export<68, i64, int, u64, u64, i64>(lib, "__pwrite_chk");
    syscall_export<68, i64, int, u64, u64, i64>(lib, "__pwrite64_chk");
    syscall_export<69, i64, int, u64, int, i64>(lib, "preadv");
    syscall_export<70, i64, int, u64, int, i64>(lib, "pwritev");
    syscall_export<62, i64, int, i64, int>(lib, "lseek");
    syscall_export<62, i64, int, i64, int>(lib, "lseek64");
    lib.fn<&fcntl_>("fcntl");
    lib.fn<&fcntl_>("fcntl64");
    lib.fn<&ioctl_>("ioctl");
    syscall_export<23, int, int>(lib, "dup");
    lib.fn<&dup2_>("dup2");
    syscall_export<24, int, int, int, int>(lib, "dup3");
    lib.fn<&pipe_>("pipe");
    syscall_export<59, int, u64, int>(lib, "pipe2");
    lib.fn<&stat_>("stat");
    lib.fn<&stat_>("stat64");
    lib.fn<&lstat_>("lstat");
    lib.fn<&lstat_>("lstat64");
    syscall_export<80, int, int, u64>(lib, "fstat");
    syscall_export<80, int, int, u64>(lib, "fstat64");
    syscall_export<79, int, int, u64, u64, int>(lib, "fstatat");
    syscall_export<79, int, int, u64, u64, int>(lib, "fstatat64");
    syscall_export<291, int, int, u64, int, u64, u64>(lib, "statx");
    lib.fn<&statfs_>("statfs");
    lib.fn<&statfs_>("statfs64");
    lib.fn<&fstatfs_>("fstatfs");
    lib.fn<&fstatfs_>("fstatfs64");
    lib.fn<&statvfs_>("statvfs");
    lib.fn<&statvfs_>("statvfs64");
    lib.fn<&fstatvfs_>("fstatvfs");
    lib.fn<&fstatvfs_>("fstatvfs64");
    lib.fn<&access_>("access");
    syscall_export<48, int, int, u64, int, int>(lib, "faccessat");
    lib.fn<&mkdir_>("mkdir");
    syscall_export<34, int, int, u64, u64>(lib, "mkdirat");
    lib.fn<&unlink_>("unlink");
    syscall_export<35, int, int, u64, int>(lib, "unlinkat");
    lib.fn<&rmdir_>("rmdir");
    lib.fn<&remove_>("remove");
    lib.fn<&rename_>("rename");
    syscall_export<38, int, int, u64, int, u64>(lib, "renameat");
    syscall_export<276, int, int, u64, int, u64, unsigned>(lib, "renameat2");
    lib.fn<&link_>("link");
    syscall_export<37, int, int, u64, int, u64, int>(lib, "linkat");
    lib.fn<&symlink_>("symlink");
    syscall_export<36, int, u64, int, u64>(lib, "symlinkat");
    lib.fn<&readlink_>("readlink");
    syscall_export<78, i64, int, u64, u64, u64>(lib, "readlinkat");
    lib.fn<&chmod_>("chmod");
    syscall_export<52, int, int, u64>(lib, "fchmod");
    syscall_export<53, int, int, u64, u64>(lib, "fchmodat");
    lib.fn<&chown_>("chown");
    lib.fn<&lchown_>("lchown");
    syscall_export<55, int, int, u64, u64>(lib, "fchown");
    syscall_export<54, int, int, u64, u64, u64, int>(lib, "fchownat");
    lib.fn<&mkfifo_>("mkfifo");
    syscall_export<33, int, int, u64, u64, u64>(lib, "mknodat");
    lib.fn<&mknod_>("mknod");
    lib.fn<&futimens_>("futimens");
    syscall_export<88, int, int, u64, u64, int>(lib, "utimensat");
    lib.fn<&utimes_>("utimes");
    lib.fn<&utime_>("utime");
    syscall_export<45, int, u64, i64>(lib, "truncate");
    syscall_export<45, int, u64, i64>(lib, "truncate64");
    syscall_export<46, int, int, i64>(lib, "ftruncate");
    syscall_export<46, int, int, i64>(lib, "ftruncate64");
    syscall_export<47, int, int, int, i64, i64>(lib, "fallocate");
    syscall_export<47, int, int, int, i64, i64>(lib, "fallocate64");
    lib.fn<&posix_fallocate_>("posix_fallocate");
    lib.fn<&posix_fallocate_>("posix_fallocate64");
    lib.fn<&posix_fadvise_>("posix_fadvise");
    lib.fn<&posix_fadvise_>("posix_fadvise64");
    syscall_export<82, int, int>(lib, "fsync");
    syscall_export<83, int, int>(lib, "fdatasync");
    lib.fn<&sync_>("sync");
    lib.fn<&syncfs_>("syncfs");
    syscall_export<32, int, int, int>(lib, "flock");
    lib.fn<&lockf_>("lockf");
    lib.fn<&lockf_>("lockf64");
    syscall_export<49, int, u64>(lib, "chdir");
    syscall_export<50, int, int>(lib, "fchdir");
    lib.fn<&chroot_>("chroot");
    lib.fn<&getcwd_>("getcwd");
    lib.fn<&realpath_>("realpath");
    lib.fn<&isatty_>("isatty");
    lib.fn<&tcgetattr_>("tcgetattr");
    lib.fn<&tcsetattr_>("tcsetattr");
    lib.fn<&ttyname_r_>("ttyname_r");
    syscall_export<166, u64, u64>(lib, "umask");
    syscall_export<166, u64, u64>(lib, "__umask_chk");
    syscall_export<71, i64, int, int, u64, u64>(lib, "sendfile");
    syscall_export<71, i64, int, int, u64, u64>(lib, "sendfile64");
    syscall_export<76, i64, int, u64, int, u64, u64, unsigned>(lib, "splice");
    syscall_export<279, int, u64, unsigned>(lib, "memfd_create");
    // xattr
    syscall_export<5, int, u64, u64, u64, u64, int>(lib, "setxattr");
    syscall_export<6, int, u64, u64, u64, u64, int>(lib, "lsetxattr");
    syscall_export<7, int, int, u64, u64, u64, int>(lib, "fsetxattr");
    syscall_export<8, i64, u64, u64, u64, u64>(lib, "getxattr");
    syscall_export<9, i64, u64, u64, u64, u64>(lib, "lgetxattr");
    syscall_export<10, i64, int, u64, u64, u64>(lib, "fgetxattr");
    syscall_export<11, i64, u64, u64, u64>(lib, "listxattr");
    syscall_export<12, i64, u64, u64, u64>(lib, "llistxattr");
    syscall_export<13, i64, int, u64, u64>(lib, "flistxattr");
    syscall_export<14, int, u64, u64>(lib, "removexattr");
    syscall_export<15, int, u64, u64>(lib, "lremovexattr");
    syscall_export<16, int, int, u64>(lib, "fremovexattr");
    // dirent
    lib.fn<&opendir_>("opendir");
    lib.fn<&fdopendir_>("fdopendir");
    lib.fn<&readdir_>("readdir");
    lib.fn<&readdir_>("readdir64");
    lib.fn<&readdir_r_>("readdir_r");
    lib.fn<&readdir_r_>("readdir64_r");
    lib.fn<&closedir_>("closedir");
    lib.fn<&rewinddir_>("rewinddir");
    lib.fn<&dirfd_>("dirfd");
    lib.fn<&telldir_>("telldir");
    lib.fn<&seekdir_>("seekdir");
    syscall_export<61, int, int, u64, u64>(lib, "getdents64");
    // identity
    syscall_export<172, int>(lib, "getpid");
    syscall_export<173, int>(lib, "getppid");
    syscall_export<178, int>(lib, "gettid");
    syscall_export<174, unsigned>(lib, "getuid");
    syscall_export<175, unsigned>(lib, "geteuid");
    syscall_export<176, unsigned>(lib, "getgid");
    syscall_export<177, unsigned>(lib, "getegid");
    syscall_export<148, int, u64, u64, u64>(lib, "getresuid");
    syscall_export<150, int, u64, u64, u64>(lib, "getresgid");
    syscall_export<146, int, unsigned>(lib, "setuid");
    syscall_export<144, int, unsigned>(lib, "setgid");
    syscall_export<146, int, unsigned>(lib, "seteuid");
    syscall_export<144, int, unsigned>(lib, "setegid");
    syscall_export<145, int, unsigned, unsigned>(lib, "setreuid");
    syscall_export<143, int, unsigned, unsigned>(lib, "setregid");
    syscall_export<147, int, unsigned, unsigned, unsigned>(lib, "setresuid");
    syscall_export<149, int, unsigned, unsigned, unsigned>(lib, "setresgid");
    lib.fn<&getgroups_>("getgroups");
    lib.fn<&setgroups_>("setgroups");
    syscall_export<154, int, int, int>(lib, "setpgid");
    syscall_export<155, int, int>(lib, "getpgid");
    syscall_export<156, int, int>(lib, "getsid");
    syscall_export<157, int>(lib, "setsid");
    syscall_export<160, int, u64>(lib, "uname");
    syscall_export<161, int, u64, u64>(lib, "sethostname");
    lib.fn<&gethostname_>("gethostname");
    lib.fn<&getlogin_>("getlogin");
    lib.fn<&getlogin_r_>("getlogin_r");
    lib.fn<&getpagesize_>("getpagesize");
    lib.fn<&getdtablesize_>("getdtablesize");
    lib.fn<&sysconf_>("sysconf");
    lib.fn<&pathconf_>("pathconf");
    lib.fn<&fpathconf_>("fpathconf");
    syscall_export<163, int, int, u64>(lib, "getrlimit");
    syscall_export<163, int, int, u64>(lib, "getrlimit64");
    syscall_export<164, int, int, u64>(lib, "setrlimit");
    syscall_export<164, int, int, u64>(lib, "setrlimit64");
    syscall_export<261, int, int, int, u64, u64>(lib, "prlimit");
    syscall_export<261, int, int, int, u64, u64>(lib, "prlimit64");
    syscall_export<165, int, int, u64>(lib, "getrusage");
    syscall_export<140, int, int, int, int>(lib, "setpriority");
    lib.fn<&nice_>("nice");
    lib.fn<&getpriority_>("getpriority");
    syscall_export<179, int, u64>(lib, "sysinfo");
    syscall_export<167, int, int, u64, u64, u64, u64>(lib, "prctl");
    syscall_export<270, i64, int, u64, u64, u64, u64, u64>(lib, "process_vm_readv");
    syscall_export<268, int, int, int>(lib, "setns");
    syscall_export<97, int, int>(lib, "unshare");
    lib.fn<&ptrace_>("ptrace");
    // processes: one process only
    lib.fn<&fork_>("fork");
    lib.fn<&fork_>("vfork");
    lib.fn<&exec_fail_>("execv");
    lib.fn<&exec_fail_>("execve");
    lib.fn<&exec_fail_>("execvp");
    lib.fn<&exec_fail_>("execl");
    lib.fn<&exec_fail_>("execlp");
    lib.fn<&exec_fail_>("execle");
    lib.fn<&wait_>("wait");
    lib.fn<&waitpid_>("waitpid");
    syscall_export<260, int, int, u64, int, u64>(lib, "wait4");
    syscall_export<95, int, int, int, u64, int, u64>(lib, "waitid");
    lib.fn<&popen_>("popen");
    lib.fn<&system_>("system");
    lib.fn<&fork_>("forkpty");
    lib.fn<&fork_>("openpty");
    lib.fn<&fork_>("login_tty");
    lib.fn<&pause_>("pause");
    lib.fn<&alarm_>("alarm");
    syscall_export<102, int, int, u64>(lib, "getitimer");
    syscall_export<103, int, int, u64, u64>(lib, "setitimer");
}

}  // namespace axrb::hle::libc
