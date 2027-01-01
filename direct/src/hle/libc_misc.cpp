// The rest of libc: errno, environment, exit and atexit, abort/assert,
// signals, system properties, auxv, locales, users and groups, syslog.

#include "libc.h"
#include "lse_advertise.h"

#include "../code_store.h"
#include "../cpu.h"
#include "../log.h"
#include "../memory.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <thread>

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

// --- errno -------------------------------------------------------------------

uint64_t errno_() { return reinterpret_cast<uint64_t>(errno_location(self())); }

// --- environment -------------------------------------------------------------

std::mutex g_env_lock;
uint64_t g_environ = 0;  // guest char** variable (environ)
std::vector<char*> g_env;  // guest strings, null-terminated list mirrored into a guest array

void publish_env_locked() {
    // A fresh guest array each time (old pointers stay valid for readers).
    auto** array = static_cast<char**>(gcalloc(g_env.size() + 1, sizeof(char*)));
    for (size_t i = 0; i < g_env.size(); ++i) array[i] = g_env[i];
    *reinterpret_cast<uint64_t*>(g_environ) = reinterpret_cast<uint64_t>(array);
}

ptrdiff_t env_find_locked(const char* name, size_t len) {
    for (size_t i = 0; i < g_env.size(); ++i)
        if (std::strncmp(g_env[i], name, len) == 0 && g_env[i][len] == '=') return static_cast<ptrdiff_t>(i);
    return -1;
}

char* getenv_(const char* name) {
    std::lock_guard<std::mutex> held(g_env_lock);
    const ptrdiff_t i = env_find_locked(name, std::strlen(name));
    return i < 0 ? nullptr : g_env[static_cast<size_t>(i)] + std::strlen(name) + 1;
}
int setenv_(const char* name, const char* value, int overwrite) {
    if (!name || !*name || std::strchr(name, '=')) {
        set_errno(EINVAL_);
        return -1;
    }
    std::lock_guard<std::mutex> held(g_env_lock);
    const size_t len = std::strlen(name);
    const ptrdiff_t i = env_find_locked(name, len);
    if (i >= 0 && !overwrite) return 0;
    const std::string entry = std::string(name) + "=" + value;
    char* copy = gstrdup(entry.c_str());
    if (i >= 0) g_env[static_cast<size_t>(i)] = copy;
    else g_env.push_back(copy);
    publish_env_locked();
    return 0;
}
int unsetenv_(const char* name) {
    if (!name || !*name || std::strchr(name, '=')) {
        set_errno(EINVAL_);
        return -1;
    }
    std::lock_guard<std::mutex> held(g_env_lock);
    const ptrdiff_t i = env_find_locked(name, std::strlen(name));
    if (i >= 0) {
        g_env.erase(g_env.begin() + i);
        publish_env_locked();
    }
    return 0;
}
int putenv_(char* entry) {
    const char* eq = std::strchr(entry, '=');
    if (!eq) return unsetenv_(entry);
    std::lock_guard<std::mutex> held(g_env_lock);
    const ptrdiff_t i = env_find_locked(entry, static_cast<size_t>(eq - entry));
    if (i >= 0) g_env[static_cast<size_t>(i)] = entry;
    else g_env.push_back(entry);
    publish_env_locked();
    return 0;
}
int clearenv_() {
    std::lock_guard<std::mutex> held(g_env_lock);
    g_env.clear();
    publish_env_locked();
    return 0;
}

// --- exit ------------------------------------------------------------------------

struct AtExit {
    uint64_t fn, arg, dso;
    bool cxa;
};
std::mutex g_atexit_lock;
std::vector<AtExit> g_atexit;
std::atomic<bool> g_exiting{false};

int cxa_atexit_(uint64_t fn, uint64_t arg, uint64_t dso) {
    std::lock_guard<std::mutex> held(g_atexit_lock);
    g_atexit.push_back({fn, arg, dso, true});
    return 0;
}
int atexit_(uint64_t fn) {
    std::lock_guard<std::mutex> held(g_atexit_lock);
    g_atexit.push_back({fn, 0, 0, false});
    return 0;
}

void run_atexit(GuestThread& t, uint64_t dso) {
    for (;;) {
        AtExit entry;
        {
            std::lock_guard<std::mutex> held(g_atexit_lock);
            auto it = std::find_if(g_atexit.rbegin(), g_atexit.rend(), [&](const AtExit& e) { return !dso || e.dso == dso; });
            if (it == g_atexit.rend()) return;
            entry = *it;
            g_atexit.erase(std::next(it).base());
        }
        if (entry.cxa) call_guest(t, entry.fn, {entry.arg});
        else call_guest(t, entry.fn, {});
    }
}

