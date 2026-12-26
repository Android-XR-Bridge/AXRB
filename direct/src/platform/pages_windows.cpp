// pages.h on Windows: where the guest's addresses are reserved.

#include "pages.h"

#include "../log.h"

#include <algorithm>
#include <map>

namespace axrb::pages {

namespace {
constexpr uint64_t kMinimumArena = 0x0000004000000000ull / 4;  // 64 GiB
constexpr uint64_t kReserveUnit = 64 * 1024;

// Views in the middle of the arena need placeholders, which Windows has since
// 10 1803: the arena is one, filled with an ordinary reservation, and a part
// of it can be emptied again for a view.
decltype(&::VirtualAlloc2) g_allocate = nullptr;
decltype(&::MapViewOfFile3) g_map = nullptr;
decltype(&::UnmapViewOfFile2) g_unmap = nullptr;
bool g_can_view = false;
std::map<uint64_t, uint64_t> g_views;  // end by start; under the address space's lock

void* at(uint64_t address) { return reinterpret_cast<void*>(address); }

bool fill_placeholder(uint64_t start, uint64_t end) {
    return g_allocate(nullptr, at(start), end - start, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0) != nullptr;
}

bool reserve_at(uint64_t start, uint64_t end) {
    if (g_allocate && g_allocate(nullptr, at(start), end - start, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) {
        if (fill_placeholder(start, end)) return g_can_view = true;
        VirtualFree(at(start), 0, MEM_RELEASE);
    }
    return VirtualAlloc(at(start), end - start, MEM_RESERVE, PAGE_NOACCESS) != nullptr;
}

// Visits [start, end) in parts of one state and one allocation.
template <class F>
bool each_part(uint64_t start, uint64_t end, F&& visit) {
    for (uint64_t from = start; from < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(at(from), &info, sizeof info)) return false;
        const uint64_t to = std::min(reinterpret_cast<uint64_t>(info.BaseAddress) + info.RegionSize, end);
        if (!visit(from, to, info)) return false;
        from = to;
    }
    return true;
}
}  // namespace

bool g_divided = false;

void want_views() {
    const HMODULE base = GetModuleHandleW(L"kernelbase.dll");
    g_allocate = reinterpret_cast<decltype(g_allocate)>(GetProcAddress(base, "VirtualAlloc2"));
    g_map = reinterpret_cast<decltype(g_map)>(GetProcAddress(base, "MapViewOfFile3"));
    g_unmap = reinterpret_cast<decltype(g_unmap)>(GetProcAddress(base, "UnmapViewOfFile2"));
    if (!g_map || !g_unmap) g_allocate = nullptr;
}

bool can_view() { return g_can_view; }

bool commit_parts(uint64_t start, uint64_t end) {
    return each_part(start, end, [](uint64_t from, uint64_t to, const MEMORY_BASIC_INFORMATION&) {
        return VirtualAlloc(at(from), to - from, MEM_COMMIT, PAGE_READWRITE) != nullptr;
    });
}

void protect_parts(uint64_t start, uint64_t end, Access access) {
    each_part(start, end, [&](uint64_t from, uint64_t to, const MEMORY_BASIC_INFORMATION& info) {
        DWORD old = 0;
        if (info.State == MEM_COMMIT) VirtualProtect(at(from), to - from, host_protection(access), &old);
        return true;
    });
}

void release_parts(uint64_t start, uint64_t end) {
    each_part(start, end, [](uint64_t from, uint64_t to, const MEMORY_BASIC_INFORMATION& info) {
        if (info.State != MEM_COMMIT) return true;
        const auto view = g_views.find(reinterpret_cast<uint64_t>(info.AllocationBase));
        if (view == g_views.end()) {
            VirtualFree(at(from), to - from, MEM_DECOMMIT);
            return true;
        }
        if (!g_unmap(GetCurrentProcess(), at(view->first), MEM_PRESERVE_PLACEHOLDER) || !fill_placeholder(view->first, view->second))
            LOGE("memory", "taking back a view at %llx failed: %lu", (unsigned long long)view->first, GetLastError());
        g_views.erase(view);
        return true;
    });
}

bool view(uint64_t start, uint64_t end, void* file, uint64_t offset, uint64_t bytes, bool writable, Access access) {
    const HANDLE section = CreateFileMappingW(file, nullptr, writable ? PAGE_READWRITE : PAGE_READONLY, 0, 0, nullptr);
    if (!section) return false;
    g_divided = true;
    // The view ends with the file, not with the file's last page.
    const uint64_t size = std::min(end - start, bytes - offset);
    const bool empty = VirtualFree(at(start), end - start, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
    const bool ok = empty && g_map(section, nullptr, at(start), offset, size, MEM_REPLACE_PLACEHOLDER,
                                   writable ? PAGE_READWRITE : PAGE_READONLY, nullptr, 0);
    const DWORD error = GetLastError();
    CloseHandle(section);
    if (!ok) {
        if (empty) fill_placeholder(start, end);
        SetLastError(error);
        return false;
    }
    g_views[start] = end;
    if (access != (writable ? Access::Write : Access::Read)) protect(start, end, access);
    return true;
}

bool reserve(uint64_t preferred_base, uint64_t preferred_end, uint64_t& base, uint64_t& end) {
    if (reserve_at(preferred_base, preferred_end)) {
        base = preferred_base;
        end = preferred_end;
        return true;
    }
    // Something already lives there (Windows puts stacks at random places
    // below 2^39): take the largest free span below 2^39, of a span that
    // goes on beyond it the part below; then anywhere, as long as it is
    // big enough to be useful.
    uint64_t best = 0, best_size = 0;
    for (const uint64_t limit : {preferred_end, uint64_t{0x00007ff000000000ull}}) {
        for (uint64_t at = 0x10000; at < limit;) {
            MEMORY_BASIC_INFORMATION info{};
            if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info)) break;
            const uint64_t region = reinterpret_cast<uint64_t>(info.BaseAddress), size = info.RegionSize;
            const uint64_t start = (region + 0xffffffull) & ~0xffffffull, stop = std::min(region + size, limit);
            if (info.State == MEM_FREE && stop > start && stop - start > best_size) {
                best = start;
                best_size = stop - start;
            }
            at = region + size;
        }
        if (best_size >= kMinimumArena) break;
    }
    if (best_size < kMinimumArena) {
        LOGE("memory", "no free address range for the guest arena");
        return false;
    }
    best_size = std::min<uint64_t>(best_size, preferred_end - preferred_base);
    if (!reserve_at(best, best + best_size)) return false;
    base = best;
    end = best + best_size;
    return true;
}

void reserve_low(std::vector<std::pair<uint64_t, uint64_t>>& ranges) {
    // Free ranges only, without ever replacing Windows-owned mappings.
    for (uint64_t at = 0x10000; at < 0x100000000ull;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info)) break;
        uint64_t stop = std::min<uint64_t>(reinterpret_cast<uint64_t>(info.BaseAddress) + info.RegionSize, 0x100000000ull);
        uint64_t start = (at + kReserveUnit - 1) & ~(kReserveUnit - 1);
        if (info.State == MEM_FREE && stop > start && VirtualAlloc(reinterpret_cast<void*>(start), stop - start, MEM_RESERVE, PAGE_NOACCESS)) {
            ranges.emplace_back(start, stop);
            LOGI("memory", "guest low arena %llx-%llx", (unsigned long long)start, (unsigned long long)stop);
        }
        if (stop <= at) break;
        at = stop;
    }
}

}  // namespace axrb::pages
