#pragma once
// Host-implemented Android libraries (libc.so, libm.so, libvulkan.so, ...).
//
// Each is a set of exported symbols: functions are host-call trampolines in
// guest memory, data objects live in a guest-visible data area. The loader
// (loader.h) resolves guest imports against these exactly as against an ELF
// library's dynamic symbol table.

#include "abi.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace axrb::hle {

class HostLibrary {
public:
    explicit HostLibrary(std::string soname) : soname_(std::move(soname)) {}
    const std::string& soname() const { return soname_; }

    // Exports `name` as a host function.
    void function(const std::string& name, HostFunction fn, HostCallMode mode = HostCallMode::InJit);
    template <auto F>
    void fn(const std::string& name, HostCallMode mode = HostCallMode::InJit) {
        function(name, bind<F>(), mode);
    }
    // Exports `name` as an existing guest address (data or guest code).
    void alias(const std::string& name, uint64_t address) { symbols_[name] = address; }
    // Exports `name` as `size` bytes of zeroed guest-visible data; returns it.
    uint64_t data(const std::string& name, size_t size, size_t align = 16);

    // 0 when not exported (and the resolver, if any, provides nothing).
    uint64_t lookup(const std::string& name) const {
        auto it = symbols_.find(name);
        if (it != symbols_.end()) return it->second;
        if (!resolver_) return 0;
        const uint64_t at = resolver_(name);
        if (at) symbols_[name] = at;
        return at;
    }
    // Makes exports on demand for names not registered (an API whose
    // functions follow a naming scheme); called with the loader's lock held.
    void set_resolver(std::function<uint64_t(const std::string&)> resolver) { resolver_ = std::move(resolver); }
    // The exported name for an address (dladdr), "" if none.
    std::string name_of(uint64_t address) const;
    const std::unordered_map<std::string, uint64_t>& symbols() const { return symbols_; }

private:
    std::string soname_;
    mutable std::unordered_map<std::string, uint64_t> symbols_;
    std::function<uint64_t(const std::string&)> resolver_;
    mutable std::unordered_map<uint64_t, std::string> by_address_;  // name_of
    mutable size_t by_address_size_ = ~size_t{0};
};

// The library for a soname, created empty on first use.
HostLibrary& host_library(const std::string& soname);
// Null when no host library has that soname.
HostLibrary* find_host_library(const std::string& soname);
struct Module;
// Registers the core's host libraries (libc, libm, libandroid, ...) and the
// ones of the active modules (module.h). Called once at startup. A library no
// one registers is the APK's own, as on a device.
void register_host_libraries(const std::vector<const Module*>& modules);
void register_module_libraries(const Module& module);

// Guest-visible memory for host libraries' data and generated guest code.
// Never freed; zero-filled.
uint64_t guest_static(size_t size, size_t align = 16);
// Places ARM64 machine code in executable guest memory; returns its address.
uint64_t guest_code(const uint32_t* words, size_t count);

// A stub for an import nothing provides: logs the name once and returns 0.
uint64_t missing_symbol_stub(const std::string& library, const std::string& name);

// Per-library registration functions (each in its own file).
void register_libc();
void register_libm();
void register_liblog();
void register_libz();
void register_libstdcxx();
void register_libvulkan();
void register_libgles();

}  // namespace axrb::hle