void cxa_finalize_(CallArg call, uint64_t dso) { run_atexit(call->thread(), dso); }

[[noreturn]] void exit_(CallArg call, int code) {
    if (code == 0) code_store_ended();
    if (!g_exiting.exchange(true)) {
        try {
            run_atexit(call->thread(), 0);
        } catch (...) {
        }
    }
    process_exit(code);
}
[[noreturn]] void quick_exit_(int code) { process_exit(code); }
[[noreturn]] void underscore_exit_(int code) {
    if (code == 0) code_store_ended();
    log_flush();
    os::exit_process(code & 0xff);
}

std::string g_abort_message;

uint64_t g_crash_handler = 0;  // what an app without a handler of its own has for SIGABRT (set_crash_handler)
uint64_t g_abort_end = 0;      // where abort() goes on when the app's handler returns

[[noreturn]] void abort_end_() {
    crashing();
    flush_all_streams();
    log_flush();
    os::exit_process(134);
}

// Whether the thread runs the handler of an earlier abort(): its frame, with
// abort_end_ as the place to return to, is among the callers.
bool in_abort_handler(GuestThread& t) {
    uint64_t fp = get_reg(t, 29);
    for (int depth = 0; depth < 1000 && fp && !(fp & 7); ++depth) {
        uint64_t record[2];
        if (!guest_read(fp, record, sizeof record)) return false;
        if (record[1] == g_abort_end) return true;
        fp = record[0];
    }
    return false;
}

// A handler may wait for ever, for a lock the aborting thread holds for
// example. Android then offers to close the app; here nothing else would end it.
// One that left with siglongjmp is not among the callers any more.
void watch_abort_handler() {
    static std::atomic<uint32_t> aborts{0};
    if (aborts.fetch_add(1)) return;
    std::thread([] {
        uint32_t seen = 0;
        for (int seconds = 0; seconds < 30; ++seconds) {
            os::sleep_ms(1000);
            std::lock_guard<std::mutex> held(process().threads_lock);
            const bool running = std::any_of(process().threads.begin(), process().threads.end(),
                                             [](const auto& entry) { return entry.second->cpu && in_abort_handler(*entry.second); });
            if (const uint32_t now = aborts.load(); !running || now != seen) {
                seen = now;
                seconds = 0;
            }
        }
        LOGE("libc", "the app's handler for SIGABRT has not come to an end in 30 seconds: ending the app");
        log_flush();
        os::exit_process(134);
    }).detach();
}

void abort_(CallArg call) {
    LOGE("libc", "abort() called from %s%s%s", describe_guest_address(call->lr()).c_str(),
         g_abort_message.empty() ? "" : ": ", g_abort_message.c_str());
    abort_app(call->thread(), "abort");
}
void set_abort_message_(const char* message) {
    if (message) g_abort_message = message;
}
void assert2_(CallArg call, const char* file, int line, const char* function, const char* expression) {
    g_abort_message = std::string(file ? file : "?") + ":" + std::to_string(line) + ": " + (function ? function : "?") +
                      ": assertion \"" + (expression ? expression : "?") + "\" failed";
    abort_(call);
}
void assert_(CallArg call, const char* file, int line, const char* expression) {
    assert2_(call, file, line, "?", expression);
}
void stack_chk_fail_(CallArg call) {
    g_abort_message = "stack corruption detected (-fstack-protector)";
    abort_(call);
}
void fortify_fatal_(CallArg call, const char* fmt, VarArgs& args) {
    g_abort_message = format(fmt, args);
    abort_(call);
}

// --- signals -----------------------------------------------------------------

uint64_t g_restorer = 0;  // guest code: rt_sigreturn

// bionic's arm64 struct sigaction: int sa_flags; handler; sigset_t mask; restorer.
struct GuestSigaction {
    int32_t flags;
    int32_t pad;
    uint64_t handler;
    uint64_t mask;
    uint64_t restorer;
};
static_assert(sizeof(GuestSigaction) == 32);

