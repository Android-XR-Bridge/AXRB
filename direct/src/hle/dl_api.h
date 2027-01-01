#pragma once
// dlopen, dlsym, dlvsym, dlclose and dlerror as bionic's libdl answers them,
// over a backend that does the loading and the lookups (the HLE loader in
// libc.cpp, a fake in tests/hle/dl_api_test.cpp). What is decided here:
//
// - The handles. RTLD_DEFAULT (0) and RTLD_NEXT (-1) are pseudo handles of
//   dlsym only. dlopen(NULL) returns the handle of the main program, which
//   is neither of them and no library's: a null result there reads as a
//   failure (libloading's Library::this() panics with DlOpenUnknown, since
//   dlerror has nothing to say either).
// - dlsym on that handle searches the global group, like bionic for the
//   executable's handle (dlsym_handle_lookup on somain: the libraries loaded
//   with RTLD_GLOBAL, in load order).
// - dlerror: the message of the last failure not reported yet, once. A call
//   that succeeds leaves a pending message alone.
//
// Backend:
//   uint64_t global_handle();                     // non-zero, not ~0, no library's
//   uint64_t load(const char* name, int flags, std::string& error);  // 0: failed
//   bool is_library(uint64_t handle);
//   uint64_t find_default(const char* name);      // RTLD_DEFAULT
//   uint64_t find_next(const char* name);         // RTLD_NEXT, after the caller
//   uint64_t find_global(const char* name);       // the global group
//   uint64_t find_in(uint64_t handle, const char* name);  // a library's tree
//   int close(uint64_t handle);

#include <cstdint>
#include <string>

namespace axrb::hle {

constexpr uint64_t kRtldDefaultHandle = 0, kRtldNextHandle = ~0ull;

// One thread's dlerror state.
class DlError {
public:
    void set(std::string text) {
        text_ = std::move(text);
        pending_ = true;
    }
    // The pending message (valid until the next set), null if none; clears it.
    const char* take() {
        if (!pending_) return nullptr;
        pending_ = false;
        return text_.c_str();
    }
    bool pending() const { return pending_; }

private:
    std::string text_;
    bool pending_ = false;
};

template <class Backend>
uint64_t dl_open(Backend& backend, DlError& error, const char* name, int flags) {
    if (!name) return backend.global_handle();
    std::string why;
    const uint64_t handle = backend.load(name, flags, why);
    if (handle) return handle;
    // Nothing to report: the library is not loaded and RTLD_NOLOAD forbade it.
    if (why.empty()) why = std::string("dlopen failed: library \"") + name + "\" wasn't loaded and RTLD_NOLOAD prevented it";
    error.set(std::move(why));
    return 0;
}

template <class Backend>
uint64_t dl_sym(Backend& backend, DlError& error, uint64_t handle, const char* name) {
    if (!name) {
        error.set("dlsym failed: symbol name is null");
        return 0;
    }
    uint64_t at;
    if (handle == kRtldNextHandle) at = backend.find_next(name);
    else if (handle == kRtldDefaultHandle) at = backend.find_default(name);
    else if (handle == backend.global_handle()) at = backend.find_global(name);
    else if (!backend.is_library(handle)) {
        error.set("dlsym failed: invalid handle");
        return 0;
    } else {
        at = backend.find_in(handle, name);
    }
    if (!at) error.set(std::string("undefined symbol: ") + name);
    return at;
}

template <class Backend>
int dl_close(Backend& backend, DlError& error, uint64_t handle) {
    // The main program is never unloaded; closing its handle succeeds.
    const bool pseudo = handle == kRtldDefaultHandle || handle == kRtldNextHandle;
    if (!pseudo && handle == backend.global_handle()) return 0;
    if (pseudo || !backend.is_library(handle)) {
        error.set("dlclose failed: invalid handle");
        return -1;
    }
    return backend.close(handle);
}

}  // namespace axrb::hle
