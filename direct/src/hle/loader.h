#pragma once
// The dynamic linker of the HLE runtime: loads the app's ARM64 shared
// objects, binds their imports to host libraries (hle.h) and to each other,
// assigns static TLS and runs constructors. Semantics follow bionic's linker
// where games can tell the difference (lookup order, RTLD_* flags, dladdr,
// dl_iterate_phdr).

#include "../kernel.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace axrb::hle {

class HostLibrary;
struct Library;

// Guest directories searched for a bare library name, in order.
void loader_add_search_path(const std::string& guest_dir);
// Values the guest passes to constructors and IFUNC resolvers. `hwcap` and
// `hwcap2` are getauxval's AT_HWCAP and AT_HWCAP2 (ifunc_arg.h).
void loader_set_startup(uint64_t argc, uint64_t argv, uint64_t envp, uint64_t hwcap, uint64_t hwcap2);

constexpr int kRtldLazy = 1, kRtldNow = 2, kRtldNoLoad = 4, kRtldLocal = 0, kRtldGlobal = 0x100, kRtldNoDelete = 0x1000;

// dlopen: null with `error` set on failure. Runs constructors (so it needs the
// calling thread's cpu, from the run loop).
Library* load_library(GuestThread& thread, const std::string& name, int flags, std::string& error);
// The loader's (recursive) lock: held across a load and its JNI_OnLoad, so
// another thread's dlopen of the same library waits for both, as on Android.
std::recursive_mutex& loader_lock();
// dlsym. `handle` null: RTLD_DEFAULT or, with `next`, RTLD_NEXT, from the library
// that contains the address `caller`.
uint64_t find_symbol(Library* handle, const std::string& name, uint64_t caller = 0, bool next = false);
// The handle of the main program (dlopen(NULL)): non-zero, not RTLD_NEXT and
// no library's. dlsym on it searches the global group (find_global_symbol).
uint64_t global_scope_handle();
// The libraries loaded with RTLD_GLOBAL, in load order (what app_process and
// its dependencies are on Android); 0 if none defines `name`.
uint64_t find_global_symbol(const std::string& name);
// The library searched when nothing else defines a name (rarely used libc, libm
// and libz functions as guest code: guest/libc/extra.c). It never hides a
// function of the app's, as it would in the global group.
void set_last_resort(Library* library);
// The library whose functions replace those of libc.so and libm.so, wherever these
// stand in the search order (guest/libc/companion.c). Called once both are loaded.
void set_companion(Library* library);
// dlclose: libraries are never unmapped (bionic keeps most of them too).
int close_library(Library* handle);
bool is_library_handle(uint64_t handle);
// Every symbol an ELF library defines and exports.
void for_each_export(Library* library, const std::function<void(const char* name, uint64_t address)>& visit);

struct AddressInfo {
    std::string path;        // dli_fname
    uint64_t base = 0;       // dli_fbase
    std::string symbol;      // dli_sname ("" if none)
    uint64_t symbol_address = 0;
};
bool describe(uint64_t address, AddressInfo& out);
// A stable guest copy of a library's path (for dladdr / dl_iterate_phdr).
uint64_t library_path_string(Library* library);

// dl_iterate_phdr: visits every loaded ELF library (host libraries have no
// program headers). Stops when `visit` returns non-zero; returns that value.
struct PhdrInfo {
    uint64_t base, name, phdr;
    uint16_t phnum;
    uint64_t tls_module;
    uint64_t tls_data;  // this thread's block, 0 if none
};
int for_each_phdr(const std::function<int(const PhdrInfo&)>& visit, uint64_t thread_pointer);
uint64_t phdr_adds();  // libraries loaded so far (dlpi_adds)

// Static TLS. Every thread's TLS area is kThreadTlsSize bytes from
// TPIDR_EL0 - kTlsSlotsBelow; bionic's slots are at TP-8..TP+56, the
// libraries' blocks after them.
constexpr uint64_t kTlsSlotsBelow = 16;
constexpr uint64_t kThreadTlsSize = 256 * 1024;
// Copies every loaded module's initial TLS image into a new thread's area and
// remembers it, so modules loaded later are initialised in it too.
void tls_thread_created(uint64_t thread_pointer);
void tls_thread_exited(uint64_t thread_pointer);

// For diagnostics: "libfoo.so+0x1234".
std::string describe_guest_address(uint64_t address);

}  // namespace axrb::hle