int sigaction_(int sig, const GuestSigaction* act, GuestSigaction* old) {
    ksigaction next{}, previous{};
    if (act) {
        next.handler = act->handler;
        next.flags = static_cast<uint32_t>(act->flags);
        next.mask = act->mask;
        if (!(next.flags & SA_RESTORER_) || !act->restorer) {
            next.flags |= SA_RESTORER_;
            next.restorer = g_restorer;
        } else {
            next.restorer = act->restorer;
        }
    }
    if (sys(134, static_cast<u64>(sig), act ? reinterpret_cast<u64>(&next) : 0, reinterpret_cast<u64>(&previous), 8) < 0) return -1;
    if (old) {
        old->flags = static_cast<int32_t>(previous.flags);
        old->pad = 0;
        old->handler = previous.handler;
        old->mask = previous.mask;
        old->restorer = previous.restorer;
    }
    return 0;
}
uint64_t signal_(int sig, uint64_t handler) {
    GuestSigaction act{}, old{};
    act.handler = handler;
    act.flags = static_cast<int32_t>(SA_RESTART_);
    if (sigaction_(sig, &act, &old) < 0) return ~0ull;  // SIG_ERR
    return old.handler;
}
[[noreturn]] void crash_handler_(CallArg call, int sig, u64 info, u64 context) { crash_handler(call->thread(), sig, info, context); }
int sigprocmask_(int how, u64 set, u64 old) { return static_cast<int>(sys(135, static_cast<u64>(how), set, old, 8)); }
int sigemptyset_(uint64_t* set) {
    *set = 0;
    return 0;
}
int sigfillset_(uint64_t* set) {
    *set = ~0ull;
    return 0;
}
int sigaddset_(uint64_t* set, int sig) {
    if (sig < 1 || sig > 64) {
        set_errno(EINVAL_);
        return -1;
    }
    *set |= 1ull << (sig - 1);
    return 0;
}
int sigdelset_(uint64_t* set, int sig) {
    if (sig < 1 || sig > 64) {
        set_errno(EINVAL_);
        return -1;
    }
    *set &= ~(1ull << (sig - 1));
    return 0;
}
int sigismember_(const uint64_t* set, int sig) {
    if (sig < 1 || sig > 64) {
        set_errno(EINVAL_);
        return -1;
    }
    return (*set >> (sig - 1)) & 1;
}
int sigpending_(u64 set) { return static_cast<int>(sys(136, set, 8)); }
int sigsuspend_(u64 set) { return static_cast<int>(sys(133, set, 8)); }
// Not interrupted by the handlers of other signals: they run and the wait goes
// on, as in bionic (signal.cpp, sigwait64).
int sigwait_(const uint64_t* set, int* sig) {
    for (;;) {
        const i64 r = sys_raw(137, reinterpret_cast<u64>(set), 0, 0, 8);
        if (r >= 0) {
            *sig = static_cast<int>(r);
            return 0;
        }
        if (r != -EINTR_) return static_cast<int>(-r);
        deliver_signals_now(self());
    }
}
int sigwaitinfo_(u64 set, u64 info) { return static_cast<int>(sys(137, set, info, 0, 8)); }
int sigtimedwait_(u64 set, u64 info, u64 timeout) { return static_cast<int>(sys(137, set, info, timeout, 8)); }
int raise_(int sig) { return static_cast<int>(sys(131, static_cast<u64>(process().pid), static_cast<u64>(self().tid), static_cast<u64>(sig))); }
int kill_(int pid, int sig) { return static_cast<int>(sys(129, static_cast<u64>(static_cast<i64>(pid)), static_cast<u64>(sig))); }
int killpg_(int pgrp, int sig) { return kill_(-pgrp, sig); }
int tgkill_(int tgid, int tid, int sig) { return static_cast<int>(sys(131, static_cast<u64>(tgid), static_cast<u64>(tid), static_cast<u64>(sig))); }
int sigaltstack_(u64 next, u64 old) { return static_cast<int>(sys(132, next, old)); }
int sigqueue_(int pid, int sig, u64 value) {
    ksiginfo info{};
    info.si_signo = sig;
    info.si_code = SI_QUEUE_;
    info.fields.rt.pid = process().pid;
    info.fields.rt.uid = process().uid;
    info.fields.rt.value = value;
    return static_cast<int>(sys(138, static_cast<u64>(pid), static_cast<u64>(sig), reinterpret_cast<u64>(&info)));
}
// What the kernel sends when a timer expires (guest/libc/extra.c): to a thread,
// or (tid 0) to the process.
void timer_signal_(int tid, int sig, u64 value, int overrun) {
    if (sig < 1 || sig > NSIG_) return;
    ksiginfo info{};
    info.si_signo = sig;
    info.si_code = SI_TIMER_;
    info.fields.timer.overrun = overrun;
    info.fields.timer.value = value;
    if (!tid) return void(signal_process(info));
    std::lock_guard<std::mutex> held(process().threads_lock);
    const auto it = process().threads.find(tid);
    if (it != process().threads.end()) send_signal(*it->second, sig, info);
}
int sigrtmin_() { return 35; }  // bionic reserves the first three real-time signals
int sigrtmax_() { return 64; }
int siginterrupt_(int sig, int flag) {
    GuestSigaction act{};
    if (sigaction_(sig, nullptr, &act) < 0) return -1;
    if (flag) act.flags &= ~static_cast<int32_t>(SA_RESTART_);
    else act.flags |= static_cast<int32_t>(SA_RESTART_);
    return sigaction_(sig, &act, nullptr);
}

