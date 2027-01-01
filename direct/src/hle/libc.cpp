// libc.so, libdl.so and liblog.so: registration, and the libdl/liblog
// functions (dlopen and friends are the HLE loader's).

#include "libc.h"

#include "device_profile.h"
#include "dl_api.h"
#include "jni_bridge.h"

#include "../log.h"
#include "../memory.h"

#include <atomic>

namespace axrb::hle {

namespace libc {
namespace {

// --- libdl ---------------------------------------------------------------------

char* dl_error_buffer() {
    thread_local char* buffer = nullptr;
    if (!buffer) buffer = static_cast<char*>(gcalloc(1, 1024));
    return buffer;
}
DlError& dl_error() {
    thread_local DlError* error = nullptr;
    if (!error) error = new DlError();
    return *error;
}

// dl_api.h over the loader, for a call from guest code.
struct LoaderDl {
    CallArg call;
    uint64_t global_handle() const { return global_scope_handle(); }
    uint64_t load(const char* name, int flags, std::string& error) {
        TRACE("dl", "dlopen(%s, %x) from %s", name, flags, describe_guest_address(call->lr()).c_str());
        Library* library = load_library(call->thread(), name, flags, error);
        if (!library && !error.empty()) LOGW("loader", "%s", error.c_str());
        return reinterpret_cast<uint64_t>(library);
    }
    bool is_library(uint64_t handle) const { return is_library_handle(handle); }
    uint64_t find_default(const char* name) const { return find_symbol(nullptr, name, call->lr()); }
    uint64_t find_next(const char* name) const { return find_symbol(nullptr, name, call->lr(), true); }
    uint64_t find_global(const char* name) const { return find_global_symbol(name); }
    uint64_t find_in(uint64_t handle, const char* name) const { return find_symbol(reinterpret_cast<Library*>(handle), name); }
    int close(uint64_t handle) const { return close_library(reinterpret_cast<Library*>(handle)); }
};

uint64_t dlopen_(CallArg call, const char* name, int flags) {
    LoaderDl loader{call};
    return dl_open(loader, dl_error(), name, flags);
}
uint64_t android_dlopen_ext_(CallArg call, const char* name, int flags, u64) { return dlopen_(call, name, flags); }

uint64_t dlsym_(CallArg call, uint64_t handle, const char* name) {
    LoaderDl loader{call};
    const uint64_t at = dl_sym(loader, dl_error(), handle, name);
    TRACE("dl", "dlsym(%llx, %s) = %llx from %s", static_cast<unsigned long long>(handle), name ? name : "(null)",
          static_cast<unsigned long long>(at), describe_guest_address(call->lr()).c_str());
    return at;
}
uint64_t dlvsym_(CallArg call, uint64_t handle, const char* name, const char*) { return dlsym_(call, handle, name); }
int dlclose_(CallArg call, uint64_t handle) {
    LoaderDl loader{call};
    return dl_close(loader, dl_error(), handle);
}
char* dlerror_() {
    const char* text = dl_error().take();
    if (!text) return nullptr;
    // The guest's copy, valid until this thread's next dlerror.
    std::snprintf(dl_error_buffer(), 1024, "%s", text);
    return dl_error_buffer();
}
int dladdr_(uint64_t address, uint64_t* info) {
    AddressInfo out;
    if (!describe(address, out)) return 0;
    // Dl_info: fname, fbase, sname, saddr; the strings must outlive the call.
    thread_local std::map<std::string, uint64_t>* strings = nullptr;
    if (!strings) strings = new std::map<std::string, uint64_t>();
    auto guest_text = [&](const std::string& s) -> uint64_t {
        auto& slot = (*strings)[s];
        if (!slot) slot = reinterpret_cast<uint64_t>(gstrdup(s.c_str()));
        return slot;
    };
    info[0] = guest_text(out.path);
    info[1] = out.base;
    info[2] = out.symbol.empty() ? 0 : guest_text(out.symbol);
    info[3] = out.symbol.empty() ? 0 : out.symbol_address;
    return 1;
}

int dl_iterate_phdr_(CallArg call, uint64_t callback, uint64_t data) {
    GuestThread& t = call->thread();
    const uint64_t info = reinterpret_cast<uint64_t>(gcalloc(1, 64));
    const int r = for_each_phdr([&](const PhdrInfo& p) {
        auto* w = reinterpret_cast<uint64_t*>(info);
        w[0] = p.base;
        w[1] = p.name;
        w[2] = p.phdr;
        w[3] = p.phnum;
        w[4] = phdr_adds();
        w[5] = 0;
        w[6] = p.tls_module;
        w[7] = p.tls_data;
        return static_cast<int>(call_guest(t, callback, {info, 64, data}));
    }, t.tpidr);
    gfree(reinterpret_cast<void*>(info));
    return r;
}

int target_sdk_() {
    const int declared = app_environment().target_sdk;
    return declared > 0 ? declared : kAndroidSdk;
}

}  // namespace

// Host entry points of the libc companion (guest/libc/companion.c).
void sigmask_save_(CallArg call, uint64_t buffer) { *reinterpret_cast<uint64_t*>(buffer + 8) = call->thread().sigmask; }
void sigmask_restore_(uint64_t buffer) {
    uint64_t mask = *reinterpret_cast<uint64_t*>(buffer + 8);
    sys_raw(135, 2 /* SIG_SETMASK */, reinterpret_cast<u64>(&mask), 0, 8);
}
// The companion's mutex unlock found a sleeper: FUTEX_WAKE of one thread,
// straight at the futex table (a wake never blocks and takes no signal), with
// the address treated as the system call would (a tag is dropped).
void futex_wake_one_(uint64_t word) {
    const uint64_t top = word >> 56;
    if (top && top != 0xff && address_space().overlaps_guest(untag(word), 1)) word = untag(word);
    wake_futex(word, 1);
}

namespace {
void set_target_sdk_(int) {}
void get_ld_library_path_(char* buffer, size_t size) {
    if (size) buffer[0] = 0;
}
void update_ld_library_path_(const char*) {}

// --- liblog --------------------------------------------------------------------

void write_log(int priority, const char* tag, const std::string& text) {
    static const char letters[] = "??VDIWEFS";
    const char letter = priority >= 0 && priority < 9 ? letters[priority] : '?';
    std::string line;
    line.reserve(text.size() + 32);
    line += letter;
    line += '/';
    line += tag ? tag : "";
    line += "(";
    line += std::to_string(self().tid);
    line += "): ";
    line += text;
    if (line.empty() || line.back() != '\n') line += '\n';
    log_raw(line.data(), line.size());
}
int log_write_(int priority, const char* tag, const char* text) {
    write_log(priority, tag, text ? text : "");
    return 1;
}
int log_buf_write_(int, int priority, const char* tag, const char* text) { return log_write_(priority, tag, text); }
int log_print_(int priority, const char* tag, const char* fmt, VarArgs& args) {
    write_log(priority, tag, format(fmt, args));
    return 1;
}
int log_buf_print_(int, int priority, const char* tag, const char* fmt, VarArgs& args) {
    write_log(priority, tag, format(fmt, args));
    return 1;
}
int log_vprint_(int priority, const char* tag, const char* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    write_log(priority, tag, format(fmt, args));
    return 1;
}
std::atomic<uint64_t> g_aborter{0};  // the app's own (__android_log_set_aborter)
uint64_t g_after_aborter = 0;        // where __android_log_assert goes on when that one returns

void after_aborter_(CallArg call) { abort_app(call->thread(), "__android_log_assert"); }
void log_assert_(CallArg call, const char* condition, const char* tag, const char* fmt, VarArgs& args) {
    GuestThread& t = call->thread();
    const std::string text = fmt ? format(fmt, args) : condition ? std::string("Assertion failed: ") + condition : "Unspecified assertion failed";
    write_log(7, tag, text);
    const uint64_t aborter = g_aborter.load();
    if (!aborter) return after_aborter_(call);
    LOGE("liblog", "__android_log_assert called from %s: running the app's aborter", describe_guest_address(call->lr()).c_str());
    set_reg(t, 0, reinterpret_cast<u64>(gstrdup(text.c_str())));
    set_reg(t, 30, g_after_aborter);
    set_pc(t, aborter);
}
void log_default_aborter_(CallArg call, const char* message) {
    LOGE("liblog", "abort() for %s: %s", describe_guest_address(call->lr()).c_str(), message ? message : "");
    abort_app(call->thread(), "abort");
}
void log_call_aborter_(CallArg call, const char* message) {
    if (const uint64_t aborter = g_aborter.load()) set_pc(call->thread(), aborter);  // with the caller's x0 and return address
    else log_default_aborter_(call, message);
}
void log_set_aborter_(u64 aborter) { g_aborter = aborter; }
int log_is_loggable_(int priority, const char*, int default_priority) { return priority >= (default_priority > 0 ? default_priority : 3); }
int log_is_loggable_len_(int priority, const char*, size_t, int default_priority) {
    return log_is_loggable_(priority, nullptr, default_priority);
}
void log_set_logger_(u64) {}
int log_set_minimum_priority_(int priority) { return priority; }
int log_get_minimum_priority_() { return 2; }
void log_set_default_tag_(const char*) {}
void log_write_log_message_(const uint64_t* message) {
    // struct __android_log_message: size, buffer_id, priority, tag, file, line, message
    const int priority = static_cast<int>(message[1] >> 32);
    write_log(priority, reinterpret_cast<const char*>(message[2]), reinterpret_cast<const char*>(message[5]));
}

}  // namespace

void register_libdl(HostLibrary& lib) {
    constexpr auto R = HostCallMode::RunLoop;
    lib.fn<&dlopen_>("dlopen", R);
    lib.fn<&android_dlopen_ext_>("android_dlopen_ext", R);
    lib.fn<&dlsym_>("dlsym");
    lib.fn<&dlvsym_>("dlvsym");
    lib.fn<&dlclose_>("dlclose");
    lib.fn<&dlerror_>("dlerror");
    lib.fn<&dladdr_>("dladdr");
    lib.fn<&dl_iterate_phdr_>("dl_iterate_phdr", R);
    lib.fn<&target_sdk_>("android_get_application_target_sdk_version");
    lib.fn<&set_target_sdk_>("android_set_application_target_sdk_version");
    lib.fn<&get_ld_library_path_>("android_get_LD_LIBRARY_PATH");
    lib.fn<&update_ld_library_path_>("android_update_LD_LIBRARY_PATH");
}

}  // namespace libc

void register_libc() {
    HostLibrary& lib = host_library("libc.so");
    libc::register_libc_memory(lib);
    libc::register_libc_string(lib);
    libc::register_libc_stdio(lib);
    libc::register_libc_sys(lib);
    libc::register_libc_pthread(lib);
    libc::register_libc_misc(lib);
    libc::register_libc_time(lib);
    libc::register_libc_net(lib);
    libc::register_libc_wchar(lib);
    // bionic's libc also exports dl_iterate_phdr (and the dl* functions reach
    // libdl through it): the same addresses, whichever of the two is searched first.
    HostLibrary& dl = host_library("libdl.so");
    libc::register_libdl(dl);
    for (const auto& [name, at] : dl.symbols()) lib.alias(name, at);
    // Android's libsigchain.so is linked with -z global (art/sigchainlib/Android.bp):
    // an app's imports find these there, before a function of its own.
    HostLibrary& signals = host_library("libsigchain.so");
    for (const char* name : {"sigaction", "sigaction64", "signal", "sigprocmask", "sigprocmask64"}) signals.alias(name, lib.lookup(name));
    // The companion's slow paths reach the host versions under these names.
    for (const char* name : {"memcpy", "memmove", "memset", "memcmp", "strlen", "memchr", "pthread_mutex_lock",
                             "pthread_mutex_unlock", "pthread_mutex_trylock", "pthread_once", "pthread_rwlock_rdlock",
                             "pthread_rwlock_tryrdlock", "pthread_rwlock_unlock", "clock_gettime", "syscall"})
        lib.alias(std::string("__axrb_host_") + name, lib.lookup(name));
    lib.fn<&libc::sigmask_save_>("__axrb_sigmask_save");
    lib.fn<&libc::sigmask_restore_>("__axrb_sigmask_restore");
    lib.fn<&libc::futex_wake_one_>("__axrb_futex_wake_one");
}

void register_liblog() {
    using namespace libc;
    HostLibrary& lib = host_library("liblog.so");
    lib.fn<&log_write_>("__android_log_write");
    lib.fn<&log_buf_write_>("__android_log_buf_write");
    lib.fn<&log_print_>("__android_log_print");
    lib.fn<&log_buf_print_>("__android_log_buf_print");
    lib.fn<&log_vprint_>("__android_log_vprint");
    lib.fn<&log_assert_>("__android_log_assert", HostCallMode::RunLoop);
    lib.fn<&log_is_loggable_>("__android_log_is_loggable");
    lib.fn<&log_is_loggable_len_>("__android_log_is_loggable_len");
    lib.fn<&log_set_logger_>("__android_log_set_logger");
    lib.fn<&log_set_aborter_>("__android_log_set_aborter");
    lib.fn<&log_call_aborter_>("__android_log_call_aborter", HostCallMode::RunLoop);
    lib.fn<&log_default_aborter_>("__android_log_default_aborter", HostCallMode::RunLoop);
    g_after_aborter = host_trampoline("liblog.so:<after the aborter>", bind<&after_aborter_>(), HostCallMode::RunLoop);
    lib.fn<&log_set_minimum_priority_>("__android_log_set_minimum_priority");
    lib.fn<&log_get_minimum_priority_>("__android_log_get_minimum_priority");
    lib.fn<&log_set_default_tag_>("__android_log_set_default_tag");
    lib.fn<&log_write_log_message_>("__android_log_write_log_message");
}

}  // namespace axrb::hle
