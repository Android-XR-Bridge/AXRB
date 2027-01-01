#pragma once
// The parts of the sampling profiler (profiler.cpp) that need no process to
// sample: its units, the sampling cadence, the cache of translated blocks and
// the mapping of guest addresses to a library's virtual addresses. Tested by
// tests/profiler_support.cpp.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace axrb::profiler {

// --- units --------------------------------------------------------------------
// Every weight is kept in microseconds of CPU until it is printed: dividing
// earlier loses the addresses and blocks that got less than a millisecond
// each, which together are most of a profile.
inline double to_ms(uint64_t microseconds) { return static_cast<double>(microseconds) / 1000.0; }
// Both in the same unit.
inline double percent(uint64_t part, uint64_t whole) { return whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0; }

// --- cadence ------------------------------------------------------------------
constexpr int kDefaultHz = 250, kMinHz = 1, kMaxHz = 1000;
// AXRB_DIRECT_PROFILE_HZ: samples per second, 1..1000 (the system timer's
// resolution). Anything that is not a number in that range gives the default.
inline int sampling_hz(const char* text) {
    if (!text || !*text) return kDefaultHz;
    char* end = nullptr;
    const double hz = std::strtod(text, &end);
    if (end == text || *end || !(hz >= kMinHz) || !(hz <= kMaxHz)) return kDefaultHz;
    return static_cast<int>(hz + 0.5);
}
// The time to the next sample: the interval, moved by up to a quarter either
// way so that sampling cannot stay in step with the game's frames. `random`
// is any 32 random bits.
inline uint64_t next_interval_us(int hz, uint32_t random) {
    const uint64_t interval = 1000000ull / static_cast<uint64_t>(hz);
    const uint64_t spread = interval / 2;
    return interval - spread / 2 + (spread ? random % (spread + 1) : 0);
}

// --- host modules ----------------------------------------------------------------
// Address ranges of the loaded images. contains() does not allocate.
class ModuleRanges {
public:
    void assign(std::vector<std::pair<uint64_t, uint64_t>> ranges) {
        ranges_ = std::move(ranges);
        std::sort(ranges_.begin(), ranges_.end());
    }
    bool contains(uint64_t ip) const {
        auto after = std::upper_bound(ranges_.begin(), ranges_.end(), ip,
                                      [](uint64_t value, const auto& range) { return value < range.first; });
        return after != ranges_.begin() && ip < std::prev(after)->second;
    }
    size_t size() const { return ranges_.size(); }

private:
    std::vector<std::pair<uint64_t, uint64_t>> ranges_;
};

// --- translated blocks -------------------------------------------------------------
// FNV-1a; never 0, which stands for "no hash".
inline uint64_t code_hash(const uint8_t* bytes, size_t size) {
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
    return hash ? hash : 1;
}

struct TranslatedBlock {
    uint64_t start = 0, end = 0;  // host code
    uint64_t guest_pc = 0;
    uint64_t hash = 0;            // of the host code when the block was found
    int tier = 0;                 // 0 Dynarmic; Digitalis: 1 first tier, 2 optimized
};

// The translated blocks of one thread's translator that samples were found
// in, by host address. Finding a block in the translator itself needs the
// thread stopped and searches every block; here it is a binary search that
// does not allocate, so a block is searched for once.
class BlockIndex {
public:
    static constexpr size_t kMost = 200000;
    const TranslatedBlock* find(uint64_t ip) const {
        auto after = std::upper_bound(blocks_.begin(), blocks_.end(), ip,
                                      [](uint64_t value, const TranslatedBlock& block) { return value < block.start; });
        if (after == blocks_.begin()) return nullptr;
        const TranslatedBlock& block = *std::prev(after);
        return ip < block.end ? &block : nullptr;
    }
    // Replaces whatever the block's host code overlaps: the translator reused
    // the addresses. False when the index is full or the block is empty.
    bool insert(const TranslatedBlock& block) {
        if (block.end <= block.start) return false;
        auto first = std::lower_bound(blocks_.begin(), blocks_.end(), block.start,
                                      [](const TranslatedBlock& known, uint64_t value) { return known.end <= value; });
        auto last = first;
        while (last != blocks_.end() && last->start < block.end) ++last;
        first = blocks_.erase(first, last);
        if (blocks_.size() >= kMost) return false;
        blocks_.insert(first, block);
        return true;
    }
    size_t size() const { return blocks_.size(); }

private:
    std::vector<TranslatedBlock> blocks_;  // sorted, not overlapping
};

// --- guest addresses ----------------------------------------------------------------
// A PT_LOAD segment of a library.
struct ElfLoad {
    uint64_t offset = 0, vaddr = 0, file_size = 0, memory_size = 0;
};
constexpr uint64_t kGuestPage = 4096;

// The PT_LOAD segments of an ELF64 little-endian image whose first `size`
// bytes are at `image` (the header and the program headers are in a library's
// first page or pages). Empty if it is not one or the headers are cut off.
inline std::vector<ElfLoad> elf_loads(const uint8_t* image, size_t size) {
    std::vector<ElfLoad> loads;
    auto field = [&](size_t at, size_t bytes) {
        uint64_t value = 0;
        std::memcpy(&value, image + at, bytes);
        return value;
    };
    if (size < 64 || std::memcmp(image, "\x7f" "ELF", 4) != 0 || image[4] != 2 || image[5] != 1) return loads;
    const uint64_t table = field(0x20, 8), entry_size = field(0x36, 2), count = field(0x38, 2);
    if (entry_size < 56 || table > size) return loads;
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t at = table + i * entry_size;
        if (at + 56 > size) return {};
        if (field(at, 4) != 1) continue;  // PT_LOAD
        loads.push_back({field(at + 8, 8), field(at + 16, 8), field(at + 32, 8), field(at + 40, 8)});
    }
    return loads;
}

// What to add to a file offset for its virtual address, for a mapping of
// `length` bytes of the file from `file_offset`: the difference of the segment
// the mapping has most of. (A segment is mapped in whole pages, so a mapping's
// first and last page can also hold bytes of the neighbouring segments; by a
// single offset the segment would be ambiguous there.) False if the mapping
// has nothing of any segment.
inline bool elf_vaddr_delta(const std::vector<ElfLoad>& loads, uint64_t file_offset, uint64_t length, uint64_t* delta) {
    uint64_t most = 0;
    for (const auto& load : loads) {
        const uint64_t first = std::max(load.offset, file_offset);
        const uint64_t last = std::min(load.offset + load.file_size, file_offset + length);
        if (last <= first || last - first <= most) continue;
        most = last - first;
        *delta = load.vaddr - load.offset;
    }
    return most != 0;
}

}  // namespace axrb::profiler