// --- system properties -------------------------------------------------------

// bionic's prop_info: serial, a 92-byte value, then the name.
struct PropInfo {
    std::atomic<uint32_t> serial;
    char value[92];
    char name[256];
};
std::shared_mutex g_props_lock;
std::map<std::string, PropInfo*> g_props;

PropInfo* prop_locked(const std::string& name, bool create) {
    auto it = g_props.find(name);
    if (it != g_props.end()) return it->second;
    if (!create) return nullptr;
    auto* info = static_cast<PropInfo*>(gcalloc(1, sizeof(PropInfo)));
    std::snprintf(info->name, sizeof info->name, "%s", name.c_str());
    g_props[name] = info;
    return info;
}

int system_property_get_(const char* name, char* value) {
    std::shared_lock<std::shared_mutex> held(g_props_lock);
    PropInfo* info = prop_locked(name, false);
    if (!info) {
        value[0] = 0;
        return 0;
    }
    std::memcpy(value, info->value, 92);
    return static_cast<int>(std::strlen(value));
}
uint64_t system_property_find_(const char* name) {
    std::shared_lock<std::shared_mutex> held(g_props_lock);
    return reinterpret_cast<uint64_t>(prop_locked(name, false));
}
int system_property_read_(const PropInfo* info, char* name, char* value) {
    if (name) std::snprintf(name, 32, "%s", info->name);
    std::memcpy(value, info->value, 92);
    return static_cast<int>(std::strlen(value));
}
void system_property_read_callback_(CallArg call, PropInfo* info, uint64_t callback, uint64_t cookie) {
    call_guest(call->thread(), callback,
               {cookie, reinterpret_cast<u64>(info->name), reinterpret_cast<u64>(info->value), info->serial.load()});
}
int system_property_foreach_(CallArg call, uint64_t callback, uint64_t cookie) {
    std::vector<PropInfo*> all;
    {
        std::shared_lock<std::shared_mutex> held(g_props_lock);
        for (auto& [name, info] : g_props) all.push_back(info);
    }
    for (PropInfo* info : all) call_guest(call->thread(), callback, {reinterpret_cast<u64>(info), cookie});
    return 0;
}
int system_property_set_(const char* name, const char* value) {
    std::unique_lock<std::shared_mutex> held(g_props_lock);
    PropInfo* info = prop_locked(name, true);
    std::snprintf(info->value, sizeof info->value, "%s", value ? value : "");
    info->serial.fetch_add(2);
    return 0;
}
uint32_t system_property_serial_(const PropInfo* info) { return const_cast<PropInfo*>(info)->serial.load(); }
int system_property_wait_(u64, uint32_t, u64, u64) { return 0; }

// --- auxv, misc --------------------------------------------------------------

uint64_t g_hwcap = 0;
uint64_t g_hwcap2 = 0;  // no AT_HWCAP2 feature is advertised
uint64_t g_random16 = 0;
uint64_t g_platform = 0;

uint64_t getauxval_(uint64_t type) {
    switch (type) {
        case AT_HWCAP_: return g_hwcap;
        case AT_HWCAP2_: return g_hwcap2;
        case AT_PAGESZ_: return 4096;
        case AT_CLKTCK_: return 100;
        case AT_RANDOM_: return g_random16;
        case AT_PLATFORM_: return g_platform;
        case AT_SECURE_: return 0;
        case AT_UID_: case AT_EUID_: return process().uid;
        case AT_GID_: case AT_EGID_: return process().gid;
        case AT_MINSIGSTKSZ_: return 5120;
        default:
            set_errno(ENOENT_);
            return 0;
    }
}

int getentropy_(void* buf, size_t n) {
    if (n > 256) {
        set_errno(EIO_);
        return -1;
    }
    os::random_bytes(buf, n);
    return 0;
}
int64_t getrandom_(void* buf, size_t n, unsigned) {
    os::random_bytes(buf, n);
    return static_cast<int64_t>(n);
}

