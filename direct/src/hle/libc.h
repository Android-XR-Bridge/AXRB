#pragma once
// Shared pieces of the host libc (libc_*.cpp).

#include "hle.h"
#include "loader.h"

#include "../kernel.h"
#include "../linux.h"
#include "../platform/host_fs.h"
#include "../platform/os.h"
#include "../vfs.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace axrb::hle::libc {

using u64 = uint64_t;
using i64 = int64_t;

inline GuestThread& self() { return *current_thread(); }

// errno lives below the thread pointer (TP-16), next to bionic's slot -1.
inline int* errno_location(GuestThread& t) { return reinterpret_cast<int*>(t.tpidr - 16); }
inline void set_errno(int value) { *errno_location(self()) = value; }
inline int get_errno() { return *errno_location(self()); }

// A Linux system call made for the guest: the result, or -1 with errno set.
inline i64 sys(u64 nr, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0) {
    const i64 r = do_syscall(self(), nr, a0, a1, a2, a3, a4, a5);
    if (r < 0 && r > -4096) {
        set_errno(static_cast<int>(-r));
        return -1;
    }
    return r;
}
// The same for a host function that does nothing but this call: interrupted by
// a signal whose handler has SA_RESTART, the function starts again behind the
// handler where Linux makes the call again.
inline i64 sys_restarting(u64 nr, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0) {
    const i64 r = do_syscall(self(), nr, a0, a1, a2, a3, a4, a5);
    if (r < 0 && r > -4096) {
        if (r == -linux_abi::EINTR_ && restarts_after_signal(self(), nr, a0, a1, a3)) throw RetryInRunLoop{};
        set_errno(static_cast<int>(-r));
        return -1;
    }
    return r;
}
// The same returning -errno (pthread-style results are the positive errno).
inline i64 sys_raw(u64 nr, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0) {
    return do_syscall(self(), nr, a0, a1, a2, a3, a4, a5);
}

template <u64 NR, class R, class... A>
R syscall_fn(A... a) {
    return static_cast<R>(sys_restarting(NR, static_cast<u64>(a)...));
}
// Exports `name` as the system call NR with parameter types A (int arguments
// are sign-extended, as the kernel expects).
template <u64 NR, class R, class... A>
void syscall_export(HostLibrary& lib, const char* name) {
    lib.fn<&syscall_fn<NR, R, A...>>(name);
}

// The guest heap (mimalloc in a guest arena).
void heap_init();
void* gmalloc(size_t size);
void* gcalloc(size_t count, size_t size);
void* grealloc(void* p, size_t size);
void gfree(void* p);
void* gmemalign(size_t align, size_t size);
size_t gusable(void* p);
char* gstrdup(const char* s);

// Environment (environ is a guest array of guest strings).
const char* env_get(const char* name);
// setenv; unsetenv without a value. -1 with errno set on failure.
int env_set(const char* name, const char* value, bool overwrite);
// sysconf.
int64_t system_limit(int name);
void env_init(const std::vector<std::string>& env);
u64 environ_address();

// The system calls statfs (43) and fstatfs (44) describe the drive with the app's data
// whatever they are asked about. 0 if the path or the descriptor is there, else -errno.
i64 statfs_error(u64 number, u64 subject);

// Process exit: atexit handlers, stdio flush, then the process ends.
[[noreturn]] void process_exit(int code);
// abort(), called by a host function that then returns at once: a report of the
// thread, and either the process ends here or the app's own handler for SIGABRT
// runs next. `why` heads the report.
void abort_app(GuestThread& t, const char* why);
void flush_all_streams();

// Per-thread pthread state (libc_pthread.cpp).
struct ThreadInfo;
ThreadInfo* thread_info(GuestThread& t);
// Sets up TLS (slots, errno, static TLS) for a new guest thread; returns TP.
u64 create_thread_area(int tid);
// Makes the calling host thread (a JVM thread calling a guest native) a
// guest thread: TLS, a guest stack, a translator. Too many threads end the
// process; for_java: null (jni::java_guest_thread).
GuestThread* adopt_current_thread(bool for_java = false);
// Undoes that at the end of the host thread, as the end of a guest pthread
// does: thread_local and pthread-key destructors run, then the translator, the
// stack and the TLS go. Destructors run on another host thread, which it waits
// for a moment only: they may need what the caller's waiter holds. Does nothing
// on other threads, those pthread_create made among them, nor while guest code
// is still running on this one.
void release_adopted_thread();
// The signals that are blocked in the main thread and in Java's, and so in every
// thread they start: SIGPIPE, as ART does it. Without that, writing to a socket
// or pipe that the other side has closed ends the app instead of giving EPIPE.
u64 first_sigmask();
// The main thread's guest pthread_t etc.
void init_main_thread(GuestThread& t, u64 stack_base, u64 stack_size);

// Registration (each file).
void register_libc_memory(HostLibrary& lib);
void register_libc_string(HostLibrary& lib);
void register_libc_stdio(HostLibrary& lib);
void register_libc_sys(HostLibrary& lib);
void register_libc_pthread(HostLibrary& lib);
void register_libc_misc(HostLibrary& lib);
void register_libc_time(HostLibrary& lib);
void register_libc_net(HostLibrary& lib);
void register_libc_wchar(HostLibrary& lib);
void register_libdl(HostLibrary& lib);

// System properties (__system_property_get) and AT_HWCAP.
void set_property(const std::string& name, const std::string& value);
std::string get_property(const std::string& name);
u64 getauxval_hwcap();
u64 getauxval_hwcap2();
std::vector<u64> auxiliary_vector();

// strftime for wcsftime (tm is a guest struct tm).
size_t strftime_for_wide(char* out, size_t max, const char* fmt, u64 tm);

// strtol() and strtoul() for wide text (libc_string.cpp).
int64_t wcstol_(const uint32_t* s, uint32_t** end, int base);
uint64_t wcstoul_(const uint32_t* s, uint32_t** end, int base);

// strerror's text.
std::string error_string(int e);

// printf-family formatting into a host string (libc_format.cpp).
std::string format(const char* fmt, ArgSource& args);
// scanf-family parsing of a string; returns the conversion count or -1 (EOF).
int scan(const char* input, const char* fmt, ArgSource& args, size_t* consumed = nullptr);
// The same from a stream, which gives its characters in pieces.
class ScanInput {
public:
    int peek() { return at_ < end_ || more() ? *at_ : -1; }  // the next character, -1 at the end
    void take() { ++at_; }                                   // after peek() saw one
    // Makes `text`, the characters taken last, the next ones again.
    virtual void give_back(std::string_view text) = 0;
    // Sets the stream's error: what it holds is not text in UTF-8.
    virtual void fail() = 0;

protected:
    ~ScanInput() = default;
    // Everything up to end_ was taken: the next piece, false at the end.
    virtual bool more() = 0;
    const uint8_t *at_ = nullptr, *end_ = nullptr;
};
int scan(ScanInput& input, const char* fmt, ArgSource& args);
// The character that begins at `s`: its bytes, 0 for the null character, -1 if it is
// no UTF-8, -2 if it goes on after `n` bytes.
int64_t decode_utf8(const uint8_t* s, size_t n, uint32_t& out);
bool is_wide_space(uint32_t c);
// AXRB_DIRECT_SCANF=0: numbers and streams are read the old way.
bool old_scanf();

}  // namespace axrb::hle::libc
