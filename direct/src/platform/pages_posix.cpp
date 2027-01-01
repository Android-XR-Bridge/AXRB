// pages.h on macOS and Linux: mmap and mprotect, and a byte of state for every
// 4 KiB page of the arena. Callers hold the address space's lock.

#include "pages.h"

#include "../log.h"

#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/vm_map.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

namespace axrb::pages {

namespace {

constexpr uint64_t kMinimumArena = 32ull << 30;
constexpr uint8_t kPresent = 0x80;  // with the Access in the low bits

uint64_t g_base = 0, g_end = 0;
// One byte a page. The table itself is lazy memory: a page of it covers 16 MiB.
std::atomic<uint8_t>* g_state = nullptr;
bool g_want_views = false;

std::atomic<uint8_t>& state(uint64_t address) { return g_state[(address - g_base) / kGuestPage]; }
bool in_arena(uint64_t address) { return address >= g_base && address < g_end; }
void* at(uint64_t address) { return reinterpret_cast<void*>(address); }

void* anonymous(void* where, uint64_t bytes, int protection, int flags) {
    return mmap(where, bytes, protection, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | flags, -1, 0);
}

int host_protection(Access access) {
    return access == Access::Write ? PROT_READ | PROT_WRITE : access == Access::Read ? PROT_READ : PROT_NONE;
}

// The widest access of a granule's pages; None also when nothing is present.
Access widest(uint64_t start) {
    uint8_t most = 0;
    for (uint64_t page = start; page < start + granule(); page += kGuestPage) {
        const uint8_t s = state(page).load(std::memory_order_relaxed);
        if (s & kPresent) most = std::max<uint8_t>(most, s & ~kPresent);
    }
    return static_cast<Access>(most);
}

bool any_present(uint64_t start) {
    for (uint64_t page = start; page < start + granule(); page += kGuestPage)
        if (state(page).load(std::memory_order_relaxed) & kPresent) return true;
    return false;
}

// Gives the granules of [start, end) the access their pages add up to, one
// call for a run of the same.
void apply(uint64_t start, uint64_t end) {
    for (uint64_t run = start; run < end;) {
        const Access access = widest(run);
        uint64_t stop = run + granule();
        while (stop < end && widest(stop) == access) stop += granule();
        if (mprotect(at(run), stop - run, host_protection(access)) != 0)
            LOGE("memory", "protecting %llx-%llx failed: %d", (unsigned long long)run, (unsigned long long)stop, errno);
        run = stop;
    }
}

// Puts filled pages in the place of absent ones, in one step for every other thread.
bool move_into_place(void* from, uint64_t to, uint64_t bytes) {
#ifdef __APPLE__
    vm_address_t target = to;
    vm_prot_t current = 0, most = 0;
    const kern_return_t kr = vm_remap(mach_task_self(), &target, bytes, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                                      reinterpret_cast<vm_address_t>(from), FALSE, &current, &most, VM_INHERIT_COPY);
    // The pages stay with the new mapping.
    munmap(from, bytes);
    return kr == KERN_SUCCESS && target == to;
#else
    return mremap(from, bytes, bytes, MREMAP_MAYMOVE | MREMAP_FIXED, at(to)) != MAP_FAILED;
#endif
}

}  // namespace

uint64_t granule() {
    static const uint64_t bytes = [] {
        uint64_t size = std::max<uint64_t>(static_cast<uint64_t>(sysconf(_SC_PAGESIZE)), kGuestPage);
        if (const char* text = std::getenv("AXRB_DIRECT_PAGE_GRANULE")) {
            const uint64_t asked = std::strtoull(text, nullptr, 0);
            if (asked > size && asked <= 65536 && !(asked & (asked - 1))) size = asked;
        }
        return size;
    }();
    return bytes;
}

bool reserve(uint64_t preferred_base, uint64_t preferred_end, uint64_t& base, uint64_t& end) {
    auto take = [&](uint64_t from, uint64_t to) {
        void* got = anonymous(at(from), to - from, PROT_NONE, 0);
        if (got == MAP_FAILED) return false;
        if (got != at(from)) {
            munmap(got, to - from);
            return false;
        }
        base = from;
        end = to;
        return true;
    };
    bool ok = take(preferred_base, preferred_end);
    // Apple Silicon keeps 64 to 448 GiB for the GPU, in every process; what is
    // left below 2^39 is the 64 GiB behind it. Other hosts: whatever a mapping
    // already there leaves above it.
    for (uint64_t from = preferred_base + (32ull << 30); !ok && from + kMinimumArena <= preferred_end; from += 32ull << 30)
        ok = take(from, preferred_end);
    if (!ok) {
        void* got = anonymous(nullptr, 2 * kMinimumArena, PROT_NONE, 0);
        if (got == MAP_FAILED) {
            LOGE("memory", "no free address range for the guest arena");
            return false;
        }
        base = granule_up(reinterpret_cast<uint64_t>(got));
        end = granule_down(reinterpret_cast<uint64_t>(got) + 2 * kMinimumArena);
        LOGW("memory", "the guest's memory is not below 2^39: engines that pack pointers may fail");
    }
    g_base = base;
    g_end = end;
    void* table = anonymous(nullptr, (end - base) / kGuestPage, PROT_READ | PROT_WRITE, 0);
    if (table == MAP_FAILED) return false;
    g_state = static_cast<std::atomic<uint8_t>*>(table);
    if (granule() != kGuestPage) LOGI("memory", "host pages of %llu KiB for the guest's 4 KiB pages", (unsigned long long)(granule() >> 10));
    return true;
}

void reserve_low(std::vector<std::pair<uint64_t, uint64_t>>&) {}

void want_views() { g_want_views = true; }

// With larger host pages a view would have to begin where both the guest's
// address and the file's offset allow it, and share its last page with nothing.
bool can_view() { return g_want_views && granule() == kGuestPage; }

bool view(uint64_t start, uint64_t end, void* file, uint64_t offset, uint64_t, bool, Access access) {
    const int descriptor = static_cast<int>(reinterpret_cast<intptr_t>(file));
    if (mmap(at(start), end - start, host_protection(access), MAP_SHARED | MAP_FIXED, descriptor, static_cast<off_t>(offset)) == MAP_FAILED)
        return false;
    for (uint64_t page = start; page < end; page += kGuestPage)
        state(page).store(kPresent | static_cast<uint8_t>(access), std::memory_order_release);
    return true;
}

bool present(uint64_t address) { return in_arena(address) && (state(address).load(std::memory_order_acquire) & kPresent); }

Access access(uint64_t address) { return in_arena(address) ? widest(granule_down(address)) : Access::None; }

void for_each_run(uint64_t start, uint64_t end, const std::function<void(uint64_t, uint64_t, bool)>& visit) {
    for (uint64_t run = start; run < end;) {
        const bool here = present(run);
        uint64_t stop = run + kGuestPage;
        while (stop < end && present(stop) == here) stop += kGuestPage;
        stop = std::min(stop, end);
        visit(run, stop, here);
        run = stop;
    }
}

bool publish(uint64_t start, uint64_t end, const std::vector<Piece>& pieces, const uint8_t* content) {
    void* filled = nullptr;
    if (content) {
        filled = anonymous(nullptr, end - start, PROT_READ | PROT_WRITE, 0);
        if (filled == MAP_FAILED) return false;
        std::memcpy(filled, content, end - start);
    }
    for (const Piece& piece : pieces)
        for (uint64_t page = std::max(piece.start, start); page < std::min(piece.end, end); page += kGuestPage)
            state(page).store(kPresent | static_cast<uint8_t>(piece.access), std::memory_order_release);
    if (!content) {
        apply(start, end);
        return true;
    }
    auto failed = [&] {
        for (uint64_t page = start; page < end; page += kGuestPage) state(page).store(0, std::memory_order_release);
        return false;
    };
    // The access first, while nobody else has the pages.
    const uint64_t offset = reinterpret_cast<uint64_t>(filled) - start;
    for (uint64_t run = start; run < end;) {
        const Access access = widest(run);
        uint64_t stop = run + granule();
        while (stop < end && widest(stop) == access) stop += granule();
        if (access != Access::Write) mprotect(at(run + offset), stop - run, host_protection(access));
        run = stop;
    }
#ifndef __APPLE__
    // mremap moves one mapping at a time.
    for (uint64_t run = start; run < end;) {
        const Access access = widest(run);
        uint64_t stop = run + granule();
        while (stop < end && widest(stop) == access) stop += granule();
        if (!move_into_place(at(run + offset), run, stop - run)) return failed();
        run = stop;
    }
    return true;
#else
    if (!move_into_place(filled, start, end - start)) return failed();
    // Each part keeps its access, but vm_remap reports only one: set again.
    apply(start, end);
    return true;
#endif
}

void publish_page(uint64_t page, Access access, const std::function<void(uint8_t*)>& fill) {
    const uint64_t home = granule_down(page);
    const bool writable = widest(home) == Access::Write;
    if (!writable) mprotect(at(home), granule(), PROT_READ | PROT_WRITE);
    fill(static_cast<uint8_t*>(at(page)));
    state(page).store(kPresent | static_cast<uint8_t>(access), std::memory_order_release);
    if (!writable || widest(home) != Access::Write) apply(home, home + granule());
}

void protect(uint64_t start, uint64_t end, Access access) {
    bool changed = false;
    for (uint64_t page = start; page < end; page += kGuestPage) {
        std::atomic<uint8_t>& s = state(page);
        const uint8_t wanted = kPresent | static_cast<uint8_t>(access), now = s.load(std::memory_order_relaxed);
        if (!(now & kPresent) || now == wanted) continue;
        s.store(wanted, std::memory_order_release);
        changed = true;
    }
    if (changed) apply(granule_down(start), granule_up(end));
}

void release(uint64_t start, uint64_t end, Which which) {
    if (which == Which::Views) return;  // private mappings are none here
    const uint64_t first = granule_down(start), last = granule_up(end);
    // Granules to give back in one call: those that had something and have nothing left.
    uint64_t run = 0;
    auto flush = [&](uint64_t stop) {
        if (!run) return;
        // A new mapping in their place: zeros when they are used again, and
        // the memory goes back to the system now.
        if (anonymous(at(run), stop - run, PROT_NONE, MAP_FIXED) == MAP_FAILED)
            LOGE("memory", "releasing %llx-%llx failed: %d", (unsigned long long)run, (unsigned long long)stop, errno);
        run = 0;
    };
    for (uint64_t home = first; home < last; home += granule()) {
        if (!any_present(home)) {
            flush(home);
            continue;
        }
        for (uint64_t page = std::max(home, start); page < std::min(home + granule(), end); page += kGuestPage)
            state(page).store(0, std::memory_order_release);
        if (any_present(home)) {
            flush(home);
            apply(home, home + granule());
        } else if (!run) {
            run = home;
        }
    }
    flush(last);
}

}  // namespace axrb::pages