// Locales: only "C"/"C.UTF-8" exist (bionic's behaviour); handles are opaque.
uint64_t g_c_locale = 0;
uint64_t g_lconv = 0;
char* setlocale_(int, const char* name) {
    static uint64_t c_name = [] {
        uint64_t at = guest_static(8, 8);
        std::memcpy(reinterpret_cast<void*>(at), "C", 2);
        return at;
    }();
    if (name && *name && std::strcmp(name, "C") != 0 && std::strcmp(name, "POSIX") != 0 &&
        !std::strstr(name, "UTF-8") && !std::strstr(name, "utf8"))
        return nullptr;
    return reinterpret_cast<char*>(c_name);
}
uint64_t newlocale_(int, const char*, uint64_t) { return g_c_locale; }
uint64_t duplocale_(uint64_t) { return g_c_locale; }
void freelocale_(uint64_t) {}
uint64_t uselocale_(uint64_t) { return g_c_locale; }
uint64_t localeconv_() { return g_lconv; }
size_t ctype_get_mb_cur_max_() { return 4; }  // UTF-8
char* nl_langinfo_(int item) {
    static uint64_t utf8 = [] {
        uint64_t at = guest_static(8, 8);
        std::memcpy(reinterpret_cast<void*>(at), "UTF-8", 6);
        return at;
    }();
    static uint64_t empty = guest_static(8, 8);
    return reinterpret_cast<char*>(item == 14 ? utf8 : empty);  // CODESET
}

// Users and groups: the app's uid only.
struct GuestPasswd {
    uint64_t name, passwd;
    uint32_t uid, gid;
    uint64_t dir, shell;
};
struct GuestGroup {
    uint64_t name, passwd;
    uint32_t gid, pad;
    uint64_t members;
};
uint64_t g_passwd = 0, g_group = 0;
uint64_t getpwuid_(uint32_t uid) { return uid == process().uid ? g_passwd : 0; }
uint64_t getpwnam_(const char* name) {
    return std::strcmp(reinterpret_cast<const char*>(reinterpret_cast<GuestPasswd*>(g_passwd)->name), name) == 0 ? g_passwd : 0;
}
int getpwuid_r_(uint32_t uid, GuestPasswd* out, char*, size_t, uint64_t* result) {
    *result = 0;
    if (uid != process().uid) return 0;
    *out = *reinterpret_cast<GuestPasswd*>(g_passwd);
    *result = reinterpret_cast<uint64_t>(out);
    return 0;
}
int getpwnam_r_(const char* name, GuestPasswd* out, char* buf, size_t n, uint64_t* result) {
    *result = 0;
    if (!getpwnam_(name)) return 0;
    return getpwuid_r_(process().uid, out, buf, n, result);
}
uint64_t getgrgid_(uint32_t gid) { return gid == process().gid ? g_group : 0; }
uint64_t getgrnam_(const char*) { return g_group; }
int getgrgid_r_(uint32_t gid, GuestGroup* out, char*, size_t, uint64_t* result) {
    *result = 0;
    if (gid != process().gid) return 0;
    *out = *reinterpret_cast<GuestGroup*>(g_group);
    *result = reinterpret_cast<uint64_t>(out);
    return 0;
}
int getgrnam_r_(const char*, GuestGroup* out, char* buf, size_t n, uint64_t* result) {
    return getgrgid_r_(process().gid, out, buf, n, result);
}
int getgrouplist_(const char*, uint32_t group, uint32_t* groups, int* count) {
    if (*count < 1) {
        *count = 1;
        return -1;
    }
    groups[0] = group;
    *count = 1;
    return 1;
}
int initgroups_(const char*, uint32_t) { return 0; }

void openlog_(const char*, int, int) {}
void closelog_() {}
int setlogmask_(int mask) { return mask; }
void syslog_(int priority, const char* fmt, VarArgs& args) {
    const std::string text = format(fmt, args);
    log_write((priority & 7) <= 3 ? LogLevel::Error : LogLevel::Info, "syslog", "%s", text.c_str());
}
void vsyslog_(int priority, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    const std::string text = format(fmt, args);
    log_write((priority & 7) <= 3 ? LogLevel::Error : LogLevel::Info, "syslog", "%s", text.c_str());
}

