// Host-side test of code_areas.cpp: which translations of an app's generated
// code are discarded when it changes the protection of its area. The real
// address space, and translators that only remember what they read: a "block" is
// a list of addresses with the words found there, a thread's cache is the
// blocks it has, and invalidate_code queues ranges for every thread as cpu.cpp
// does. Running a block compares each of its words with the memory, so a
// translation that should have been discarded fails the test.
//   axrb-code-areas-test [SECONDS [SEED]]
// In the build: the target axrb-code-areas-test, the test "code-areas".
// Prints CODE_AREAS_PASS, or one line per failed check and a nonzero exit code.

#include "code_areas.h"
#include "cpu.h"
#include "linux.h"
#include "memory.h"
#include "platform/faults.h"
#include "platform/os.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <set>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace axrb;
using namespace axrb::linux_abi;

namespace {

std::atomic<int> failures{0};
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++failures <= 20) std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
            std::fflush(stdout); \
        } \
    } while (0)

using Range = std::pair<uint64_t, uint64_t>;  // address, length

// A thread's translator.
struct Translator {
    struct Block {
        std::vector<std::pair<uint64_t, uint32_t>> words;
        bool complete = true;  // every word could be read
    };
    std::unordered_map<uint64_t, Block> blocks;
    std::mutex lock;  // of the queue
    std::vector<Range> queue;

    // What Dynarmic does behind the block it is making, before the next runs.
    void apply() {
        std::vector<Range> ranges;
        {
            std::lock_guard<std::mutex> held(lock);
            ranges.swap(queue);
        }
        for (auto [address, length] : ranges)
            std::erase_if(blocks, [&](const auto& item) {
                for (auto [at, word] : item.second.words)
                    if (at < address + length && at + 4 > address) return true;
                return false;
            });
    }
    // GuestCpu::MemoryReadCode.
    static bool fetch(uint64_t address, uint32_t& word) {
        word = 0;
        return address_space().populate(address, 4) &&
               (code_areas_in_use() ? read_area_code(address, word) : guest_read(address, &word, 4));
    }
    Block& translate(uint64_t pc, int count, uint64_t ahead, int count_ahead) {
        Block block;
        for (int i = 0; i < count + count_ahead; ++i) {
            const uint64_t at = i < count ? pc + 4ull * i : ahead + 4ull * (i - count);
            uint32_t word;
            const bool ok = fetch(at, word);
            block.words.emplace_back(at, word);
            if (!ok) block.complete = false;
        }
        return blocks[pc] = std::move(block);
    }
};

std::mutex g_translators_lock;
std::set<Translator*> g_translators;
std::function<void()> g_during_discard;  // called once

struct Attached {
    Translator& t;
    explicit Attached(Translator& translator) : t(translator) {
        std::lock_guard<std::mutex> held(g_translators_lock);
        g_translators.insert(&t);
    }
    ~Attached() {
        std::lock_guard<std::mutex> held(g_translators_lock);
        g_translators.erase(&t);
    }
};

}  // namespace

// What the sources under test need from the rest of the runtime.
namespace axrb {
std::atomic<uint64_t> g_syscall_counts[512];
void invalidate_code(uint64_t address, uint64_t length) {
    {
        std::lock_guard<std::mutex> held(g_translators_lock);
        for (Translator* t : g_translators) {
            std::lock_guard<std::mutex> queue(t->lock);
            t->queue.emplace_back(address, length);
        }
    }
    if (g_during_discard) std::exchange(g_during_discard, nullptr)();
}
}  // namespace axrb

