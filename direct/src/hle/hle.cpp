#include "hle.h"
#include "media/libmediandk.h"
#include "libandroid.h"
#include "jni_bridge.h"
#include "jni_util.h"
#include "module.h"

#include "../log.h"
#include "../memory.h"

#include <map>
#include <memory>
#include <mutex>
#include <set>

namespace axrb::hle {
using namespace linux_abi;

namespace {

std::mutex g_libraries_lock;
std::map<std::string, std::unique_ptr<HostLibrary>>& libraries() {
    static std::map<std::string, std::unique_ptr<HostLibrary>> instance;
    return instance;
}

// A bump allocator over one lazily committed guest mapping.
class Region {
public:
    Region(const char* name, uint64_t size, uint32_t prot) : name_(name), size_(size), prot_(prot) {}
    uint64_t allocate(size_t bytes, size_t align) {
        std::lock_guard<std::mutex> held(lock_);
        if (!base_) {
            int64_t at = address_space().mmap(0, size_, prot_, MAP_PRIVATE_ | MAP_ANONYMOUS_, nullptr, 0, name_);
            if (at < 0) fatal("cannot map %s", name_);
            base_ = static_cast<uint64_t>(at);
        }
        uint64_t at = (base_ + used_ + align - 1) & ~(static_cast<uint64_t>(align) - 1);
        if (at + bytes > base_ + size_) fatal("%s exhausted", name_);
        used_ = at + bytes - base_;
        address_space().populate(at, bytes);
        return at;
    }

private:
    const char* name_;
    uint64_t size_;
    uint32_t prot_;
    std::mutex lock_;
    uint64_t base_ = 0, used_ = 0;
};

Region& data_region() {
    static Region region("[axrb-hle-data]", 256ull << 20, PROT_READ_ | PROT_WRITE_);
    return region;
}
Region& code_region() {
    static Region region("[axrb-hle-code]", 16ull << 20, PROT_READ_ | PROT_WRITE_ | PROT_EXEC_);
    return region;
}

}  // namespace

void HostLibrary::function(const std::string& name, HostFunction fn, HostCallMode mode) {
    symbols_[name] = host_trampoline(soname_ + ":" + name, std::move(fn), mode);
}

uint64_t HostLibrary::data(const std::string& name, size_t size, size_t align) {
    uint64_t at = guest_static(size, align);
    symbols_[name] = at;
    return at;
}

std::string HostLibrary::name_of(uint64_t address) const {
    // A reverse map, remade when exports were added since.
    if (by_address_size_ != symbols_.size()) {
        by_address_.clear();
        for (const auto& [name, at] : symbols_) by_address_.emplace(at, name);
        by_address_size_ = symbols_.size();
    }
    auto it = by_address_.find(address);
    return it == by_address_.end() ? std::string() : it->second;
}

HostLibrary& host_library(const std::string& soname) {
    std::lock_guard<std::mutex> held(g_libraries_lock);
    auto& slot = libraries()[soname];
    if (!slot) slot = std::make_unique<HostLibrary>(soname);
    return *slot;
}

HostLibrary* find_host_library(const std::string& soname) {
    std::lock_guard<std::mutex> held(g_libraries_lock);
    auto it = libraries().find(soname);
    return it == libraries().end() ? nullptr : it->second.get();
}

uint64_t guest_static(size_t size, size_t align) { return data_region().allocate(size ? size : 1, align); }

uint64_t guest_code(const uint32_t* words, size_t count) {
    uint64_t at = code_region().allocate(count * 4, 16);
    std::memcpy(reinterpret_cast<void*>(at), words, count * 4);
    invalidate_code(at, count * 4);
    return at;
}

uint64_t missing_symbol_stub(const std::string& library, const std::string& name) {
    static std::mutex lock;
    static std::map<std::string, uint64_t> stubs;
    std::lock_guard<std::mutex> held(lock);
    auto& stub = stubs[name];
    if (!stub) {
        auto reported = std::make_shared<std::once_flag>();
        std::string what = name + " (imported by " + library + ")";
        stub = host_trampoline("missing:" + name, [reported, what](HostCall& call) {
            std::call_once(*reported, [&] {
                LOGW("hle", "unimplemented %s called from %s", what.c_str(), describe_address(call.lr()).c_str());
            });
            call.ret(0);
        }, HostCallMode::InJit);
    }
    return stub;
}

void register_host_libraries(const std::vector<const Module*>& modules) {
    static std::once_flag once;
    std::call_once(once, [&] {
        register_libc();
        register_libm();
        register_liblog();
        register_libz();
        register_libstdcxx();
        register_libandroid();
        register_libandroid_more();
        register_libvulkan();
        register_libgles();
        register_libjnigraphics();
        jni::register_libnativehelper();
        register_libmediandk();
        // Present, so libraries that link it load, but empty: each import
        // reports itself.
        host_library("libbinder_ndk.so");
        for (const Module* module : modules) register_module_libraries(*module);
    });
}

}  // namespace axrb::hle