int sched_yield_() {
    os::yield();
    return 0;
}
int sched_getcpu_() { return static_cast<int>(os::current_processor() % static_cast<unsigned>(guest_cpu_count())); }
int cpu_count_(size_t size, const uint64_t* set) {
    int n = 0;
    for (size_t i = 0; i < size / 8; ++i) n += std::popcount(set[i]);
    return n;
}
uint64_t cpu_alloc_(size_t count) { return reinterpret_cast<uint64_t>(gcalloc(1, ((count + 63) / 64) * 8)); }
void cpu_free_(void* set) { gfree(set); }

void fd_set_chk_(int fd, uint64_t* set, size_t) { set[fd / 64] |= 1ull << (fd % 64); }
void fd_clr_chk_(int fd, uint64_t* set, size_t) { set[fd / 64] &= ~(1ull << (fd % 64)); }
int fd_isset_chk_(int fd, const uint64_t* set, size_t) { return (set[fd / 64] >> (fd % 64)) & 1; }

}  // namespace

void abort_app(GuestThread& t, const char* why) {
    crashing();  // before anything that can go wrong now
    dump_thread_state(t, why);
    GuestSigaction action{};
    sigaction_(SIGABRT_, nullptr, &action);
    if (action.handler == SIG_DFL_ || action.handler == SIG_IGN_ || action.handler == g_crash_handler || in_abort_handler(t)) abort_end_();
    // As Android's abort(): the handler runs even if the thread blocks the signal,
    // and the process ends when it returns.
    LOGW("libc", "thread %d: running the app's handler for SIGABRT", t.tid);
    watch_abort_handler();
    const uint64_t mask = 1ull << (SIGABRT_ - 1);
    sigprocmask_(SIG_UNBLOCK_, reinterpret_cast<u64>(&mask), 0);
    ksiginfo info{};
    info.si_signo = SIGABRT_;
    info.si_code = SI_QUEUE_;
    info.fields.kill.pid = process().pid;
    info.fields.kill.uid = process().uid;
    sys(240, static_cast<u64>(process().pid), static_cast<u64>(t.tid), SIGABRT_, reinterpret_cast<u64>(&info));
    set_pc(t, g_abort_end);
}

void env_init(const std::vector<std::string>& env) {
    std::lock_guard<std::mutex> held(g_env_lock);
    g_env.clear();
    for (const std::string& e : env) g_env.push_back(gstrdup(e.c_str()));
    publish_env_locked();
}
u64 environ_address() { return g_environ ? *reinterpret_cast<uint64_t*>(g_environ) : 0; }
const char* env_get(const char* name) { return getenv_(name); }
int env_set(const char* name, const char* value, bool overwrite) { return value ? setenv_(name, value, overwrite) : unsetenv_(name); }

void process_exit(int code) {
    if (code == 0) code_store_ended();
    if (code == 134) crashing();
    flush_all_streams();
    LOGI("process", "exit(%d)", code);
    process().exiting = true;
    log_flush();
    os::exit_process(code & 0xff);
}

u64 getauxval_hwcap() { return g_hwcap; }
u64 getauxval_hwcap2() { return g_hwcap2; }
// What getauxval answers, as the kernel's list of (type, value) ended by AT_NULL.
std::vector<uint64_t> auxiliary_vector() {
    std::vector<uint64_t> out;
    for (const uint64_t type : {AT_PAGESZ_, AT_UID_, AT_EUID_, AT_GID_, AT_EGID_, AT_SECURE_, AT_RANDOM_, AT_HWCAP_, AT_HWCAP2_,
                                AT_CLKTCK_, AT_MINSIGSTKSZ_, AT_PLATFORM_})
        out.insert(out.end(), {type, getauxval_(type)});
    out.insert(out.end(), {AT_NULL_, 0});
    return out;
}

void set_property(const std::string& name, const std::string& value) { system_property_set_(name.c_str(), value.c_str()); }
std::string get_property(const std::string& name) {
    char value[92];
    system_property_get_(name.c_str(), value);
    return value;
}