namespace {

#ifdef _WIN32
LONG CALLBACK first_touch(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    return address_space().handle_fault(record->ExceptionInformation[1], record->ExceptionInformation[0] == 1, false)
               ? EXCEPTION_CONTINUE_EXECUTION
               : EXCEPTION_CONTINUE_SEARCH;
}
#endif

constexpr uint32_t RW = PROT_READ_ | PROT_WRITE_, RX = PROT_READ_ | PROT_EXEC_, RWX = RW | PROT_EXEC_;
constexpr uint32_t kPrivate = MAP_PRIVATE_ | MAP_ANONYMOUS_;

// The kernel's calls (kernel.cpp, sys_memory).
int64_t protect(uint64_t address, uint64_t length, uint32_t prot) {
    if (code_areas_kept()) return mprotect_code(address, length, prot);
    const bool exec = address_space().any_exec(address, length);
    const int64_t r = address_space().mprotect(address, length, prot);
    if (r == 0 && (exec || (prot & PROT_EXEC_))) invalidate_code(address, page_up(length));
    return r;
}
void unmap(uint64_t address, uint64_t length) {
    forget_code_area(address, length);
    const bool exec = address_space().any_exec(address, length);
    address_space().munmap(address, length);
    if (exec) invalidate_code(address, page_up(length));
}
uint64_t map(uint64_t length, uint32_t prot, uint32_t flags = kPrivate, uint64_t at = 0, const char* name = nullptr) {
    if (flags & MAP_FIXED_) {
        forget_code_area(at, length);
        if (address_space().any_exec(at, length)) invalidate_code(at, page_up(length));
    }
    const int64_t r = address_space().mmap(at, length, prot, flags, nullptr, 0, name);
    CHECK(r > 0);
    return static_cast<uint64_t>(r);
}
uint32_t& word(uint64_t address) { return *reinterpret_cast<uint32_t*>(address); }

bool current(const Translator::Block& block) {
    for (auto [at, value] : block.words)
        if (word(at) != value) return false;
    return true;
}

// What exactly is discarded, one thread.
void test_rules() {
    Translator t;
    Attached attached(t);
    constexpr uint64_t kSize = 64 << 10;
    // Protects [offset, +length) and returns the ranges discarded.
    const auto change = [&](uint64_t area, uint64_t offset, uint64_t length, uint32_t prot) {
        t.apply();
        CHECK(protect(area + offset, length, prot) == 0);
        std::vector<Range> ranges = t.queue;
        for (Range& r : ranges) r.first -= area;
        t.apply();
        return ranges;
    };
    const std::vector<Range> none, all{{0, kSize}};

    uint64_t a = map(kSize, RW);
    for (uint64_t i = 0; i < kSize / 4; ++i) word(a + i * 4) = static_cast<uint32_t>(i);
    CHECK(!code_areas_in_use());
    CHECK(change(a, 0, kSize, RX) == all);  // taken in
    CHECK(code_areas_in_use());
    CHECK(change(a, 0, kSize, RW) == none);
    CHECK(change(a, 0, kSize, RX) == none);
    t.translate(a + 0x100, 16, 0, 0);
    t.translate(a + 0x1ff0, 8, 0, 0);  // over the end of a page
    t.translate(a + 0x3000, 4, a + 0x5000, 3);
    // Nothing changed; what changed was never translated; it changed and changed back.
    CHECK(change(a, 0, kSize, RW) == none);
    CHECK(change(a, 0, kSize, RX) == none);
    CHECK(change(a, 0, kSize, RW) == none);
    word(a + 0x140) = 1, word(a + 0xfc) = 2, word(a + 0x8000) = 3;
    word(a + 0x100) ^= 1, word(a + 0x100) ^= 1;
    CHECK(change(a, 0, kSize, RX) == none);
    CHECK(t.blocks.size() == 3);
    // Only the words that did; near ones together.
    change(a, 0, kSize, RW);
    word(a + 0x104) = 1, word(a + 0x13c) = 1, word(a + 0x2008) = 2, word(a + 0x5008) = 3;
    CHECK((change(a, 0, kSize, RX) == std::vector<Range>{{0x104, 0x3c}, {0x2008, 4}, {0x5008, 4}}));
    CHECK(t.blocks.empty());
    // They count as read again only when they are.
    change(a, 0, kSize, RW);
    word(a + 0x104) = 5;
    CHECK(change(a, 0, kSize, RX) == none);
    // The first and the last word of a page.
    t.translate(a + 0x1000, 0x400, 0, 0);
    change(a, 0, kSize, RW);
    word(a + 0x1000) ^= 1u << 31, word(a + 0x1ffc) ^= 1;
    CHECK((change(a, 0, kSize, RX) == std::vector<Range>{{0x1000, 4}, {0x1ffc, 4}}));
    // Part of an area: only that part may have changed.
    t.translate(a + 0x1000, 4, 0, 0);
    t.translate(a + 0x2000, 4, 0, 0);
    CHECK(change(a, 0x1000, 0x1000, RW) == none);
    word(a + 0x100c) = 7;
    CHECK(change(a, 0x1000, 0x1000, RX) == (std::vector<Range>{{0x100c, 4}}));
    // By other ways round: no access at all, only readable, in two halves.
    change(a, 0, kSize, RW);
    word(a + 0x2004) = 8;
    CHECK(change(a, 0, kSize, PROT_NONE_) == none);
    CHECK(change(a, 0, kSize, PROT_READ_) == none);
    CHECK(change(a, kSize / 2, kSize / 2, RX) == none);
    CHECK(change(a, 0, kSize / 2, RX) == (std::vector<Range>{{0x2004, 4}}));
    // Pages given back read as zeros.
    t.translate(a + 0x3000, 4, 0, 0);
    change(a, 0, kSize, RW);
    CHECK(address_space().madvise(a + 0x3000, 0x1000, MADV_DONTNEED_) == 0);
    CHECK(change(a, 0, kSize, RX) == (std::vector<Range>{{0x3000, 16}}));
    // A word read while it was written, with two values: the whole page.
    change(a, 0, kSize, RW);
    t.translate(a + 0x4000, 1, 0, 0);
    word(a + 0x4000) ^= 1;
    t.translate(a + 0x4000, 1, 0, 0);
    word(a + 0x4000) ^= 1;
    CHECK(change(a, 0, kSize, RX) == (std::vector<Range>{{0x4000, 0x1000}}));
    // A word that could not be read is one, too.
    const uint64_t hidden = ((a + 0x6000 + 0x3fff) & ~0x3fffull) - a;  // a whole page of any host
    change(a, hidden, 0x4000, PROT_NONE_);
    CHECK(!t.translate(a + hidden, 1, 0, 0).complete);
    CHECK(change(a, hidden, 0x4000, RX) == (std::vector<Range>{{hidden, 0x1000}}));
    // Writable and executable: as without areas.
    CHECK(change(a, 0, kSize, RWX) == all);
    CHECK(!code_areas_in_use());
    CHECK(change(a, 0, kSize, RW) == all);
    CHECK(change(a, 0, kSize, RW) == none);
    // More than an area.
    CHECK(change(a, 0, kSize / 2, RX) == (std::vector<Range>{{0, kSize / 2}}));
    CHECK(change(a, 0, kSize, RW) == all);
    CHECK(change(a, 0, kSize, RX) == all);
    // Unmapped while it is not executable, and something else there.
    t.translate(a + 0x1000, 4, 0, 0);
    change(a, 0, kSize, RW);
    unmap(a + 0x1000, 0x1000);
    CHECK((t.queue == std::vector<Range>{{a + 0x1000, 0x1000}}));
    map(0x1000, RWX, kPrivate | MAP_FIXED_, a + 0x1000);
    CHECK(!code_areas_in_use() || change(a, 0, 0x1000, RX) == none);
    CHECK(change(a, 0, kSize, RX) == all);
    CHECK(protect(a + 0x800, 0x1000, RW) == -EINVAL_);
    CHECK(protect(a, 1ull << 40, RW) == -ENOMEM_);
    CHECK(change(a, 0, kSize, RX) == none);
    unmap(a, kSize);
    CHECK(!code_areas_in_use());

    // Memory that is not kept: a stack, shared memory, a library's segment.
    for (uint64_t b : {map(kSize, RW, kPrivate | MAP_STACK_), map(kSize, RW, MAP_SHARED_ | MAP_ANONYMOUS_), map(kSize, RW, kPrivate, 0, "/data/lib.so")}) {
        for (int i = 0; i < 2; ++i) {
            CHECK(change(b, 0, kSize, RX) == all);
            CHECK(change(b, 0, kSize, RW) == all);
        }
        CHECK(!code_areas_in_use());
        unmap(b, kSize);
    }
    const uint64_t named = map(kSize, RW, kPrivate, 0, "[anon:jit]");
    CHECK(change(named, 0, kSize, RX) == all);
    CHECK(change(named, 0, kSize, RW) == none);
    unmap(named, kSize);

    // More code than is compared, and more than is kept.
    constexpr uint64_t kBig = 40ull << 20;
    const uint64_t big = map(kBig, RW);
    const std::vector<Range> big_all{{0, kBig}};
    CHECK(change(big, 0, kBig, RX) == big_all);
    for (uint64_t page = 0; page < 1024; ++page) t.translate(big + page * kPageSize, 1, 0, 0);
    CHECK(change(big, 0, kBig, RW) == none);
    CHECK(change(big, 0, kBig, RX) == none);
    t.translate(big + 1024 * kPageSize, 1, 0, 0);
    CHECK(change(big, 0, kBig, RW) == none);
    CHECK(change(big, 0, kBig, RX) == big_all);
    CHECK(change(big, 0, kBig, RW) == none);
    CHECK(change(big, 0, kBig, RX) == none);
    for (uint64_t page = 0; page < 8192; ++page) t.translate(big + page * kPageSize, 1, 0, 0);
    CHECK(code_areas_in_use() && t.queue.empty());
    t.translate(big + 8192 * kPageSize, 1, 0, 0);
    CHECK(!code_areas_in_use() && (t.queue == std::vector<Range>{{big, kBig}}));
    CHECK(change(big, 0, kBig, RW) == big_all);
    CHECK(change(big, 0, kBig, RX) == big_all);
    unmap(big, kBig);
    t.apply();
}

// Another thread that translates just while a change of the protection discards.
void test_order() {
    const uint64_t a = map(kPageSize, RW), b = map(kPageSize, RW);
    for (uint32_t i = 1; i <= 60; ++i) {
        Translator t;
        Attached attached(t);
        std::thread other;
        const auto translate = [&](uint64_t at) {
            other = std::thread([&t, at] {
                t.apply();
                t.translate(at, 1, 0, 0);
            });
            os::sleep_ms(2);  // it reads, or waits until the change is complete
        };
        const auto finish = [&](uint64_t at) {
            other.join();
            t.apply();
            for (const auto& [pc, block] : t.blocks) CHECK(pc != at || current(block));
        };
        // While the area is taken in: the word is known at the next change.
        CHECK(protect(a, kPageSize, RWX) == 0);
        CHECK(protect(b, kPageSize, RWX) == 0);
        CHECK(!code_areas_in_use());
        CHECK(protect(a, kPageSize, RW) == 0);
        word(a) = i;
        g_during_discard = [&] { translate(a); };
        CHECK(protect(a, kPageSize, RX) == 0);
        finish(a);
        CHECK(protect(a, kPageSize, RW) == 0);
        word(a) = ~i;
        CHECK(protect(a, kPageSize, RX) == 0);
        t.apply();
        CHECK(t.blocks.empty());
        // While another area is compared, and this one written: not the old
        // word, kept behind the comparison.
        t.translate(a, 1, 0, 0);
        CHECK(protect(b, kPageSize, RX) == 0);
        CHECK(protect(b, kPageSize, RW) == 0);
        word(b) = i;
        CHECK(protect(a, kPageSize, RW) == 0);
        word(a) = i;
        g_during_discard = [&] {
            translate(b);
            word(b) = ~i;
        };
        CHECK(protect(a, kPageSize, RX) == 0);
        CHECK(protect(b, kPageSize, RX) == 0);
        finish(b);
    }
    unmap(a, kPageSize);
    unmap(b, kPageSize);
}

// One word, one thread that changes it as fast as it can and one that translates
// it at any time, for what happens between two instructions of either.
void test_race(double seconds, uint64_t seed) {
    const uint64_t at = map(kPageSize, RW);
    CHECK(protect(at, kPageSize, RX) == 0);
    std::atomic<uint64_t> epoch{0};  // odd while the area is not executable
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> runs{0};
    std::thread reader([&] {
        Translator t;
        Attached attached(t);
        std::mt19937_64 random(seed + 1);
        while (!stop) {
            if (random() % 8 == 0) {
                t.apply();
                t.translate(at, 1, 0, 0);
            }
            const uint64_t before = epoch;
            if (before & 1) continue;
            t.apply();
            auto known = t.blocks.find(at);
            const uint32_t made_from = (known != t.blocks.end() ? known->second : t.translate(at, 1, 0, 0)).words[0].second;
            const uint32_t now = std::atomic_ref<uint32_t>(word(at)).load();  // before the epoch
            if (epoch != before) continue;
            CHECK(made_from == now && now != 1);
            ++runs;
        }
    });
    std::mt19937_64 random(seed);
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    uint64_t switches = 0;
    const auto late = end + std::chrono::seconds(30);  // a busy computer, where the other thread hardly runs
    for (auto now = end; switches % 64 || (now = std::chrono::steady_clock::now()) < end || (runs < 100 && now < late); ++switches) {
        const uint64_t dice = random();
        ++epoch;
        if (dice % 16 == 0) protect(at, kPageSize, RWX);  // not kept for a moment
        protect(at, kPageSize, RW);
        word(at) = 1;
        for (uint64_t wait = dice >> 8 & 63; wait--;) std::atomic_signal_fence(std::memory_order_seq_cst);
        word(at) = static_cast<uint32_t>(dice >> 16 & 2);
        protect(at, kPageSize, RX);
        ++epoch;
        for (uint64_t wait = dice >> 24 & (dice >> 40 & 3 ? 255 : 8191); wait--;) std::atomic_signal_fence(std::memory_order_seq_cst);
    }
    stop = true;
    reader.join();
    unmap(at, kPageSize);
    std::printf("race: %llu changes, %llu runs between them\n", static_cast<unsigned long long>(switches), static_cast<unsigned long long>(runs.load()));
    CHECK(runs > 0);
}

// Threads that run, translate and look ahead while others write.
struct Area {
    static constexpr uint64_t kSize = 48 << 10;
    uint64_t base = 0;
    std::shared_mutex gate;   // the app's own: nothing runs here while it is held alone
    std::atomic<int> writers{0};  // at the gate; they go first
    bool executable = false;  // under the gate
    bool writable = false;
};
constexpr int kAreas = 4;
Area g_areas_of_app[kAreas];
int g_used = kAreas;  // of them

// Few enough places that most blocks have been translated before; half of them
// at the end of a page.
uint64_t place(uint64_t n) {
    n %= 64;
    return n % (Area::kSize / kPageSize - 1) * kPageSize + (n % 2 ? kPageSize - 4 * (1 + n / 2) : n * 61 % 960 * 4);
}
std::atomic<bool> g_stop{false};
std::atomic<uint64_t> g_runs{0}, g_kept{0}, g_changes{0};

void run_code(uint64_t seed) {
    std::mt19937_64 random(seed);
    const auto below = [&](uint64_t n) { return random() % n; };
    while (!g_stop) {
        Translator t;  // a new thread
        Attached attached(t);
        for (int i = 0, life = 200 + static_cast<int>(below(20000)); i < life && !g_stop; ++i) {
            // Not while the gate is held, where the writers would wait for it.
            if (i % 32 == 0) std::this_thread::yield();
            Area& area = g_areas_of_app[below(g_used)];
            const uint64_t pc = area.base + place(random());
            const int count = 1 + static_cast<int>(pc / 4 % 40);
            if (below(area.writers ? 2 : 16) == 0) {
                // Translated ahead, or looked at behind a branch: whatever is there now.
                t.apply();
                t.translate(pc, count, g_areas_of_app[below(g_used)].base + place(random()), static_cast<int>(below(6)));
                continue;
            }
            if (area.writers) {  // or writing
                std::this_thread::yield();
                continue;
            }
            std::shared_lock<std::shared_mutex> gate(area.gate);
            if (!area.executable) continue;
            t.apply();
            auto known = t.blocks.find(pc);
            if (known != t.blocks.end()) ++g_kept;
            // Only what lies in this area can be compared: the others are being written.
            const Translator::Block& block = known != t.blocks.end() ? known->second : t.translate(pc, count, 0, 0);
            ++g_runs;
            for (auto [at, value] : block.words)
                if (at >= area.base && at < area.base + Area::kSize) CHECK(word(at) == value);
        }
    }
}

void write_code(uint64_t seed) {
    std::mt19937_64 random(seed);
    const auto below = [&](uint64_t n) { return random() % n; };
    while (!g_stop) {
        Area& area = g_areas_of_app[below(g_used)];
        ++area.writers;
        std::unique_lock<std::shared_mutex> gate(area.gate);
        ++g_changes;
        uint64_t from = 0, length = Area::kSize;
        if (below(3) == 0 && area.executable && !area.writable) {
            from = below(Area::kSize / kPageSize) * kPageSize;
            length = kPageSize * (1 + below((Area::kSize - from) / kPageSize));
        }
        const uint64_t base = area.base + from;
        if (below(16) == 0) {
            // Another mapping in its place.
            unmap(base, length);
            if (below(2)) std::this_thread::yield();
            map(length, below(4) ? RW : RWX, kPrivate | MAP_FIXED_, base);
        } else {
            CHECK(protect(base, length, below(12) ? RW : RWX) == 0);
        }
        for (int i = static_cast<int>(below(5)); i-- > 0;) {
            uint64_t at = base + below(length / 4) * 4;
            if (below(2)) at = base + below(length / kPageSize) * kPageSize + place(random()) % kPageSize;
            const uint64_t words = std::min<uint64_t>(below(2) ? 1 : 1 + below(40), (base + length - at) / 4);
            const uint32_t before = word(at);
            // Few different words, so that old ones come back.
            for (uint64_t k = 0; k < words; ++k) word(at + k * 4) = static_cast<uint32_t>(below(3));
            if (below(3) == 0) std::this_thread::yield();
            if (below(12) == 0) os::sleep_ms(1);  // for whoever looks ahead now
            if (below(3) == 0) word(at) = before;
        }
        if (below(8) == 0) address_space().madvise(base, kPageSize, MADV_DONTNEED_);
        if (below(6) == 0) CHECK(protect(base, length, below(2) ? PROT_READ_ : PROT_NONE_) == 0);
        const bool both = below(12) == 0;
        if (below(8) == 0 && length > kPageSize) {
            CHECK(protect(base + kPageSize, length - kPageSize, both ? RWX : RX) == 0);
            CHECK(protect(base, kPageSize, both ? RWX : RX) == 0);
        } else {
            CHECK(protect(base, length, both ? RWX : RX) == 0);
        }
        if (both) {
            // Written while executable: this needs the app's flush.
            const uint64_t at = base + below(length / 4) * 4;
            word(at) = static_cast<uint32_t>(below(3));
            invalidate_code(at & ~63ull, 64);
        }
        area.executable = true;
        area.writable = both;
        gate.unlock();
        --area.writers;
        if (below(16) == 0) os::sleep_ms(1);
    }
}

void test_threads(double seconds, uint64_t seed, int areas) {
    g_used = areas;
    g_stop = false;
    g_runs = g_kept = g_changes = 0;
    for (Area& area : g_areas_of_app) area.base = map(Area::kSize, RW), area.executable = area.writable = false;
    std::vector<std::thread> threads;
    for (uint64_t i = 0; i < 4; ++i) threads.emplace_back(run_code, seed * 100 + i);
    for (uint64_t i = 0; i < 2; ++i) threads.emplace_back(write_code, seed * 100 + 50 + i);
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    g_stop = true;
    for (std::thread& thread : threads) thread.join();
    for (Area& area : g_areas_of_app) unmap(area.base, Area::kSize);
    std::printf("%d areas %s: %llu changes, %llu blocks run, %llu of them translated before\n", areas, code_areas_kept() ? "kept" : "discarded",
                static_cast<unsigned long long>(g_changes), static_cast<unsigned long long>(g_runs),
                static_cast<unsigned long long>(g_kept));
    CHECK(g_changes > 0 && g_kept > 0);
}

}  // namespace

int main(int argc, char** argv) {
    const double seconds = argc > 1 ? std::atof(argv[1]) : 5;
    const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;
#ifdef _WIN32
    AddVectoredExceptionHandler(1, first_touch);
#else
    faults::install([](uint64_t address, bool write) { return address_space().handle_fault(address, write, false); });
#endif
    if (!address_space().init()) return 2;
    int result = 0;
    CHECK(!code_areas_kept());  // the other runtimes' behaviour, unless asked
    test_threads(seconds / 4, seed, kAreas);
    CHECK(!code_areas_in_use());
    keep_code_areas(true);
    test_rules();
    if (failures) std::printf("rules: %d checks failed\n", failures.exchange(0)), result = 1;
    test_order();
    if (failures) std::printf("order: %d checks failed\n", failures.exchange(0)), result = 1;
    test_race(seconds / 4, seed);
    if (failures) std::printf("race: %d checks failed\n", failures.exchange(0)), result = 1;
    test_threads(seconds / 2, seed, kAreas);
    test_threads(seconds / 2, seed + 1, 1);  // sometimes none is kept
    if (failures) std::printf("threads: %d checks failed\n", failures.load()), result = 1;
    if (!result) std::puts("CODE_AREAS_PASS");
    return result;
}
