#pragma once
// The ranges of guest code whose translations a thread still has to discard.
//
// Android flushes the instruction cache one 64-byte line at a time, and every
// line is queued for every thread. A thread that sleeps takes nothing from its
// queue: 48 MiB of flushed code were 16 MiB of entries for each such thread,
// and seconds of work when it woke up. Here a range that touches the last one
// extends it, and a queue that grows long is sorted and its neighbours joined,
// first those that touch, then those with the smallest gaps between them. More
// may be discarded than was asked for, never less.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace axrb {

struct CodeRanges {
    struct Range {
        uint64_t first, last;  // both included
        // Of all addresses: without the last one, instead of 0.
        uint64_t length() const { return last - first == ~0ull ? ~0ull : last - first + 1; }
    };
    static constexpr size_t kMost = 1024;

    // Joins: false keeps every range as it comes.
    void add(uint64_t address, uint64_t length, bool join) {
        const uint64_t last = address + length - 1;
        if (!length || last < address) return;  // nothing, or beyond the end of the addresses
        if (join && !ranges.empty() && touch(ranges.back(), {address, last}, 0)) {
            ranges.back() = {std::min(ranges.back().first, address), std::max(ranges.back().last, last)};
            return;
        }
        if (join && ranges.size() >= kMost) shorten();
        ranges.push_back({address, last});
    }

    std::vector<Range> ranges;

private:
    // At most `gap` bytes between them.
    static bool touch(const Range& a, const Range& b, uint64_t gap) {
        return a.first > b.last ? a.first - b.last - 1 <= gap : b.first <= a.last || b.first - a.last - 1 <= gap;
    }
    // To half of what is allowed, so that this happens at every 512th range at most.
    void shorten() {
        std::sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) { return a.first < b.first; });
        for (uint64_t gap = 0; ranges.size() > kMost / 2; gap = !gap ? 64 : gap > ~0ull / 4 ? ~0ull : gap * 4) {
            size_t kept = 0;
            for (size_t i = 1; i < ranges.size(); ++i) {
                if (touch(ranges[kept], ranges[i], gap)) ranges[kept].last = std::max(ranges[kept].last, ranges[i].last);
                else ranges[++kept] = ranges[i];
            }
            ranges.resize(kept + 1);
        }
    }
};

}  // namespace axrb