void register_libc_misc(HostLibrary& lib) {
    g_environ = lib.data("environ", 8, 8);
    lib.alias("__environ", g_environ);
    lib.fn<&errno_>("__errno");
    lib.fn<&getenv_>("getenv");
    lib.fn<&getenv_>("secure_getenv");
    lib.fn<&setenv_>("setenv");
    lib.fn<&unsetenv_>("unsetenv");
    lib.fn<&putenv_>("putenv");
    lib.fn<&clearenv_>("clearenv");

    constexpr auto R = HostCallMode::RunLoop;
    lib.fn<&cxa_atexit_>("__cxa_atexit");
    lib.fn<&cxa_finalize_>("__cxa_finalize", R);
    lib.fn<&atexit_>("atexit");
    lib.fn<&exit_>("exit", R);
    lib.fn<&quick_exit_>("quick_exit");
    lib.fn<&underscore_exit_>("_exit");
    lib.fn<&underscore_exit_>("_Exit");
    lib.fn<&abort_>("abort", R);
    lib.fn<&set_abort_message_>("android_set_abort_message");
    lib.fn<&assert_>("__assert", R);
    lib.fn<&assert2_>("__assert2", R);
    lib.fn<&stack_chk_fail_>("__stack_chk_fail", R);
    lib.fn<&fortify_fatal_>("__fortify_fatal", R);

    {
        static const uint32_t code[] = {0xd2801168u /* mov x8, #139 */, 0xd4000001u /* svc #0 */};
        g_restorer = guest_code(code, 2);
    }
    g_crash_handler = host_trampoline("libc.so:<crash handler>", bind<&crash_handler_>(), R);
    set_crash_handler(g_crash_handler);
    g_abort_end = host_trampoline("libc.so:<end of abort>", bind<&abort_end_>(), R);
    lib.fn<&sigaction_>("sigaction");
    lib.fn<&sigaction_>("sigaction64");
    lib.fn<&signal_>("signal");
    lib.fn<&signal_>("bsd_signal");
    lib.fn<&signal_>("sysv_signal");
    lib.fn<&sigprocmask_>("sigprocmask");
    lib.fn<&sigprocmask_>("sigprocmask64");
    lib.fn<&sigemptyset_>("sigemptyset");
    lib.fn<&sigemptyset_>("sigemptyset64");
    lib.fn<&sigfillset_>("sigfillset");
    lib.fn<&sigfillset_>("sigfillset64");
    lib.fn<&sigaddset_>("sigaddset");
    lib.fn<&sigaddset_>("sigaddset64");
    lib.fn<&sigdelset_>("sigdelset");
    lib.fn<&sigdelset_>("sigdelset64");
    lib.fn<&sigismember_>("sigismember");
    lib.fn<&sigismember_>("sigismember64");
    lib.fn<&sigpending_>("sigpending");
    lib.fn<&sigsuspend_>("sigsuspend");
    lib.fn<&sigwait_>("sigwait", R);
    lib.fn<&sigwaitinfo_>("sigwaitinfo");
    lib.fn<&sigtimedwait_>("sigtimedwait");
    lib.fn<&raise_>("raise");
    lib.fn<&kill_>("kill");
    lib.fn<&killpg_>("killpg");
    lib.fn<&tgkill_>("tgkill");
    lib.fn<&sigaltstack_>("sigaltstack");
    lib.fn<&sigqueue_>("sigqueue");
    lib.fn<&timer_signal_>("__axrb_timer_signal");
    use_process_signals();
    lib.fn<&sigrtmin_>("__libc_current_sigrtmin");
    lib.fn<&sigrtmax_>("__libc_current_sigrtmax");
    lib.fn<&siginterrupt_>("siginterrupt");

    lib.fn<&system_property_get_>("__system_property_get");
    lib.fn<&system_property_find_>("__system_property_find");
    lib.fn<&system_property_read_>("__system_property_read");
    lib.fn<&system_property_read_callback_>("__system_property_read_callback", R);
    lib.fn<&system_property_foreach_>("__system_property_foreach", R);
    lib.fn<&system_property_set_>("__system_property_set");
    lib.fn<&system_property_serial_>("__system_property_serial");
    lib.fn<&system_property_wait_>("__system_property_wait");

    // The LSE atomics only when asked for (lse_advertise.h). Decided here, before
    // any guest code: getauxval, the loader's IFUNC argument (getauxval_hwcap),
    // ID_AA64ISAR0 and /proc/cpuinfo all follow this one decision.
    static_assert(kHwcapAtomics == HWCAP_ATOMICS_);
    const bool lse = lse_decide_from_environment();
    g_hwcap = lse_hwcap(HWCAP_FP_ | HWCAP_ASIMD_ | HWCAP_EVTSTRM_ | HWCAP_AES_ | HWCAP_PMULL_ | HWCAP_SHA1_ | HWCAP_SHA2_ | HWCAP_CRC32_, lse);
    if (lse) LOGI("hle", "advertising the LSE atomics to the guest (AXRB_DIRECT_HLE_LSE=1)");
    g_random16 = guest_static(16, 16);
    os::random_bytes(reinterpret_cast<void*>(g_random16), 16);
    g_platform = guest_static(16, 8);
    std::memcpy(reinterpret_cast<void*>(g_platform), "aarch64", 8);
    lib.fn<&getauxval_>("getauxval");
    lib.fn<&getentropy_>("getentropy");
    lib.fn<&getrandom_>("getrandom");

    // struct lconv: a "C" locale (decimal point ".", everything else empty/CHAR_MAX).
    {
        g_c_locale = guest_static(64, 16);
        const uint64_t dot = guest_static(2, 1), empty = guest_static(1, 1);
        std::memcpy(reinterpret_cast<void*>(dot), ".", 2);
        g_lconv = guest_static(160, 16);
        auto* fields = reinterpret_cast<uint64_t*>(g_lconv);
        fields[0] = dot;
        for (int i = 1; i < 10; ++i) fields[i] = empty;
        std::memset(reinterpret_cast<uint8_t*>(g_lconv) + 80, 127, 14);
    }
    lib.fn<&setlocale_>("setlocale");
    lib.fn<&newlocale_>("newlocale");
    lib.fn<&duplocale_>("duplocale");
    lib.fn<&freelocale_>("freelocale");
    lib.fn<&uselocale_>("uselocale");
    lib.fn<&localeconv_>("localeconv");
    lib.fn<&ctype_get_mb_cur_max_>("__ctype_get_mb_cur_max");
    lib.fn<&nl_langinfo_>("nl_langinfo");
    {
        auto str = [](const char* s) {
            const uint64_t at = guest_static(std::strlen(s) + 1, 1);
            std::memcpy(reinterpret_cast<void*>(at), s, std::strlen(s) + 1);
            return at;
        };
        g_passwd = guest_static(sizeof(GuestPasswd), 8);
        auto* pw = reinterpret_cast<GuestPasswd*>(g_passwd);
        pw->name = str("u0_a123");
        pw->passwd = str("");
        pw->uid = process().uid;
        pw->gid = process().gid;
        pw->dir = str("/data");
        pw->shell = str("/system/bin/sh");
        g_group = guest_static(sizeof(GuestGroup), 8);
        auto* gr = reinterpret_cast<GuestGroup*>(g_group);
        gr->name = str("u0_a123");
        gr->passwd = str("");
        gr->gid = process().gid;
        gr->members = guest_static(16, 8);
    }
    lib.fn<&getpwuid_>("getpwuid");
    lib.fn<&getpwnam_>("getpwnam");
    lib.fn<&getpwuid_r_>("getpwuid_r");
    lib.fn<&getpwnam_r_>("getpwnam_r");
    lib.fn<&getgrgid_>("getgrgid");
    lib.fn<&getgrnam_>("getgrnam");
    lib.fn<&getgrgid_r_>("getgrgid_r");
    lib.fn<&getgrnam_r_>("getgrnam_r");
    lib.fn<&getgrouplist_>("getgrouplist");
    lib.fn<&initgroups_>("initgroups");
    lib.fn<&openlog_>("openlog");
    lib.fn<&closelog_>("closelog");
    lib.fn<&setlogmask_>("setlogmask");
    lib.fn<&syslog_>("syslog");
    lib.fn<&vsyslog_>("vsyslog");
    lib.fn<&sched_yield_>("sched_yield");
    lib.fn<&sched_getcpu_>("sched_getcpu");
    lib.fn<&cpu_count_>("__sched_cpucount");
    lib.fn<&cpu_alloc_>("__sched_cpualloc");
    lib.fn<&cpu_free_>("__sched_cpufree");
    syscall_export<122, int, int, u64, u64>(lib, "sched_setaffinity");
    syscall_export<123, int, int, u64, u64>(lib, "sched_getaffinity");
    syscall_export<118, int, int, u64>(lib, "sched_setparam");
    syscall_export<121, int, int, u64>(lib, "sched_getparam");
    syscall_export<119, int, int, int, u64>(lib, "sched_setscheduler");
    syscall_export<120, int, int>(lib, "sched_getscheduler");
    syscall_export<125, int, int>(lib, "sched_get_priority_max");
    syscall_export<126, int, int>(lib, "sched_get_priority_min");
    syscall_export<127, int, int, u64>(lib, "sched_rr_get_interval");
    lib.fn<&fd_isset_chk_>("__FD_ISSET_chk");
    lib.fn<&fd_set_chk_>("__FD_SET_chk");
    lib.fn<&fd_clr_chk_>("__FD_CLR_chk");
}

}  // namespace axrb::hle::libc
