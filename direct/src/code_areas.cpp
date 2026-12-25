#include "code_areas.h"

#include "cpu.h"
#include "linux.h"
#include "log.h"
#include "memory.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>

namespace axrb {
using namespace linux_abi;

namespace {

constexpr uint64_t kWords = kPageSize / 4;
// Pages with translated code: compared at one change of the protection (4 MiB
// of code), and kept in all (34 MiB of memory). Beyond that everything is
// discarded, as without this file, and it starts anew.
constexpr size_t kMaxCompared = 1024;
constexpr size_t kMaxKept = 8192;
// Changed words at most this far apart are discarded as one range.
constexpr uint64_t kJoin = 64;

// A page of an area some translator has read from.
struct Page {
    uint32_t words[kWords] = {};     // as last read or compared
    uint64_t read[kWords / 64] = {};  // a bit for each word a translation was made from
    bool mixed = false;              // a word was read with two values, or could not be read
};

std::atomic<bool> g_keep{false};
std::atomic<bool> g_in_use{false};
std::mutex g_lock;                              // taken before the address space's lock
std::map<uint64_t, uint64_t> g_areas;           // start -> end
std::map<uint64_t, std::unique_ptr<Page>> g_pages;  // by address

bool in_area(uint64_t address) {
    auto it = g_areas.upper_bound(address);
    return it != g_areas.begin() && std::prev(it)->second > address;
}

bool all_in_areas(uint64_t start, uint64_t end) {
    for (uint64_t at = start; at < end;) {
        auto it = g_areas.upper_bound(at);
        if (it == g_areas.begin() || std::prev(it)->second <= at) return false;
        at = std::prev(it)->second;
    }
    return true;
}

void split_area(uint64_t at) {
    auto it = g_areas.lower_bound(at);
    if (it == g_areas.begin()) return;
    --it;
    if (it->second <= at) return;
    g_areas.emplace(at, it->second);
    it->second = at;
}

// False if there was nothing of an area in the range.
bool drop(uint64_t start, uint64_t end) {
    split_area(start);
    split_area(end);
    const auto first = g_areas.lower_bound(start), last = g_areas.lower_bound(end);
    if (first == last) return false;
    g_areas.erase(first, last);
    g_pages.erase(g_pages.lower_bound(start), g_pages.lower_bound(end));
    g_in_use.store(!g_areas.empty(), std::memory_order_release);
    return true;
}

// Discards the translations of the words of areas in [start, end) that changed.
// False: too many to compare.
bool discard_changed(uint64_t start, uint64_t end) {
    auto it = g_pages.lower_bound(start);
    const auto last = g_pages.lower_bound(end);
    if (static_cast<size_t>(std::distance(it, last)) > kMaxCompared) return false;
    uint64_t from = 0, to = 0;  // changed, not discarded yet
    const auto changed = [&](uint64_t a, uint64_t b) {
        if (to && a - to > kJoin) {
            invalidate_code(from, to - from);
            to = 0;
        }
        if (!to) from = a;
        to = b;
    };
    while (it != last) {
        const uint64_t address = it->first;
        Page& page = *it->second;
        uint32_t now[kWords];
        if (page.mixed || !guest_read(address, now, sizeof now)) {
            changed(address, address + kPageSize);
            it = g_pages.erase(it);
            continue;
        }
        if (std::memcmp(page.words, now, sizeof now) != 0) {
            for (uint64_t i = 0; i < kWords; ++i) {
                const uint64_t bit = 1ull << (i % 64);
                if (page.words[i] == now[i] || !(page.read[i / 64] & bit)) continue;
                page.read[i / 64] &= ~bit;
                changed(address + i * 4, address + i * 4 + 4);
            }
            std::memcpy(page.words, now, sizeof now);
        }
        ++it;
    }
    if (to) invalidate_code(from, to - from);
    return true;
}

// Null where the page belongs to no area, or when nothing is kept any more.
Page* page_for(uint64_t address) {
    if (!in_area(address)) return nullptr;
    const uint64_t start = page_down(address);
    auto it = g_pages.find(start);
    if (it != g_pages.end()) return it->second.get();
    if (g_pages.size() >= kMaxKept) {
        LOGI("cpu", "generated code: more than %zu MiB in use, translating all of it anew", kMaxKept * kPageSize >> 20);
        const auto areas = std::move(g_areas);
        g_areas.clear();
        g_pages.clear();
        g_in_use.store(false, std::memory_order_release);
        // Also what the calling translator is making.
        for (const auto& [from, to] : areas) invalidate_code(from, to - from);
        return nullptr;
    }
    return (g_pages[start] = std::make_unique<Page>()).get();
}

}  // namespace

void keep_code_areas(bool keep) { g_keep.store(keep, std::memory_order_relaxed); }
bool code_areas_kept() { return g_keep.load(std::memory_order_relaxed); }

// A translator that sees `false` here just before an area is taken in has its
// block discarded with the others: that is queued for its thread after the
// store of `true`, and carried out behind the block.
bool code_areas_in_use() { return g_in_use.load(std::memory_order_acquire); }

bool read_area_code(uint64_t address, uint32_t& word) {
    address = untag(address);
    std::lock_guard<std::mutex> held(g_lock);
    const bool readable = guest_read(address, &word, 4);
    Page* page = page_for(address);
    if (!page) return readable;
    const uint64_t i = address % kPageSize / 4, bit = 1ull << (i % 64);
    if (!readable || address % 4 || ((page->read[i / 64] & bit) && page->words[i] != word)) page->mixed = true;
    page->words[i] = word;
    page->read[i / 64] |= bit;
    return readable;
}

int64_t mprotect_code(uint64_t address, uint64_t length, uint32_t prot) {
    AddressSpace& space = address_space();
    const uint64_t end = address + page_up(length);
    const bool executable = (prot & PROT_EXEC_) != 0;
    if (end <= address || (!executable && !code_areas_in_use() && !space.any_exec(address, length)))
        return space.mprotect(address, length, prot);

    std::lock_guard<std::mutex> held(g_lock);
    const bool was_executable = space.any_exec(address, length);
    const int64_t result = space.mprotect(address, length, prot);
    if (result != 0) return result;
    if (all_in_areas(address, end)) {
        if (!executable) return 0;
        if (!(prot & PROT_WRITE_) && discard_changed(address, end)) return 0;
    }
    const bool dropped = drop(address, end);
    if (executable && !(prot & PROT_WRITE_) && space.private_memory(address, end - address)) {
        static bool logged = false;
        if (!logged) LOGI("cpu", "the app generates code: only what it changes is translated anew");
        logged = true;
        g_areas.emplace(address, end);
        g_in_use.store(true, std::memory_order_release);
    }
    if (executable || was_executable || dropped) invalidate_code(address, end - address);
    return 0;
}

void forget_code_area(uint64_t address, uint64_t length) {
    if (!code_areas_in_use()) return;
    const uint64_t start = page_down(address), end = page_up(address + length);
    std::lock_guard<std::mutex> held(g_lock);
    if (end > start && drop(start, end)) invalidate_code(start, end - start);
}

}  // namespace axrb
