// pages.h on Windows: where the guest's addresses are reserved.

#include "pages.h"

#include "../log.h"

#include <algorithm>

namespace axrb::pages {

namespace {
constexpr uint64_t kMinimumArena = 0x0000004000000000ull / 4;  // 64 GiB
constexpr uint64_t kReserveUnit = 64 * 1024;
}  // namespace

bool reserve(uint64_t preferred_base, uint64_t preferred_end, uint64_t& base, uint64_t& end) {
    if (VirtualAlloc(reinterpret_cast<void*>(preferred_base), preferred_end - preferred_base, MEM_RESERVE, PAGE_NOACCESS)) {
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
    if (!VirtualAlloc(reinterpret_cast<void*>(best), best_size, MEM_RESERVE, PAGE_NOACCESS)) return false;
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
