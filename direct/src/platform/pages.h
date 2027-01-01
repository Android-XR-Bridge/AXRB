#pragma once
// The pages behind the guest's memory (memory.cpp): address ranges reserved
// for it, in which pages are absent (any access faults) or present with the
// access their mapping allows.
//
// Windows keeps that state itself: absent is reserved, present is committed.
// Elsewhere it is a table here, because the host cannot be asked cheaply, and
// because its pages can be larger than the guest's 4 KiB: Apple Silicon has 16
// KiB. Such a host page (a "granule" below) is absent or present as a whole.
// The rule that makes this invisible to the guest: when a granule is present,
// every page on it that some mapping lets the guest use is present, with its
// content. Its access is the widest any of its pages has, so a neighbour of a
// writable page may be written although its own mapping says no.

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace axrb::pages {

constexpr uint64_t kGuestPage = 4096;

enum class Access : uint8_t { None, Read, Write };  // Write: read and write

// Reserves [base, end) with nothing present: the preferred range, or as much
// as can be had below it. False when there is no useful range.
bool reserve(uint64_t preferred_base, uint64_t preferred_end, uint64_t& base, uint64_t& end);
// Called before reserve(): the arena is to have room for views (below).
void want_views();
// Whether it has. Not on Windows before 10 1803, nor where the host's pages
// are larger than the guest's.
bool can_view();
// Makes absent pages present as a view of a file (an os::File of `bytes`
// bytes, open for writing if `writable`), not as a copy: all views of a file,
// and reads and writes of the file, see one another. `start` lies before the
// end of the file, `end` at most on the page behind it, and for_each_run
// reports the pages as one run. False: nothing changed.
bool view(uint64_t start, uint64_t end, void* file, uint64_t offset, uint64_t bytes, bool writable, Access access);
// What release() below gives back: all pages, only those that are no view of a
// file, or only the views.
enum class Which : uint8_t { All, Own, Views };
// Free ranges below 4 GiB (Windows only, for ART's compressed references).
void reserve_low(std::vector<std::pair<uint64_t, uint64_t>>& ranges);

#ifdef _WIN32

inline bool present(uint64_t address) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof info)) return false;
    return info.State == MEM_COMMIT;
}

// Of a page that is present.
inline Access access(uint64_t address) {
    MEMORY_BASIC_INFORMATION info{};
    VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof info);
    return info.Protect == PAGE_READWRITE ? Access::Write : info.Protect == PAGE_READONLY ? Access::Read : Access::None;
}

// Visits maximal runs of pages in [start, end): visit(start, end, present).
template <class F>
void for_each_run(uint64_t start, uint64_t end, F&& visit) {
    uint64_t at = start;
    while (at < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info)) break;
        const uint64_t stop = reinterpret_cast<uint64_t>(info.BaseAddress) + info.RegionSize;
        const uint64_t run_end = stop < end ? stop : end;
        visit(at, run_end, info.State == MEM_COMMIT);
        at = run_end;
    }
}

// Since the first view the arena is several allocations to Windows, and one
// call must not span two: these make a call for each.
extern bool g_divided;
bool commit_parts(uint64_t start, uint64_t end, Access access);
void protect_parts(uint64_t start, uint64_t end, Access access);
void release_parts(uint64_t start, uint64_t end, Which which);

inline DWORD host_protection(Access access) {
    return access == Access::Write ? PAGE_READWRITE : access == Access::Read ? PAGE_READONLY : PAGE_NOACCESS;
}

// Makes absent pages present: zeros.
inline bool commit(uint64_t start, uint64_t end, Access access = Access::Write) {
    return VirtualAlloc(reinterpret_cast<void*>(start), end - start, MEM_COMMIT, host_protection(access)) != nullptr ||
           (g_divided && commit_parts(start, end, access));
}

// Memory outside the arena, in which the content of pages is put together.
class Content {
public:
    explicit Content(uint64_t bytes);  // zeros
    ~Content();
    Content(const Content&) = delete;
    Content& operator=(const Content&) = delete;
    uint8_t* data() const { return data_; }  // null: none to be had

private:
    friend bool publish(uint64_t start, uint64_t end, const Content& content, uint64_t offset, Access access);
    std::shared_ptr<void> memory_;
    uint8_t* data_ = nullptr;
};
// Makes absent pages present that hold what `content` does from `offset` on: no
// other thread sees a page before its content. The memory itself changes hands,
// so nobody may write to `content` after this. Only when can_view(); `start` and
// `end` as for view(). False: nothing changed.
bool publish(uint64_t start, uint64_t end, const Content& content, uint64_t offset, Access access);

// Of pages that are all present.
inline void protect(uint64_t start, uint64_t end, Access access) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(start), end - start, host_protection(access), &old) && g_divided)
        protect_parts(start, end, access);
}

// protect() without knowing whether the pages are present: false, and nothing
// has changed, if one is not. VirtualQuery, which could tell, looks at every
// page from `start` to the end of the committed ones, however few are asked for.
inline bool protect_if_present(uint64_t start, uint64_t end, Access access) {
    DWORD old = 0;
    return VirtualProtect(reinterpret_cast<void*>(start), end - start, host_protection(access), &old) != 0;
}

// Of a view of a file also the pages outside the range become absent: the next
// touch brings them back.
inline void release(uint64_t start, uint64_t end, Which which = Which::All) {
    if (which == Which::Views) {
        if (g_divided) release_parts(start, end, which);
    } else if (!VirtualFree(reinterpret_cast<void*>(start), end - start, MEM_DECOMMIT) && g_divided) {
        release_parts(start, end, which);
    }
}

#else

// Bytes of a host page, at least a guest page. AXRB_DIRECT_PAGE_GRANULE=16384
// makes a host with 4 KiB pages behave like Apple Silicon, for tests.
uint64_t granule();
inline uint64_t granule_down(uint64_t v) { return v & ~(granule() - 1); }
inline uint64_t granule_up(uint64_t v) { return (v + granule() - 1) & ~(granule() - 1); }

bool present(uint64_t address);
// What the host page of `address` allows (the widest of its pages').
Access access(uint64_t address);

void for_each_run(uint64_t start, uint64_t end, const std::function<void(uint64_t, uint64_t, bool)>& visit);

struct Piece {
    uint64_t start, end;
    Access access;
};
// Makes the pages of `pieces` present, on granules [start, end) that are all
// absent. `content` (end - start bytes) is what they hold; null: zeros. No
// other thread sees a page before its content.
bool publish(uint64_t start, uint64_t end, const std::vector<Piece>& pieces, const uint8_t* content);
// Makes one absent page on a granule that is present present itself. `fill`
// writes its 4096 bytes, which hold anything before.
void publish_page(uint64_t page, Access access, const std::function<void(uint8_t*)>& fill);
// Of those pages in the range that are present.
void protect(uint64_t start, uint64_t end, Access access);
void release(uint64_t start, uint64_t end, Which which = Which::All);

#endif

}  // namespace axrb::pages
