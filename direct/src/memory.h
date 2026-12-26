#pragma once

#include "platform/host_fs.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

namespace axrb {

constexpr uint64_t kPageSize = 4096;
constexpr uint64_t page_down(uint64_t v) { return v & ~(kPageSize - 1); }
constexpr uint64_t page_up(uint64_t v) { return (v + kPageSize - 1) & ~(kPageSize - 1); }
// arm64 Linux ignores the top byte of user data addresses (TBI) and Android's
// allocator tags heap pointers there; host code must strip it before use.
constexpr uint64_t untag(uint64_t address) { return address & 0x00ff'ffff'ffff'ffffull; }

class OpenFile;  // files.h

// What the shared mappings (MAP_SHARED) of one file have in common. Each has a
// copy of its part of the file, which it writes back when it goes, until
// something else gets at the same bytes: a second mapping, or a read or write
// through a descriptor. From then on they are all views of the file itself.
struct SharedFile {
    uint64_t first = UINT64_MAX, last = 0;  // the part of the file they (have) cover(ed)
    bool written = false;                   // one of them is or was writable
    bool views = false;
};

// Guest memory is identity mapped: a guest address is the host address of the
// same byte, so structures with pointers inside (Vulkan, OpenXR, JNI) cross
// the boundary unchanged. Linux mappings live inside one large reservation
// (the arena) and are committed lazily, page run by page run, on first touch:
// the host's fault handler (kernel.cpp) commits (and, for file mappings, reads)
// pages of a mapping the guest is entitled to access.
struct Vma {
    uint64_t start = 0;
    uint64_t end = 0;
    uint32_t prot = 0;      // PROT_*
    uint32_t flags = 0;     // MAP_*
    std::shared_ptr<OpenFile> file;  // file-backed mapping (content read on fault)
    uint64_t offset = 0;    // file offset of `start`
    std::string name;       // for /proc/self/maps
    // Of a shared mapping of a file, when share_files is on:
    std::shared_ptr<SharedFile> shared;
    bool written = false;   // it is or was writable: its copy goes back to the file
    bool views() const { return shared && shared->views; }
};

class AddressSpace {
public:
    // `share_files`: shared mappings of a file see each other's writes (the HLE
    // runtime asks for it).
    bool init(bool low_memory = false, bool share_files = false);
    // Joins mappings that differ in nothing, as Linux does, and asks the host
    // about fewer pages. Off unless the HLE runtime turns it on, before the
    // first guest thread.
    void set_join_mappings(bool join) { join_mappings_ = join; }
    // mremap and madvise of a range that is not exactly one mapping, or of one
    // that cannot be read, do what Linux does. Off unless the HLE runtime turns
    // it on, before the first guest thread.
    void set_linux_ranges(bool on) { linux_ranges_ = on; }
    uint64_t arena_base() const { return base_; }
    uint64_t arena_end() const { return end_; }
    // Includes ART's optional low reservations. Host buffers outside all guest
    // reservations are also used by the existing native bridge.
    bool overlaps_guest(uint64_t addr, uint64_t len) const;

    // Linux semantics; results are addresses or -errno.
    int64_t mmap(uint64_t addr, uint64_t length, uint32_t prot, uint32_t flags, std::shared_ptr<OpenFile> file,
                 uint64_t offset, const char* name = nullptr);
    int64_t munmap(uint64_t addr, uint64_t length);
    int64_t mprotect(uint64_t addr, uint64_t length, uint32_t prot);
    int64_t mremap(uint64_t old_addr, uint64_t old_size, uint64_t new_size, uint32_t flags, uint64_t new_addr);
    int64_t madvise(uint64_t addr, uint64_t length, int advice);
    int64_t brk(uint64_t addr);
    int64_t msync(uint64_t addr, uint64_t length, int flags);
    int64_t mincore(uint64_t addr, uint64_t length, uint8_t* out);
    void set_brk_base(uint64_t base);
    void name_range(uint64_t addr, uint64_t length, const std::string& name);

    // Whether there has been a shared mapping of a file, or a view of one;
    // never while share_files is off.
    bool has_shared_files() const { return has_shared_files_.load(std::memory_order_relaxed); }
    bool has_file_views() const { return has_file_views_.load(std::memory_order_relaxed); }
    // A descriptor is about to read or write this part of a file.
    void before_file_access(const os::FileId& id, uint64_t offset, uint64_t length, bool write);
    // Of a file that may have shared mappings.
    int64_t resize_file(os::File file, const os::FileId& id, uint64_t bytes);
    // The executable views of the bytes in [addr, addr+len), which lies on a
    // page of a view that is not executable itself: visit(addr, len).
    void executable_views(uint64_t addr, uint64_t len, const std::function<void(uint64_t, uint64_t)>& visit) const;

    // Called by the host's fault handler. True if the fault was a
    // first touch of a mapping and the access may be retried.
    bool handle_fault(uint64_t address, bool write, bool execute);

    // Whether [addr, addr+len) is mapped with at least `prot`.
    bool check(uint64_t addr, uint64_t len, uint32_t prot) const;
    // The mapping that `addr` lies in.
    bool find(uint64_t addr, Vma& out) const;
    // Whether any part of [addr, addr+len) is mapped executable.
    bool any_exec(uint64_t addr, uint64_t len) const;
    // Whether all of [addr, addr+len) is private memory the guest mapped for
    // itself: no file, no thread's stack, nothing of the runtime's.
    bool private_memory(uint64_t addr, uint64_t len) const;
    // Makes sure the range is committed (host code about to touch it in bulk).
    bool populate(uint64_t addr, uint64_t len);
    // populate() and guest_read(), without the lock when the pages are
    // already complete: the translator fetches guest code this way.
    bool read_complete(uint64_t addr, void* out, size_t len);

    // Writes to present pages whatever their protection (breakpoints).
    bool patch(uint64_t addr, const void* data, size_t len);

    // Keeps mappings without a fixed address out of a range, for a loader that
    // places libraries there itself. False if some of it is in use.
    bool keep_for_libraries(uint64_t start, uint64_t length);

    std::string maps_text() const;
    uint64_t mapped_bytes() const;
    void for_each(const std::function<void(const Vma&)>& visit) const;

private:
    int64_t map_locked(uint64_t addr, uint64_t length, uint32_t prot, uint32_t flags, std::shared_ptr<OpenFile> file,
                       uint64_t offset, const std::string& name);
    void unmap_locked(uint64_t start, uint64_t end);
    uint64_t find_free_locked(uint64_t length, uint64_t hint) const;
    bool range_free_locked(uint64_t start, uint64_t end) const;
    void split_locked(uint64_t at);
    std::shared_ptr<SharedFile> shared_file_locked(const os::FileId& id) const;
    // `vma` has just come to cover its part of a file: makes views of the
    // file's mappings if another one covers some of that too.
    void meet_shared_locked(Vma& vma);
    void make_views_locked(const std::shared_ptr<SharedFile>& file);
    // Puts the view around an absent page in place. False: the page lies behind
    // the end of the file, or the host cannot do it.
    bool view_locked(const Vma& vma, uint64_t page);
    void write_back_locked(const Vma& vma, uint64_t start, uint64_t end);
    void join_locked(uint64_t start, uint64_t end);
    bool fill_locked(const Vma& vma, uint64_t start, uint64_t end, const uint8_t* content = nullptr);
    // Makes the absent pages of [start, end), which lies in one mapping, present.
    // 1: done, 0: the mapping changed meanwhile, look again, -1: failed.
    int fill(std::unique_lock<std::shared_mutex>& held, uint64_t start, uint64_t end);
    // After [start, end) of a mapping became new or accessible: see memory.cpp.
    void settle_locked(const Vma& vma, uint64_t start, uint64_t end, bool anywhere = false);
#ifdef _WIN32
    int fill_file(std::unique_lock<std::shared_mutex>& held, uint64_t start, uint64_t end);
#else
    struct Part {
        uint64_t start, end;
        uint32_t prot;
        std::shared_ptr<OpenFile> file;
        uint64_t offset;
        bool views;  // see SharedFile
        bool operator==(const Part&) const = default;
    };
    std::vector<Part> usable_parts_locked(uint64_t start, uint64_t end) const;
    static void settle_page(const Part& part, uint64_t page);
    int fill_granules(std::unique_lock<std::shared_mutex>* held, uint64_t start, uint64_t end);
#endif
    bool owns_range(uint64_t start, uint64_t end) const;

    uint64_t base_ = 0, end_ = 0;
    std::vector<std::pair<uint64_t, uint64_t>> low_reservations_;
    uint64_t mmap_top_ = 0;   // next top-down allocation candidate
    std::pair<uint64_t, uint64_t> libraries_{0, 0};  // keep_for_libraries
    uint64_t brk_base_ = 0, brk_ = 0;
    mutable std::shared_mutex lock_;
    // Odd while a page is committed but its content not yet copied in.
    std::atomic<uint64_t> fill_sequence_{0};
    std::map<uint64_t, Vma> vmas_;  // keyed by start
    bool share_files_ = false;
    std::atomic<bool> has_shared_files_{false}, has_file_views_{false};
    std::map<os::FileId, std::weak_ptr<SharedFile>> shared_files_;
    bool join_mappings_ = false;
    bool linux_ranges_ = false;
};

AddressSpace& address_space();

// Host access to guest memory with fault containment; false on a bad pointer.
bool guest_read(uint64_t addr, void* out, size_t len);
bool guest_write(uint64_t addr, const void* data, size_t len);
// Reads a NUL-terminated string (bounded); false on a bad pointer.
bool guest_string(uint64_t addr, std::string& out, size_t max = 65536);
template <class T>
inline T* gptr(uint64_t addr) { return reinterpret_cast<T*>(untag(addr)); }

}  // namespace axrb
