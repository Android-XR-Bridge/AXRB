#include "memory.h"

#include "files.h"
#include "linux.h"
#include "log.h"
#include "platform/faults.h"
#include "platform/pages.h"

#include <atomic>

#include <algorithm>
#include <cstring>
#include <vector>

namespace axrb {
using namespace linux_abi;

namespace {
// Android arm64 user space historically had 39 address bits, and some engine
// code still packs pointers assuming that; keep every guest mapping below it.
constexpr uint64_t kPreferredBase = 0x0000001000000000ull;  // 64 GiB
constexpr uint64_t kPreferredEnd = 0x0000007f00000000ull;   // just under 512 GiB
constexpr uint64_t kEagerCommitLimit = 2ull << 20;
constexpr uint64_t kEagerFileLimit = 64ull << 20;
constexpr uint64_t kChunk = 64 * 1024;
constexpr uint64_t kFileChunk = 1ull << 20;  // file content read per lock release
[[maybe_unused]] constexpr uint64_t kProtectAtOnce = 1ull << 20;

}  // namespace

pages::Access host_access(uint32_t prot) {
    // Guest code is never executed natively, so PROT_EXEC only means readable.
    if (prot & PROT_WRITE_) return pages::Access::Write;
    if (prot & (PROT_READ_ | PROT_EXEC_)) return pages::Access::Read;
    return pages::Access::None;
}

AddressSpace& address_space() {
    static AddressSpace space;
    return space;
}

bool AddressSpace::init(bool low_memory, bool share_files) {
    if (share_files) pages::want_views();
    if (!pages::reserve(kPreferredBase, kPreferredEnd, base_, end_)) return false;
    mmap_top_ = end_;
    share_files_ = share_files && pages::can_view();
    if (share_files && !share_files_) LOGW("memory", "this system has no views of files: shared mappings are copies");
    // ART uses compressed 32-bit heap references.
    if (low_memory) pages::reserve_low(low_reservations_);
    LOGI("memory", "guest arena %llx-%llx (%llu GiB)", (unsigned long long)base_, (unsigned long long)end_,
         (unsigned long long)((end_ - base_) >> 30));
    return true;
}

bool AddressSpace::owns_range(uint64_t start, uint64_t end) const {
    if (end <= start) return false;
    if (start >= base_ && end <= end_) return true;
    for (auto [lo, hi] : low_reservations_) if (start >= lo && end <= hi) return true;
    return false;
}

bool AddressSpace::overlaps_guest(uint64_t addr, uint64_t len) const {
    addr = untag(addr);
    if (!len) return false;
    const uint64_t end = addr + len;
    if (end <= addr) return true;  // invalid buffers must not take the host path
    if (addr < end_ && end > base_) return true;
    for (auto [lo, hi] : low_reservations_) if (addr < hi && end > lo) return true;
    return false;
}

bool AddressSpace::range_free_locked(uint64_t start, uint64_t end) const {
    if (!owns_range(start, end)) return false;
    auto it = vmas_.upper_bound(start);
    if (it != vmas_.begin()) {
        auto prev = std::prev(it);
        if (prev->second.end > start) return false;
    }
    return it == vmas_.end() || it->first >= end;
}

uint64_t AddressSpace::find_free_locked(uint64_t length, uint64_t hint) const {
    if (hint && range_free_locked(page_down(hint), page_down(hint) + length)) return page_down(hint);
    // A hint below 4 GiB asks for low memory (ART's arm64 allocator probes
    // for it page by page, unmapping every high result): take the first gap
    // at or above the hint there.
    if (hint && hint < (1ull << 32)) {
        for (auto [lo, hi] : low_reservations_) {
            uint64_t at = std::max(lo, page_down(hint));
            if (at >= hi) continue;
            auto it = vmas_.upper_bound(at);
            if (it != vmas_.begin() && std::prev(it)->second.end > at) at = std::prev(it)->second.end;
            while (at + length <= hi) {
                if (it == vmas_.end() || it->first >= at + length) return at;
                at = std::max(at, it->second.end);
                ++it;
            }
        }
    }
    // Top-down first fit, like Linux's mmap_base allocator, starting below
    // the previous allocation (Linux's old free_area_cache) rather than
    // walking every mapping from the top each time; then from the top.
    for (uint64_t from : {mmap_top_, end_}) {
        uint64_t top = from;
        for (auto it = std::make_reverse_iterator(vmas_.lower_bound(from)); it != vmas_.rend(); ++it) {
            if (it->second.start < base_) break;
            if (it->second.end <= top && top - it->second.end >= length) return top - length;
            top = std::min(top, it->second.start);
        }
        if (top >= base_ && top - base_ >= length) return top - length;
        if (from == end_) break;
    }
    return 0;
}

void AddressSpace::split_locked(uint64_t at) {
    auto it = vmas_.upper_bound(at);
    if (it == vmas_.begin()) return;
    --it;
    Vma& vma = it->second;
    if (at <= vma.start || at >= vma.end) return;
    Vma tail = vma;
    tail.start = at;
    if (tail.file) tail.offset = vma.offset + (at - vma.start);
    vma.end = at;
    vmas_.emplace(at, std::move(tail));
}

// Joins the mappings from the one that ends at `start` to the one that begins at
// `end`, where neighbours differ in nothing: split_locked's work undone.
void AddressSpace::join_locked(uint64_t start, uint64_t end) {
    auto it = vmas_.lower_bound(start);
    if (it != vmas_.begin()) --it;
    while (it != vmas_.end()) {
        const auto next = std::next(it);
        if (next == vmas_.end() || next->first > end) return;
        Vma& a = it->second;
        const Vma& b = next->second;
        if (a.end == b.start && a.prot == b.prot && a.flags == b.flags && a.file == b.file && a.shared == b.shared && a.written == b.written &&
            (a.file ? a.offset + (a.end - a.start) : a.offset) == b.offset && a.name == b.name) {
            a.end = b.end;
            vmas_.erase(next);
        } else {
            it = next;
        }
    }
}

void AddressSpace::unmap_locked(uint64_t start, uint64_t end) {
    // Freed space above the allocation cursor is found again from there.
    if (end > mmap_top_ && start < end_) mmap_top_ = std::min(end, end_);
    split_locked(start);
    split_locked(end);
    auto it = vmas_.lower_bound(start);
    while (it != vmas_.end() && it->first < end) {
        Vma& vma = it->second;
        if (vma.shared) {
            if (!vma.views() && vma.written) {
                pages::for_each_run(vma.start, vma.end, [&](uint64_t a, uint64_t b, bool present) {
                    if (present) pages::protect(a, b, pages::Access::Read);
                });
                write_back_locked(vma, vma.start, vma.end);
            }
        } else if (vma.file && (vma.flags & MAP_SHARED_) && (vma.prot & PROT_WRITE_)) {
            // Write back what was touched; the file is the shared object.
            pages::for_each_run(vma.start, vma.end, [&](uint64_t a, uint64_t b, bool present) {
                if (present) vma.file->pwrite_host(reinterpret_cast<const void*>(a), b - a, vma.offset + (a - vma.start));
            });
        }
        pages::release(vma.start, vma.end);
        it = vmas_.erase(it);
    }
}

std::shared_ptr<SharedFile> AddressSpace::shared_file_locked(const os::FileId& id) const {
    const auto it = shared_files_.find(id);
    return it == shared_files_.end() ? nullptr : it->second.lock();
}

void AddressSpace::meet_shared_locked(Vma& vma) {
    const std::shared_ptr<SharedFile> file = vma.shared;
    if (!file) return;
    const uint64_t first = vma.offset, last = vma.offset + (vma.end - vma.start);
    if (!file->views && first < file->last && last > file->first) {
        const auto writable = [](const Vma& v) { return (v.file->status_flags & O_ACCMODE_) == O_RDWR_; };
        for (const auto& [start, other] : vmas_) {
            if (&other == &vma || other.shared != file || other.offset >= last || other.offset + (other.end - other.start) <= first)
                continue;
            if (!writable(vma) && !writable(other)) continue;
            make_views_locked(file);
            break;
        }
    }
    file->first = std::min(file->first, first);
    file->last = std::max(file->last, last);
    if (vma.prot & PROT_WRITE_) vma.written = file->written = true;
}

void AddressSpace::write_back_locked(const Vma& vma, uint64_t start, uint64_t end) {
    // The rest of the last page is not part of the file.
    const uint64_t size = static_cast<uint64_t>(std::max<int64_t>(os::file_size(vma.file->host_file()), 0));
    if (size <= vma.offset) return;
    end = std::min(end, vma.start + (size - vma.offset));
    pages::for_each_run(start, end, [&](uint64_t a, uint64_t b, bool present) {
        if (present) vma.file->pwrite_host(reinterpret_cast<const void*>(a), b - a, vma.offset + (a - vma.start));
    });
}

void AddressSpace::make_views_locked(const std::shared_ptr<SharedFile>& file) {
    for (const auto& [start, vma] : vmas_) {
        if (vma.shared != file) continue;
        // What the copies hold goes to the file, and nobody writes to one after
        // that: the next touch waits for the lock and finds the view.
        if (vma.written) {
            pages::for_each_run(vma.start, vma.end, [&](uint64_t a, uint64_t b, bool present) {
                if (present) pages::protect(a, b, pages::Access::Read);
            });
            write_back_locked(vma, vma.start, vma.end);
        }
        pages::release(vma.start, vma.end);
    }
    file->views = true;
    has_file_views_.store(true, std::memory_order_relaxed);
}

bool AddressSpace::view_locked(const Vma& vma, uint64_t page) {
    const os::File host = vma.file->host_file();
    const uint64_t size = static_cast<uint64_t>(std::max<int64_t>(os::file_size(host), 0));
    if (vma.offset + (page - vma.start) >= size) return false;
    const uint64_t end = std::min(vma.end, vma.start + page_up(size - vma.offset));
    uint64_t from = 0, to = 0;
    pages::for_each_run(vma.start, end, [&](uint64_t a, uint64_t b, bool present) {
        if (!present && page >= a && page < b) from = a, to = b;
    });
    if (!to) return false;
    const bool writable = (vma.file->status_flags & O_ACCMODE_) == O_RDWR_;
    if (pages::view(from, to, host, vma.offset + (from - vma.start), size, writable, host_access(vma.prot))) return true;
    static std::atomic<bool> told{false};
    if (!told.exchange(true))
        LOGW("memory", "no view of %s (%lld): its shared mappings are copies", vma.name.c_str(), (long long)os::last_errno());
    return false;
}

void AddressSpace::before_file_access(const os::FileId& id, uint64_t offset, uint64_t length, bool write) {
    const auto concerned = [&](const std::shared_ptr<SharedFile>& file) {
        return file && !file->views && (write || file->written) && offset < file->last && length > 0 && offset + length > file->first;
    };
    {
        std::shared_lock<std::shared_mutex> held(lock_);
        if (!concerned(shared_file_locked(id))) return;
    }
    std::unique_lock<std::shared_mutex> held(lock_);
    const std::shared_ptr<SharedFile> file = shared_file_locked(id);
    if (!concerned(file)) return;
    for (const auto& [start, vma] : vmas_) {
        if (vma.shared != file || !(write || vma.written)) continue;
        if (vma.offset >= offset + length || vma.offset + (vma.end - vma.start) <= offset) continue;
        make_views_locked(file);
        return;
    }
}

int64_t AddressSpace::resize_file(os::File file, const os::FileId& id, uint64_t bytes) {
    if (static_cast<int64_t>(bytes) >= os::file_size(file)) return os::file_resize(file, bytes);
    // What a copy holds of the part that goes must not come back.
    before_file_access(id, bytes, UINT64_MAX - bytes, true);
    std::unique_lock<std::shared_mutex> held(lock_);
    // Windows does not shorten a file while there are views of it. They come
    // back with the next touch.
    if (const std::shared_ptr<SharedFile> shared = shared_file_locked(id); shared && shared->views)
        for (const auto& [start, vma] : vmas_)
            if (vma.shared == shared) pages::release(vma.start, vma.end);
    return os::file_resize(file, bytes);
}

void AddressSpace::executable_views(uint64_t addr, uint64_t len, const std::function<void(uint64_t, uint64_t)>& visit) const {
    std::vector<std::pair<uint64_t, uint64_t>> found;
    {
        std::shared_lock<std::shared_mutex> held(lock_);
        const auto it = vmas_.upper_bound(addr);
        if (it == vmas_.begin()) return;
        const Vma& vma = std::prev(it)->second;
        if (addr >= vma.end || !vma.views() || (vma.prot & PROT_EXEC_)) return;
        const uint64_t first = vma.offset + (addr - vma.start), last = first + len;
        for (const auto& [start, other] : vmas_) {
            if (other.shared != vma.shared || !(other.prot & PROT_EXEC_)) continue;
            const uint64_t from = std::max(first, other.offset), to = std::min(last, other.offset + (other.end - other.start));
            if (from < to) found.push_back({other.start + (from - other.offset), to - from});
        }
    }
    for (const auto& [at, bytes] : found) visit(at, bytes);
}

#ifdef _WIN32

bool AddressSpace::fill_locked(const Vma& vma, uint64_t start, uint64_t end, const uint8_t* content) {
    // Lock-free readers (read_complete) retry rather than see a committed
    // page before its content.
    fill_sequence_.fetch_add(1, std::memory_order_acq_rel);
    struct Done {
        std::atomic<uint64_t>& sequence;
        ~Done() { sequence.fetch_add(1, std::memory_order_release); }
    } done{fill_sequence_};
    // Commit writable first so file content can be placed, then apply the
    // mapping's protection.
    if (!pages::commit(start, end)) {
        LOGE("memory", "commit %llx-%llx failed: %lu", (unsigned long long)start, (unsigned long long)end,
             GetLastError());
        return false;
    }
    if (content) {
        std::memcpy(reinterpret_cast<void*>(start), content, end - start);
    } else if (vma.file) {
        uint64_t file_offset = vma.offset + (start - vma.start);
        int64_t got = vma.file->pread_host(reinterpret_cast<void*>(start), end - start, file_offset);
        if (got < 0) got = 0;
        // Bytes past the end of the file read as zero, as on Linux; a fresh
        // commit is already zero.
    }
    const pages::Access access = host_access(vma.prot);
    if (access != pages::Access::Write) pages::protect(start, end, access);
    return true;
}

int AddressSpace::fill_file(std::unique_lock<std::shared_mutex>& held, uint64_t start, uint64_t end) {
    // [start, end) lies in one file mapping. Its content is read with the
    // lock released, so a disk read does not stall every other thread's
    // faults and mappings; the pages are committed after taking it again.
    auto it = std::prev(vmas_.upper_bound(start));
    const std::shared_ptr<OpenFile> file = it->second.file;
    const uint64_t offset = it->second.offset + (start - it->second.start);
    const bool views = it->second.views();
    thread_local std::vector<uint8_t> content;
    content.resize(end - start);
    held.unlock();
    int64_t got = file->pread_host(content.data(), end - start, offset);
    got = std::max<int64_t>(got, 0);
    // Bytes past the end of the file read as zero, as on Linux.
    std::memset(content.data() + got, 0, end - start - got);
    held.lock();
    // 0 if the mapping changed meanwhile and the caller should look again.
    it = vmas_.upper_bound(start);
    if (it == vmas_.begin()) return 0;
    const Vma& vma = std::prev(it)->second;
    if (vma.file != file || vma.end < end || vma.offset + (start - vma.start) != offset || vma.prot == PROT_NONE_ ||
        vma.views() != views)
        return 0;
    bool ok = true;
    pages::for_each_run(start, end, [&](uint64_t a, uint64_t b, bool present) {
        if (!present) ok = fill_locked(vma, a, b, content.data() + (a - start)) && ok;
    });
    return ok ? 1 : -1;
}

int AddressSpace::fill(std::unique_lock<std::shared_mutex>& held, uint64_t start, uint64_t end) {
    const Vma& vma = std::prev(vmas_.upper_bound(start))->second;
    if (vma.file) return fill_file(held, start, end);
    bool ok = true;
    pages::for_each_run(start, end, [&](uint64_t a, uint64_t b, bool present) {
        if (!present) ok = fill_locked(vma, a, b) && ok;
    });
    return ok ? 1 : -1;
}

// Windows' pages are the guest's: a new mapping never shares one with another.
void AddressSpace::settle_locked(const Vma&, uint64_t, uint64_t, bool) {}

#else

// The parts of [start, end) that mappings let the guest use.
std::vector<AddressSpace::Part> AddressSpace::usable_parts_locked(uint64_t start, uint64_t end) const {
    std::vector<Part> parts;
    auto it = vmas_.upper_bound(start);
    if (it != vmas_.begin() && std::prev(it)->second.end > start) --it;
    for (; it != vmas_.end() && it->first < end; ++it) {
        const Vma& vma = it->second;
        if (vma.prot == PROT_NONE_) continue;
        const uint64_t a = std::max(vma.start, start), b = std::min(vma.end, end);
        parts.push_back({a, b, vma.prot, vma.file, vma.offset + (a - vma.start), vma.views()});
    }
    return parts;
}

// Makes the absent pages of [start, end) present, and with them whatever else
// lies on the same host pages. The content of files is read with the lock
// released (`held` given), as on Windows. 1: done, 0: a mapping changed
// meanwhile, look again, -1: failed.
int AddressSpace::fill_granules(std::unique_lock<std::shared_mutex>* held, uint64_t start, uint64_t end) {
    struct Hole {
        uint64_t start, end;
    };
    std::vector<Hole> holes;
    // By granule: nothing of it is present, or all that can be.
    for (uint64_t at = pages::granule_down(start); at < pages::granule_up(end); at += pages::granule()) {
        bool any = false;
        for (uint64_t page = at; page < at + pages::granule() && !any; page += kPageSize) any = pages::present(page);
        if (any) continue;
        if (!holes.empty() && holes.back().end == at) holes.back().end = at + pages::granule();
        else holes.push_back({at, at + pages::granule()});
    }
    for (const Hole& hole : holes) {
        const std::vector<Part> parts = usable_parts_locked(hole.start, hole.end);
        if (parts.empty()) continue;
        std::vector<pages::Piece> pieces;
        bool files = false;
        for (const Part& part : parts) {
            pieces.push_back({part.start, part.end, host_access(part.prot)});
            files = files || part.file;
        }
        std::vector<uint8_t> content;
        if (files) {
            content.resize(hole.end - hole.start);
            if (held) held->unlock();
            // Bytes past the end of a file read as zero, as on Linux.
            for (const Part& part : parts)
                if (part.file) part.file->pread_host(content.data() + (part.start - hole.start), part.end - part.start, part.offset);
            if (held) {
                held->lock();
                if (usable_parts_locked(hole.start, hole.end) != parts) return 0;
                bool filled = false;
                pages::for_each_run(hole.start, hole.end, [&](uint64_t, uint64_t, bool present) { filled = filled || present; });
                if (filled) return 0;
            }
        }
        // Readers without the lock (read_complete) look again after this.
        fill_sequence_.fetch_add(1, std::memory_order_acq_rel);
        const bool ok = pages::publish(hole.start, hole.end, pieces, files ? content.data() : nullptr);
        fill_sequence_.fetch_add(1, std::memory_order_release);
        if (!ok) {
            LOGE("memory", "commit %llx-%llx failed", (unsigned long long)hole.start, (unsigned long long)hole.end);
            return -1;
        }
    }
    // Granules in use have nothing absent that a mapping lets the guest use:
    // settle_locked sees to it. Should one get past it, it is filled here
    // rather than faulting for ever.
    for (const Part& part : usable_parts_locked(start, end))
        for (uint64_t page = part.start; page < part.end; page += kPageSize)
            if (!pages::present(page)) settle_page(part, page);
    return 1;
}

// One page on a host page that is in use.
void AddressSpace::settle_page(const Part& part, uint64_t page) {
    pages::publish_page(page, host_access(part.prot), [&](uint8_t* bytes) {
        std::memset(bytes, 0, kPageSize);
        if (part.file) part.file->pread_host(bytes, kPageSize, part.offset + (page - part.start));
    });
}

int AddressSpace::fill(std::unique_lock<std::shared_mutex>& held, uint64_t start, uint64_t end) {
    return fill_granules(&held, start, end);
}

bool AddressSpace::fill_locked(const Vma&, uint64_t start, uint64_t end, const uint8_t*) {
    return fill_granules(nullptr, start, end) > 0;
}

// Pages of `vma` in [start, end) that have come to lie on host pages already
// in use, which no fault would report: they get their content here. For a new
// mapping only the first and the last host page can be one; one that was
// PROT_NONE can have them `anywhere`.
void AddressSpace::settle_locked(const Vma& vma, uint64_t start, uint64_t end, bool anywhere) {
    if (vma.prot == PROT_NONE_ || end <= start || pages::granule() == kPageSize) return;
    const Part part{vma.start, vma.end, vma.prot, vma.file, vma.offset, vma.views()};
    auto settle = [&](uint64_t home) {
        bool any = false;
        for (uint64_t page = home; page < home + pages::granule() && !any; page += kPageSize) any = pages::present(page);
        if (!any) return;
        for (uint64_t page = std::max(home, start); page < std::min(home + pages::granule(), end); page += kPageSize)
            if (!pages::present(page)) settle_page(part, page);
    };
    const uint64_t first = pages::granule_down(start), last = pages::granule_down(end - 1);
    if (anywhere) {
        for (uint64_t home = first; home <= last; home += pages::granule()) settle(home);
        return;
    }
    settle(first);
    if (last != first) settle(last);
}

#endif

int64_t AddressSpace::map_locked(uint64_t addr, uint64_t length, uint32_t prot, uint32_t flags,
                                 std::shared_ptr<OpenFile> file, uint64_t offset, const std::string& name) {
    length = page_up(length);
    if (!length) return -EINVAL_;
    uint64_t start;
    if (flags & (MAP_FIXED_ | MAP_FIXED_NOREPLACE_)) {
        if (addr & (kPageSize - 1)) return -EINVAL_;
        start = addr;
        if (!owns_range(start, start + length)) {
            LOGW("memory", "fixed mapping %llx+%llx outside the guest arena", (unsigned long long)addr,
                 (unsigned long long)length);
            return -ENOMEM_;
        }
        if ((flags & MAP_FIXED_NOREPLACE_) && !(flags & MAP_FIXED_) && !range_free_locked(start, start + length))
            return -EEXIST_;
        unmap_locked(start, start + length);
    } else {
        start = find_free_locked(length, addr);
        if (!start) return -ENOMEM_;
    }
    Vma vma;
    vma.start = start;
    vma.end = start + length;
    vma.prot = prot;
    vma.flags = flags & ~(MAP_FIXED_ | MAP_FIXED_NOREPLACE_);
    vma.file = std::move(file);
    vma.offset = offset;
    vma.name = name;
    if (vma.file && vma.name.empty()) vma.name = vma.file->guest_path();
    if (!(flags & (MAP_FIXED_ | MAP_FIXED_NOREPLACE_)) && start >= base_) mmap_top_ = start;
    auto inserted = vmas_.emplace(start, std::move(vma)).first;
    const Vma& placed = inserted->second;
    settle_locked(placed, placed.start, placed.end);
    // Small file mappings are read eagerly by mmap(), outside the lock.
    if (prot != PROT_NONE_ && !placed.file && ((flags & MAP_POPULATE_) || length <= kEagerCommitLimit))
        fill_locked(placed, placed.start, placed.end);
    return static_cast<int64_t>(start);
}

int64_t AddressSpace::mmap(uint64_t addr, uint64_t length, uint32_t prot, uint32_t flags,
                           std::shared_ptr<OpenFile> file, uint64_t offset, const char* name) {
    if (offset & (kPageSize - 1)) return -EINVAL_;
    if (!length || length > (1ull << 46)) return -EINVAL_;
    const bool eager_file = file && prot != PROT_NONE_ &&
                            ((flags & MAP_POPULATE_) || (page_up(length) <= kEagerFileLimit && !(flags & MAP_SHARED_)));
    os::FileId id;
    const bool shared = share_files_ && file && (flags & MAP_SHARED_) && file->host_file() != os::kNoFile &&
                        os::file_id(file->host_file(), id);
    if (shared) has_shared_files_.store(true, std::memory_order_relaxed);
    // A private mapping begins with what the shared ones hold.
    else if (has_shared_files() && file && os::file_id(file->host_file(), id)) before_file_access(id, offset, page_up(length), false);
    std::unique_lock<std::shared_mutex> held(lock_);
    const int64_t result = map_locked(addr, length, prot, flags, std::move(file), offset, name ? name : "");
    if (shared && result >= 0) {
        Vma& vma = vmas_.at(static_cast<uint64_t>(result));
        vma.shared = shared_file_locked(id);
        if (!vma.shared) shared_files_[id] = vma.shared = std::make_shared<SharedFile>();
        meet_shared_locked(vma);
    }
    held.unlock();
    if (result >= 0 && eager_file) populate(static_cast<uint64_t>(result), length);
    return result;
}

int64_t AddressSpace::munmap(uint64_t addr, uint64_t length) {
    if ((addr & (kPageSize - 1)) || !length) return -EINVAL_;
    std::unique_lock<std::shared_mutex> held(lock_);
    uint64_t end = addr + page_up(length);
    if (!owns_range(addr, end)) {
        // Not ours: only a mapping the host made could be there, and the guest
        // has no business unmapping it.
        return 0;
    }
    unmap_locked(addr, end);
    return 0;
}

int64_t AddressSpace::mprotect(uint64_t addr, uint64_t length, uint32_t prot) {
    if (addr & (kPageSize - 1)) return -EINVAL_;
    uint64_t end = addr + page_up(length);
    if (end == addr) return 0;
    std::unique_lock<std::shared_mutex> held(lock_);
    // The whole range must be mapped.
    for (uint64_t at = addr; at < end;) {
        auto it = vmas_.upper_bound(at);
        if (it == vmas_.begin()) return -ENOMEM_;
        --it;
        if (it->second.end <= at) return -ENOMEM_;
        const Vma& vma = it->second;
        if ((prot & PROT_WRITE_) && vma.views() && (vma.file->status_flags & O_ACCMODE_) != O_RDWR_) return -EACCES_;
        at = it->second.end;
    }
    split_locked(addr);
    split_locked(end);
    for (auto it = vmas_.lower_bound(addr); it != vmas_.end() && it->first < end; ++it) {
        Vma& vma = it->second;
        const bool was_none = vma.prot == PROT_NONE_;
        vma.prot = prot;
        if ((prot & PROT_WRITE_) && vma.shared) vma.written = vma.shared->written = true;
#ifdef _WIN32
        // A refusal costs a look at the range as well: not for a large one, and
        // not where memory is made usable for the first time.
        if (join_mappings_ && !was_none && !vma.views() && vma.end - vma.start <= kProtectAtOnce &&
            pages::protect_if_present(vma.start, vma.end, host_access(prot)))
            continue;
#endif
        pages::for_each_run(vma.start, vma.end, [&](uint64_t a, uint64_t b, bool present) {
            if (present) pages::protect(a, b, host_access(prot));
        });
        settle_locked(vma, vma.start, vma.end, was_none);
    }
    if (join_mappings_) join_locked(addr, end);
    return 0;
}

// Whether `b` lies behind `a` and Linux would have made them one mapping.
static bool continues(const Vma& a, const Vma& b) {
    return a.end == b.start && a.prot == b.prot && (a.flags & MAP_SHARED_) == (b.flags & MAP_SHARED_) && a.file == b.file &&
           (!a.file || a.offset + (a.end - a.start) == b.offset);
}

int64_t AddressSpace::mremap(uint64_t old_addr, uint64_t old_size, uint64_t new_size, uint32_t flags,
                             uint64_t new_addr) {
    if (old_addr & (kPageSize - 1)) return -EINVAL_;
    old_size = page_up(old_size);
    new_size = page_up(new_size);
    if (!new_size) return -EINVAL_;
    if (linux_ranges_ && (flags & MREMAP_FIXED_)) {
        if (!(flags & MREMAP_MAYMOVE_) || (new_addr & (kPageSize - 1)) || !owns_range(new_addr, new_addr + new_size)) return -EINVAL_;
        if (new_addr < old_addr + old_size && old_addr < new_addr + new_size) return -EINVAL_;  // they overlap
    }
    std::unique_lock<std::shared_mutex> held(lock_);
    auto it = vmas_.upper_bound(old_addr);
    if (it == vmas_.begin()) return -EFAULT_;
    --it;
    if (it->second.end <= old_addr) return -EFAULT_;
    Vma original = it->second;
    if (linux_ranges_) {
        if (!(flags & MREMAP_FIXED_) && new_size <= old_size) {
            // Whatever lies there: this only unmaps.
            unmap_locked(old_addr + new_size, old_addr + old_size);
            return static_cast<int64_t>(old_addr);
        }
        // To Linux, neighbours that differ in nothing are one mapping; it does
        // not resize or move several.
        while (original.end < old_addr + old_size) {
            const auto next = std::next(it);
            if (next == vmas_.end() || !continues(original, next->second)) return -EFAULT_;
            original.end = next->second.end;
            it = next;
        }
    }
    if (old_addr + old_size > original.end) old_size = original.end - old_addr;
    if (new_size <= old_size && !(flags & MREMAP_FIXED_)) {
        unmap_locked(old_addr + new_size, old_addr + old_size);
        return static_cast<int64_t>(old_addr);
    }
    if (!(flags & MREMAP_FIXED_) && old_addr + old_size == original.end &&
        range_free_locked(old_addr + old_size, old_addr + new_size)) {
        it->second.end = old_addr + new_size;
        settle_locked(it->second, old_addr + old_size, old_addr + new_size);
        meet_shared_locked(it->second);
        return static_cast<int64_t>(old_addr);
    }
    if (!(flags & MREMAP_MAYMOVE_)) return -ENOMEM_;
    uint64_t target = (flags & MREMAP_FIXED_) ? new_addr : find_free_locked(new_size, 0);
    if (!target) return -ENOMEM_;
    if (flags & MREMAP_FIXED_) unmap_locked(target, target + new_size);
    Vma moved = original;
    moved.start = target;
    moved.end = target + new_size;
    if (moved.file) moved.offset = original.offset + (old_addr - original.start);
    Vma& placed = vmas_.emplace(target, moved).first->second;
    if (placed.views()) {
        // The content is in the file.
        unmap_locked(old_addr, old_addr + old_size);
        meet_shared_locked(placed);
        return static_cast<int64_t>(target);
    }
    // Carry over what the old pages hold. Writable until they have it.
    placed.prot = PROT_READ_ | PROT_WRITE_;
    settle_locked(placed, placed.start, placed.end);
    pages::for_each_run(old_addr, old_addr + std::min(old_size, new_size), [&](uint64_t a, uint64_t b, bool present) {
        if (!present) return;
        const uint64_t to = target + (a - old_addr);
#ifdef _WIN32
        pages::commit(to, to + (b - a));
        const bool open = linux_ranges_;
#else
        fill_locked(placed, to, to + (b - a));
        const bool open = true;
#endif
        // Not readable (PROT_NONE): the content moves with the mapping.
        if (open && original.prot == PROT_NONE_) pages::protect(a, b, pages::Access::Read);
        std::memcpy(reinterpret_cast<void*>(to), reinterpret_cast<void*>(a), b - a);
    });
    placed.prot = moved.prot;
    pages::for_each_run(target, target + new_size, [&](uint64_t a, uint64_t b, bool present) {
        if (present) pages::protect(a, b, host_access(moved.prot));
    });
    unmap_locked(old_addr, old_addr + old_size);
    meet_shared_locked(placed);
    return static_cast<int64_t>(target);
}

int64_t AddressSpace::madvise(uint64_t addr, uint64_t length, int advice) {
    if (addr & (kPageSize - 1)) return -EINVAL_;
    if (advice != MADV_DONTNEED_ && advice != MADV_FREE_ && advice != MADV_REMOVE_) return 0;
    uint64_t end = addr + page_up(length);
    std::unique_lock<std::shared_mutex> held(lock_);
    // DONTNEED on a private mapping: the next touch sees zeros (or the file).
    // Decommitting gives exactly that through the normal first-touch path.
    if (linux_ranges_) {
        // Linux says so when parts of the range are not mapped, and does the rest.
        uint64_t mapped = addr;  // as far as there was no gap
        auto it = vmas_.upper_bound(addr);
        if (it != vmas_.begin() && std::prev(it)->second.end > addr) --it;
        for (; it != vmas_.end() && it->first < end; ++it) {
            const Vma& vma = it->second;
            const uint64_t a = std::max(vma.start, addr), b = std::min(vma.end, end);
            if (a == mapped) mapped = b;
            if (vma.flags & MAP_SHARED_) continue;
            pages::release(a, b);
            settle_locked(vma, a, b);
        }
        return mapped < end ? -ENOMEM_ : 0;
    }
    for (uint64_t at = addr; at < end;) {
        auto it = vmas_.upper_bound(at);
        if (it == vmas_.begin()) break;
        --it;
        if (it->second.end <= at) {
            auto next = vmas_.upper_bound(at);
            if (next == vmas_.end()) break;
            at = next->first;
            continue;
        }
        uint64_t b = std::min(end, it->second.end);
        if (!(it->second.flags & MAP_SHARED_)) {
            pages::release(at, b);
            settle_locked(it->second, at, b);
        }
        at = b;
    }
    return 0;
}

int64_t AddressSpace::msync(uint64_t addr, uint64_t length, int) {
    std::unique_lock<std::shared_mutex> held(lock_);
    uint64_t end = addr + page_up(length);
    // Unmapped guest pages are ENOMEM, as on Linux: ART probes with msync for
    // free low memory. Addresses outside the arena belong to the host.
    if (owns_range(page_down(addr), end)) {
        for (uint64_t at = page_down(addr); at < end;) {
            auto it = vmas_.upper_bound(at);
            if (it == vmas_.begin() || std::prev(it)->second.end <= at) return -ENOMEM_;
            at = std::prev(it)->second.end;
        }
    }
    for (auto it = vmas_.lower_bound(page_down(addr)); it != vmas_.end() && it->first < end; ++it) {
        Vma& vma = it->second;
        if (!vma.file || !(vma.flags & MAP_SHARED_) || !(vma.prot & PROT_WRITE_)) continue;
        if (vma.shared) {
            if (!vma.views()) write_back_locked(vma, std::max(vma.start, addr), std::min(vma.end, end));
            continue;
        }
        pages::for_each_run(std::max(vma.start, addr), std::min(vma.end, end), [&](uint64_t a, uint64_t b, bool present) {
            if (present) vma.file->pwrite_host(reinterpret_cast<const void*>(a), b - a, vma.offset + (a - vma.start));
        });
    }
    return 0;
}

int64_t AddressSpace::mincore(uint64_t addr, uint64_t length, uint8_t* out) {
    if (addr & (kPageSize - 1)) return -EINVAL_;
    uint64_t pages = page_up(length) / kPageSize;
    if (join_mappings_) {
        std::memset(out, 0, pages);
        pages::for_each_run(addr, addr + pages * kPageSize, [&](uint64_t a, uint64_t b, bool present) {
            std::memset(out + (a - addr) / kPageSize, present, (b - a) / kPageSize);
        });
        return 0;
    }
    for (uint64_t i = 0; i < pages; ++i) out[i] = pages::present(addr + i * kPageSize) ? 1 : 0;
    return 0;
}

void AddressSpace::set_brk_base(uint64_t base) {
    std::unique_lock<std::shared_mutex> held(lock_);
    brk_base_ = brk_ = page_up(base);
}

int64_t AddressSpace::brk(uint64_t addr) {
    std::unique_lock<std::shared_mutex> held(lock_);
    if (!addr || addr < brk_base_ || addr > brk_base_ + (512ull << 20)) return static_cast<int64_t>(brk_);
    uint64_t want = page_up(addr), have = page_up(brk_);
    if (want > have) {
        if (!range_free_locked(have, want)) return static_cast<int64_t>(brk_);
        map_locked(have, want - have, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_FIXED_, nullptr, 0,
                   "[heap]");
    } else if (want < have) {
        unmap_locked(want, have);
    }
    brk_ = addr;
    return static_cast<int64_t>(brk_);
}

void AddressSpace::name_range(uint64_t addr, uint64_t length, const std::string& name) {
    std::unique_lock<std::shared_mutex> held(lock_);
    uint64_t end = addr + page_up(length);
    split_locked(addr);
    split_locked(end);
    for (auto it = vmas_.lower_bound(addr); it != vmas_.end() && it->first < end; ++it) it->second.name = name;
}

// Diagnostic counters reported by the profiler next to the syscalls.
extern std::atomic<uint64_t> g_syscall_counts[512];

bool AddressSpace::handle_fault(uint64_t address, bool write, bool execute) {
    (void)execute;
    if (!owns_range(address, address + 1)) return false;
    g_syscall_counts[500].fetch_add(1, std::memory_order_relaxed);
    std::unique_lock<std::shared_mutex> held(lock_);
    for (;;) {
        auto it = vmas_.upper_bound(address);
        if (it == vmas_.begin()) return false;
        --it;
        const Vma& vma = it->second;
        if (address >= vma.end) return false;
        if (vma.prot == PROT_NONE_) return false;
        if (write && !(vma.prot & PROT_WRITE_)) return false;
        uint64_t page = page_down(address);
        if (pages::present(page)) {
            g_syscall_counts[502].fetch_add(1, std::memory_order_relaxed);
            // Already there (another thread got here first). Retry only if the
            // page now permits the access; otherwise it is a genuine fault.
            const pages::Access access = pages::access(page);
            return access == pages::Access::Write || (!write && access == pages::Access::Read);
        }
        uint64_t start = std::max(vma.start, address & ~(kChunk - 1));
        uint64_t end = std::min(vma.end, (address & ~(kChunk - 1)) + kChunk);
        if (vma.views()) {
            if (view_locked(vma, page)) return true;
            start = page, end = page + kPageSize;
        }
        if (const int filled = fill(held, start, end)) return filled > 0;
        // The mapping changed while its file was read.
    }
}

bool AddressSpace::check(uint64_t addr, uint64_t len, uint32_t prot) const {
    addr = untag(addr);
    if (len && addr + len <= addr) return false;
    std::shared_lock<std::shared_mutex> held(lock_);
    uint64_t end = addr + len;
    for (uint64_t at = addr; at < end;) {
        auto it = vmas_.upper_bound(at);
        if (it == vmas_.begin()) return false;
        --it;
        if (it->second.end <= at) return false;
        if ((it->second.prot & prot) != prot) return false;
        at = it->second.end;
    }
    return true;
}

bool AddressSpace::find(uint64_t addr, Vma& out) const {
    std::shared_lock<std::shared_mutex> held(lock_);
    auto it = vmas_.upper_bound(addr);
    if (it == vmas_.begin() || std::prev(it)->second.end <= addr) return false;
    out = std::prev(it)->second;
    return true;
}

bool AddressSpace::any_exec(uint64_t addr, uint64_t len) const {
    std::shared_lock<std::shared_mutex> held(lock_);
    uint64_t end = addr + len;
    auto it = vmas_.upper_bound(addr);
    if (it != vmas_.begin()) --it;
    for (; it != vmas_.end() && it->first < end; ++it)
        if (it->second.end > addr && (it->second.prot & PROT_EXEC_)) return true;
    return false;
}

bool AddressSpace::private_memory(uint64_t addr, uint64_t len) const {
    std::shared_lock<std::shared_mutex> held(lock_);
    const uint64_t end = addr + len;
    for (uint64_t at = addr; at < end;) {
        auto it = vmas_.upper_bound(at);
        if (it == vmas_.begin()) return false;
        const Vma& vma = std::prev(it)->second;
        if (vma.end <= at || vma.file || !(vma.flags & MAP_PRIVATE_) || (vma.flags & MAP_STACK_)) return false;
        // Libraries and the runtime's own mappings have other names.
        if (!vma.name.empty() && vma.name.compare(0, 6, "[anon:") != 0) return false;
        at = vma.end;
    }
    return true;
}

bool AddressSpace::populate(uint64_t addr, uint64_t len) {
    if (!len) return true;
    addr = untag(addr);
    if (addr + len <= addr || addr + len > UINT64_MAX - (kPageSize - 1)) return false;
    uint64_t start = page_down(addr), end = page_up(addr + len);
    if (!owns_range(start, end)) return !overlaps_guest(addr, len);
    g_syscall_counts[501].fetch_add(1, std::memory_order_relaxed);
    if (end - start <= 256 * kPageSize) {
        // Small buffers (socket and file I/O on every frame) are nearly always
        // there already. Reading them finds that out without the mapping lock
        // or a Windows memory query, which waits whenever another thread is
        // committing or releasing memory. As in read_complete, a fill that ran
        // meanwhile sends this to the locked path.
        const uint64_t before = fill_sequence_.load(std::memory_order_acquire);
        if (!(before & 1) && faults::touch(start, end, kPageSize)) {
            std::atomic_thread_fence(std::memory_order_acquire);
            if (fill_sequence_.load(std::memory_order_relaxed) == before) return true;
        }
    }
    {
        // Pages are filled under the exclusive lock, so a committed page seen
        // under the shared lock is complete. Most calls find everything there.
        std::shared_lock<std::shared_mutex> shared(lock_);
        bool complete = true;
        for (uint64_t at = start; at < end && complete;) {
            auto it = vmas_.upper_bound(at);
            if (it == vmas_.begin()) return false;
            --it;
            if (it->second.end <= at) return false;
            uint64_t b = std::min(end, it->second.end);
            if (it->second.prot != PROT_NONE_)
                pages::for_each_run(at, b, [&](uint64_t, uint64_t, bool present) { complete = complete && present; });
            at = b;
        }
        if (complete) return true;
    }
    std::unique_lock<std::shared_mutex> held(lock_);
    for (uint64_t at = start; at < end;) {
        auto it = vmas_.upper_bound(at);
        if (it == vmas_.begin()) return false;
        --it;
        const Vma& vma = it->second;
        if (vma.end <= at) return false;
        uint64_t b = std::min(end, vma.end);
        if (vma.prot != PROT_NONE_) {
            // File content a chunk at a time, read without the lock.
            uint64_t hole = b;
            pages::for_each_run(at, b, [&](uint64_t x, uint64_t, bool present) {
                if (!present && hole == b) hole = x;
            });
            if (hole != b && vma.views()) {
                if (!view_locked(vma, hole) && fill(held, hole, hole + kPageSize) < 0) return false;
                at = hole;
                continue;
            }
            if (hole != b) {
                if (fill(held, hole, vma.file ? std::min(b, hole + kFileChunk) : b) < 0) return false;
                at = hole;  // look again: filled now, or the mapping changed
                continue;
            }
        }
        at = b;
    }
    return true;
}

bool AddressSpace::read_complete(uint64_t addr, void* out, size_t len) {
    // A fill that ran meanwhile may have exposed a page before its content.
    const uint64_t before = fill_sequence_.load(std::memory_order_acquire);
    if (!(before & 1) && guest_read(addr, out, len)) {
        std::atomic_thread_fence(std::memory_order_acquire);
        if (fill_sequence_.load(std::memory_order_relaxed) == before) return true;
    }
    return populate(addr, len) && guest_read(addr, out, len);
}

bool AddressSpace::patch(uint64_t addr, const void* data, size_t len) {
    std::unique_lock<std::shared_mutex> held(lock_);
    const uint64_t start = page_down(addr), end = page_up(addr + len);
    if (!owns_range(start, end)) return false;
    for (uint64_t page = start; page < end; page += kPageSize)
        if (!pages::present(page)) return false;
    const pages::Access before = pages::access(start);
    pages::protect(start, end, pages::Access::Write);
    const bool ok = faults::copy(reinterpret_cast<void*>(addr), data, len);
    pages::protect(start, end, before);
    return ok;
}

bool AddressSpace::keep_for_libraries(uint64_t start, uint64_t length) {
    if (mmap(start, length, PROT_NONE_, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_NORESERVE_ | MAP_FIXED_NOREPLACE_, nullptr, 0, "[anon:libraries]") < 0) return false;
    std::unique_lock<std::shared_mutex> held(lock_);
    libraries_ = {start, start + length};
    return true;
}

std::string AddressSpace::maps_text() const {
    std::shared_lock<std::shared_mutex> held(lock_);
    std::string text;
    char line[512];
    for (const auto& [start, vma] : vmas_) {
        std::snprintf(line, sizeof line, "%llx-%llx %c%c%c%c %08llx %s %llu", (unsigned long long)vma.start,
                      (unsigned long long)vma.end, (vma.prot & PROT_READ_) ? 'r' : '-', (vma.prot & PROT_WRITE_) ? 'w' : '-',
                      (vma.prot & PROT_EXEC_) ? 'x' : '-', (vma.flags & MAP_SHARED_) ? 's' : 'p',
                      (unsigned long long)vma.offset, vma.file ? "fd:01" : "00:00",
                      vma.file ? (unsigned long long)vma.file->inode() : 0ull);
        text += line;
        if (!vma.name.empty()) {
            text.append(73 - std::min<size_t>(72, std::strlen(line)), ' ');
            text += vma.name;
        }
        text += '\n';
    }
    return text;
}

uint64_t AddressSpace::mapped_bytes() const {
    std::shared_lock<std::shared_mutex> held(lock_);
    uint64_t total = 0;
    for (const auto& [start, vma] : vmas_)
        if (vma.prot != PROT_NONE_ || start < libraries_.first || vma.end > libraries_.second) total += vma.end - vma.start;
    return total;
}

void AddressSpace::for_each(const std::function<void(const Vma&)>& visit) const {
    std::shared_lock<std::shared_mutex> held(lock_);
    for (const auto& [start, vma] : vmas_) visit(vma);
}

bool guest_read(uint64_t addr, void* out, size_t len) {
    if (!len) return true;
    addr = untag(addr);
    if (addr < 0x10000) return false;
    return faults::copy(out, reinterpret_cast<const void*>(addr), len);
}

bool guest_write(uint64_t addr, const void* data, size_t len) {
    if (!len) return true;
    addr = untag(addr);
    if (addr < 0x10000) return false;
    return faults::copy(reinterpret_cast<void*>(addr), data, len);
}

bool guest_string(uint64_t addr, std::string& out, size_t max) {
    addr = untag(addr);
    if (addr < 0x10000) return false;
    size_t n = 0;
    if (!faults::string_length(reinterpret_cast<const char*>(addr), max, &n)) return false;
    out.assign(reinterpret_cast<const char*>(addr), n);
    return true;
}

}  // namespace axrb
