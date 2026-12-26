// Host-side test of code_ranges.h: random flushes against a set of the 64-byte
// lines they name. Everything flushed has to be in the queue, nothing else
// unless the queue became too long, and it never may.
//   axrb-code-ranges-test [SEED]
// In the build: the target axrb-code-ranges-test, the test "code-ranges".
// Prints CODE_RANGES_PASS, or one line per failed check and a nonzero exit code.

#include "code_ranges.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <set>

using axrb::CodeRanges;

namespace {

int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition) && ++failures <= 20) std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
    } while (0)

constexpr uint64_t kBase = 0x7000000000ull, kLine = 64;

std::set<uint64_t> lines_of(const CodeRanges& queue) {
    std::set<uint64_t> lines;
    for (const auto& range : queue.ranges) {
        CHECK(range.first <= range.last && range.first % kLine == 0 && range.last % kLine == kLine - 1);
        for (uint64_t at = range.first; at <= range.last; at += kLine) lines.insert(at);
    }
    return lines;
}

void random_flushes(uint64_t seed) {
    std::mt19937_64 random(seed);
    const auto below = [&](uint64_t n) { return random() % n; };
    const uint64_t space = 1ull << (4 + below(14)), steps = 1 + below(6000), mostly_forwards = below(3);
    CodeRanges queue;
    std::set<uint64_t> expected;
    uint64_t at = 0;
    bool shortened = false;
    for (uint64_t i = 0; i < steps; ++i) {
        at = mostly_forwards && below(8) ? (at + 1) % space : below(space);
        const uint64_t length = below(16) ? 1 : 1 + below(20);
        const size_t before = queue.ranges.size();
        queue.add(kBase + at * kLine, length * kLine, true);
        shortened |= queue.ranges.size() < before;
        for (uint64_t k = 0; k < length; ++k) expected.insert(kBase + (at + k) * kLine);
        CHECK(queue.ranges.size() <= CodeRanges::kMost);
    }
    const std::set<uint64_t> lines = lines_of(queue);
    for (uint64_t line : expected) CHECK(lines.count(line));
    if (!shortened) CHECK(lines == expected);
    CHECK(*lines.begin() == *expected.begin() && *lines.rbegin() == *expected.rbegin());
}

}  // namespace

int main(int argc, char** argv) {
    const uint64_t seed = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1;
    CodeRanges queue;
    // A long flush, line by line, in both directions, and the same line again.
    for (uint64_t i = 0; i < 100000; ++i) queue.add(kBase + i * kLine, kLine, true);
    CHECK(queue.ranges.size() == 1 && queue.ranges[0].last == kBase + 100000 * kLine - 1);
    for (uint64_t i = 1; i < 1000; ++i) queue.add(kBase - i * kLine, kLine, true);
    CHECK(queue.ranges.size() == 1 && queue.ranges[0].first == kBase - 999 * kLine);
    for (int i = 0; i < 1000; ++i) queue.add(kBase, kLine, true);
    CHECK(queue.ranges.size() == 1);
    // Two places in turn need no more than two.
    queue = {};
    for (int i = 0; i < 100000; ++i) queue.add(kBase + i % 2 * 4096, kLine, true);
    CHECK(queue.ranges.size() <= CodeRanges::kMost && lines_of(queue).size() == 2);
    // The first and the last addresses, nothing, and a range that wraps around.
    queue = {};
    queue.add(~0ull - 63, 64, true);
    queue.add(0, 64, true);
    queue.add(4096, 0, true);
    queue.add(~0ull - 63, 128, true);
    CHECK(queue.ranges.size() == 2 && queue.ranges[0].last == ~0ull && queue.ranges[1].first == 0);
    // Ranges all over the address space still end up in few.
    queue = {};
    for (uint64_t i = 0; i < 100000; ++i) queue.add(i * 0x9e3779b97f4a7c15ull & ~63ull, 64, true);
    CHECK(queue.ranges.size() <= CodeRanges::kMost);
    // Everything.
    queue = {};
    queue.add(0, ~0ull, true);
    queue.add(~0ull - 63, 64, true);
    CHECK(queue.ranges.size() == 1 && queue.ranges[0].length() == ~0ull);
    queue = {};
    queue.add(kBase, 64, true);
    CHECK(queue.ranges[0].length() == 64);
    // Without joining, as they come.
    queue = {};
    for (int i = 0; i < 5000; ++i) queue.add(kBase + i * kLine, kLine, false);
    CHECK(queue.ranges.size() == 5000);

    for (uint64_t i = 0; i < 400; ++i) random_flushes(seed * 1000 + i);
    if (failures) std::printf("%d checks failed\n", failures);
    else std::puts("CODE_RANGES_PASS");
    return failures != 0;
}
