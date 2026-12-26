// The translator's compact tables of the code it made (Dynarmic's
// backend/x64/compact_tables.h, A64::UserConfig::compact_tables), which the HLE
// runtime uses instead of hash maps.
//
// 1. The tables alone: random operations, compared with std::map. The blocks
//    (added, resized, erased, found by an address in their code), the links to
//    each block (added, removed, listed) and its stub, the memory accesses that
//    may fault, which come almost in the order of their addresses, or in none,
//    and which code was thrown away. Now and then there is no memory: the
//    operation must throw, and have changed nothing.
// 2. Translated code: programs with branches, calls, loops and accesses to
//    memory that is not there run with the hash maps, with the compact tables,
//    and with both, compared at every use (check_compact_tables), each without
//    and with forget_dead_links, and must end in the same state: undisturbed,
//    with a code cache that is emptied on the way, with code that is replaced
//    between runs, and while another thread invalidates ranges of it and
//    translates ahead.
//
// Prints JIT_TABLES_PASS.

#include <dynarmic/backend/x64/compact_tables.h>
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

namespace {
// The allocation of this thread that fails, counted from now; negative: none.
thread_local int g_failing_allocation = -1;
}  // namespace

void* operator new(size_t size) {
    if (g_failing_allocation >= 0 && g_failing_allocation-- == 0) throw std::bad_alloc{};
    if (void* const memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }

namespace {

using namespace Dynarmic;
using namespace Dynarmic::Backend::X64;
using Location = IR::LocationDescriptor;

int g_failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++g_failures <= 20) std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
        } \
    } while (0)

struct Rng {
    uint64_t s;
    uint32_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return static_cast<uint32_t>(s >> 16);
    }
    unsigned below(unsigned n) { return next() % n; }
};

// ---- 1. The tables ---------------------------------------------------------

// Does it, at times only after one or more attempts without memory.
unsigned g_attempts_failed = 0;
template<typename F>
void attempt(Rng& rng, F operation) {
    for (;;) {
        g_failing_allocation = rng.below(2) ? static_cast<int>(rng.below(3)) : -1;
        try {
            operation();
            g_failing_allocation = -1;
            return;
        } catch (const std::bad_alloc&) {
            g_failing_allocation = -1;
            ++g_attempts_failed;
        }
    }
}

// Only offsets from it are used; nothing is read or written there.
const uint8_t* const kCodeBuffer = reinterpret_cast<const uint8_t*>(0x7ff612340000ull);
const uint8_t* code_at(uint64_t offset) { return kCodeBuffer + offset; }

// Addresses as programs have them: close together, and the same one with other
// FPCR bits, which are the upper half of a location.
Location location(unsigned index) {
    return Location{0x7001230000ull + index / 2 * 4 + (index % 2 ? 0x0300'0000'0000'0000ull : 0)};
}

void test_map(unsigned locations, unsigned operations) {
    Rng rng{0x1234567 + locations};
    LocationMap<uint32_t> map;
    std::map<uint64_t, uint32_t> model;
    for (int round = 0; round < 3; ++round) {
        for (unsigned i = 0; i < operations; ++i) {
            const Location at = location(rng.below(locations));
            // Grows, then changes, then shrinks.
            if (rng.below(100) < (i < operations / 2 ? 80u : i < operations * 3 / 4 ? 50u : 20u)) {
                const uint32_t value = rng.next();
                attempt(rng, [&] {
                    const auto [place, added] = map.Insert(at);
                    CHECK(added == !model.count(at.Value()));
                    CHECK(*place == (added ? 0 : model[at.Value()]));
                    *place = value;
                });
                model[at.Value()] = value;
            } else {
                CHECK(map.Erase(at) == (model.erase(at.Value()) != 0));
                CHECK(!map.Find(at));
            }
        }
        CHECK(map.Size() == model.size());
        for (unsigned i = 0; i < locations; ++i) {
            const uint32_t* const value = map.Find(location(i));
            const auto known = model.find(location(i).Value());
            CHECK(known == model.end() ? value == nullptr : value && *value == known->second);
        }
        std::map<uint64_t, uint32_t> listed;
        map.ForEach([&](Location at, uint32_t value) {
            CHECK(listed.emplace(at.Value(), value).second);
            return false;
        });
        CHECK(listed == model);
        if (round == 1) {
            map.Clear();
            model.clear();
            CHECK(map.Size() == 0 && !map.Find(location(0)) && !map.Erase(location(0)));
        }
    }
}

struct Block {
    const void* entrypoint;
    size_t size;
    const void* cold_begin;
    size_t cold_size;

    bool operator==(const Block&) const = default;
    // As EmitX64::BlockDescriptor::PartWith.
    std::pair<const void*, size_t> PartWith(const void* host) const {
        const auto within = [&](const void* begin, size_t length) {
            return static_cast<const uint8_t*>(host) >= static_cast<const uint8_t*>(begin) && static_cast<const uint8_t*>(host) < static_cast<const uint8_t*>(begin) + length;
        };
        if (within(entrypoint, size)) return {entrypoint, size};
        if (within(cold_begin, cold_size)) return {cold_begin, cold_size};
        return {nullptr, 0};
    }
};

void test_blocks() {
    Rng rng{99};
    CompactBlocks<Block> table(kCodeBuffer);
    std::map<uint64_t, Block> model;
    uint64_t hot = 0x1000, cold = 0x2000'0000;  // cold code in the second half of 1 GiB
    for (unsigned i = 0; i < 60000; ++i) {
        const Location at = location(rng.below(8000));
        const auto known = model.find(at.Value());
        const std::optional<Block> found = table.Find(at);
        CHECK(known == model.end() ? !found : found && *found == known->second);
        if (known == model.end()) {
            const Block block{code_at(hot), 16 + rng.below(500), rng.below(4) ? code_at(cold) : nullptr, 0};
            const size_t cold_size = block.cold_begin ? 1 + rng.below(300) : 0;
            const Block added{block.entrypoint, block.size, block.cold_begin, cold_size};
            hot += added.size;
            cold += cold_size;
            attempt(rng, [&] { table.Insert(at, added); });
            table.Insert(at, {code_at(hot), 1, nullptr, 0});  // there is one: nothing happens
            model.emplace(at.Value(), added);
        } else if (rng.below(2)) {
            CHECK(table.Erase(at));
            CHECK(!table.Erase(at));
            model.erase(known);
        } else {
            const size_t size = known->second.size / 2 + 1;
            table.Resize(at, known->second.entrypoint, size);
            // Only the block with this entry gets the length.
            table.Resize(at, code_at(hot), 7);
            known->second.size = size;
        }
        if (i % 1000 == 0) {
            CHECK(table.Size() == model.size());
            for (const auto& [value, block] : model) {
                if (rng.below(200)) continue;
                const bool in_cold = block.cold_size && rng.below(2);
                const uint8_t* const part = static_cast<const uint8_t*>(in_cold ? block.cold_begin : block.entrypoint);
                const auto owner = table.WithHostCode(part + rng.below(static_cast<unsigned>(in_cold ? block.cold_size : block.size)));
                CHECK(owner && owner->first.Value() == value && owner->second == block);
            }
            CHECK(!table.WithHostCode(code_at(hot)) && !table.WithHostCode(code_at(1)));
        }
    }
    table.Clear();
    CHECK(!table.Find(Location{model.begin()->first}) && !table.WithHostCode(model.begin()->second.entrypoint));
}

using Place = std::tuple<int, const void*, int>;  // kind, location, condition code

void test_links() {
    Rng rng{4711};
    struct Target {
        std::multiset<Place> places;
        const void* stub = nullptr;
    };
    CompactLinks table(kCodeBuffer);
    for (int round = 0; round < 2; ++round) {
        std::map<uint64_t, Target> model;
        std::vector<std::pair<uint64_t, PatchPlace>> added;
        uint64_t code = 0x1000;
        for (unsigned i = 0; i < 120000; ++i) {
            // Most blocks are referred to once or twice, a few very often.
            const Location at = location(rng.below(3) ? rng.below(30000) : rng.below(10));
            // (Removals at the end: Clear also has to forget which entries are free.)
            const unsigned what = i < 119000 ? rng.below(20) : 14;
            if (what < 14) {
                PatchPlace place{static_cast<PatchKind>(rng.below(6)), code_at(code += 5 + rng.below(20))};
                if (place.kind == PatchKind::Jcc) place.condition_code = static_cast<uint8_t>(rng.below(16));
                attempt(rng, [&] { table.Add(at, place); });
                model[at.Value()].places.emplace(static_cast<int>(place.kind), place.location, place.condition_code);
                added.emplace_back(at.Value(), place);
            } else if (what < 17 && !added.empty()) {
                // One of the last few, as the emitter does, or any.
                const size_t pick = added.size() - 1 - rng.below(rng.below(2) ? std::min<unsigned>(3, static_cast<unsigned>(added.size())) : static_cast<unsigned>(added.size()));
                const auto [value, place] = added[pick];
                added.erase(added.begin() + static_cast<ptrdiff_t>(pick));
                PatchPlace other = place;
                other.location = code_at(0x500);  // not there: nothing happens
                table.Remove(Location{value}, other);
                table.Remove(Location{value}, place);
                model[value].places.erase({static_cast<int>(place.kind), place.location, place.condition_code});
            } else {
                Target& target = model[at.Value()];
                CHECK(table.Stub(at) == target.stub);
                if (!target.stub) {
                    target.stub = code_at(code += 30);
                    attempt(rng, [&] { table.SetStub(at, target.stub); });
                }
                CHECK(table.Stub(at) == target.stub);
            }
        }
        CHECK(table.Size() == added.size());
        // Some of all, or all.
        for (unsigned i = 0; i < 5000; ++i) {
            const Location at = location(i < 10 ? i : rng.below(30000));
            std::multiset<Place>& places = model[at.Value()].places;
            const unsigned of_ten = rng.below(11);
            std::multiset<Place> seen, kept;
            table.RemoveIf(at, [&](const PatchPlace& place) {
                const Place same{static_cast<int>(place.kind), place.location, place.condition_code};
                seen.insert(same);
                if (rng.below(10) < of_ten) return true;
                kept.insert(same);
                return false;
            });
            CHECK(seen == places);
            places = kept;
        }
        size_t left = 0;
        for (const auto& [value, target] : model) left += target.places.size();
        CHECK(table.Size() == left && left < added.size());
        // What was removed is used again.
        for (unsigned i = 0; i < 20000; ++i) {
            const Location at = location(rng.below(30000));
            const PatchPlace place{PatchKind::Jmp, code_at(code += 5)};
            table.Add(at, place);
            model[at.Value()].places.emplace(static_cast<int>(place.kind), place.location, 0);
        }
        CHECK(table.Size() == left + 20000);
        for (unsigned i = 0; i < 30000; ++i) {
            const Location at = location(i);
            const auto known = model.find(at.Value());
            std::multiset<Place> places;
            CHECK(table.Stub(at) == (known == model.end() ? nullptr : known->second.stub));
            table.ForEach(at, [&](const PatchPlace& place) { places.emplace(static_cast<int>(place.kind), place.location, place.condition_code); });
            CHECK(places == (known == model.end() ? std::multiset<Place>{} : known->second.places));
        }
        table.Clear();
        CHECK(table.Size() == 0 && !table.Stub(location(1)));
        table.ForEach(location(0), [](const PatchPlace&) { CHECK(!"no links"); });
    }
}

void test_dead_code() {
    constexpr size_t kHalf = 1 << 19;
    Rng rng{5};
    DeadCode table(kCodeBuffer);
    for (int round = 0; round < 2; ++round) {
        std::vector<bool> model(kHalf * 2);
        CHECK(table.Empty() && !table.Contains(code_at(0x1000)));
        table.Add(nullptr, 0);  // a block without cold code
        CHECK(table.Empty());
        // Half of them in the second half of 1 GiB, and some across pages.
        const auto address = [&](size_t i) { return code_at(i < kHalf ? 0x1000 + i : 0x2000'0000 + i); };
        for (unsigned i = 0; i < 600; ++i) {
            const size_t size = 1 + rng.below(rng.below(20) ? 600 : 100000);
            const size_t first = rng.below(static_cast<unsigned>(kHalf - size)) + rng.below(2) * kHalf;
            table.Add(address(first), size);
            std::fill_n(model.begin() + static_cast<ptrdiff_t>(first), size, true);
        }
        size_t different = 0;
        for (size_t i = 0; i < model.size(); ++i) different += table.Contains(address(i)) != model[i];
        CHECK(different == 0 && !table.Empty() && !table.Contains(code_at(0x3FFF'FFFF)));
        table.Clear();
    }
}

struct Access {
    u64 resume_rip;
    u64 callback;
    std::tuple<Location, unsigned> marker;
    bool recompile;
};

void test_accesses(bool compact, bool any_order, unsigned count) {
    Rng rng{31337};
    FastmemPatchTable<Access> table;
    if (compact) table.UseCompact(kCodeBuffer, false);
    for (int round = 0; round < 2; ++round) {
        std::map<uint64_t, Access> model;
        std::vector<uint64_t> addresses;
        uint64_t at = reinterpret_cast<uint64_t>(code_at(0x2000));
        for (unsigned i = 0; i < count; ++i) addresses.push_back(at += 2 + rng.below(60));
        // Within a block (here up to 30 accesses) or everywhere.
        for (size_t i = 0; i < addresses.size(); ++i) {
            const size_t first = any_order ? 0 : i / 30 * 30;
            std::swap(addresses[i], addresses[first + rng.below(static_cast<unsigned>(i - first + 1))]);
        }
        const auto check = [&](uint64_t rip) {
            const auto found = table.find(rip);
            const auto known = model.find(rip);
            CHECK(found.has_value() == (known != model.end()));
            if (found && known != model.end()) {
                CHECK(found->first == rip && found->second.resume_rip == known->second.resume_rip && found->second.callback == known->second.callback);
                CHECK(found->second.marker == known->second.marker && found->second.recompile == known->second.recompile);
            }
        };
        check(addresses[0]);
        for (size_t i = 0; i < addresses.size(); ++i) {
            const Access access{addresses[i] + 9, reinterpret_cast<uint64_t>(code_at(0x3FFF'0000 - i * 16)), {location(rng.below(100000)), rng.below(0x10000)}, rng.below(2) != 0};
            attempt(rng, [&] { table.emplace(addresses[i], access); });
            model.emplace(addresses[i], access);
            if (i % 50 == 0) {
                check(addresses[rng.below(static_cast<unsigned>(addresses.size()))]);
                check(addresses[i]);
            }
        }
        for (uint64_t rip : addresses) {
            check(rip);
            check(rip + 1);
        }
        check(0);
        check(~uint64_t{0} >> 1);
        table.clear();
        CHECK(!table.find(addresses[0]));
    }
}

// ---- 2. Translated code ----------------------------------------------------

constexpr uint64_t kCode = 0x10000;
constexpr size_t kProgramWords = 64;
constexpr size_t kPrograms = 400;
constexpr size_t kLeaves = 64, kLeafWords = 8;
constexpr size_t kCodeWords = kPrograms * kProgramWords + kLeaves * kLeafWords;
constexpr size_t kDataSize = 0x1000;
// Nothing is mapped there on any host: accesses fault, and go to the callbacks.
constexpr uint64_t kNoMemory = 0x100;
// For the programs' code in the small cache: a fraction of what they take.
constexpr size_t kSmallCacheRoom = 512 << 10;
constexpr uint32_t kSvc = 0xD4000001u, kRet = 0xD65F03C0u;

struct Env final : A64::UserCallbacks {
    std::vector<uint32_t> code;
    alignas(16) std::array<uint8_t, kDataSize> data{}, elsewhere{};  // at x28, and what x27 seems to point to
    A64::Jit* jit = nullptr;
    bool done = false;
    bool wrong = false;
    uint64_t callbacks = 0, emptied = 0;

    std::optional<uint32_t> MemoryReadCode(uint64_t vaddr) override {
        const uint64_t index = (vaddr - kCode) / 4;
        return index < code.size() ? std::optional{code[index]} : std::nullopt;
    }
    // What x27 seems to point to; or x28, where an instruction replaced one that faulted.
    uint8_t* at(uint64_t vaddr, size_t bytes) {
        ++callbacks;
        if (vaddr - kNoMemory <= kDataSize - bytes) return &elsewhere[vaddr - kNoMemory];
        const uint64_t offset = vaddr - reinterpret_cast<uint64_t>(data.data());
        if (offset <= kDataSize - bytes) return &data[offset];
        wrong = true;
        return elsewhere.data();
    }
    template<typename T>
    T read(uint64_t vaddr) {
        T value;
        std::memcpy(&value, at(vaddr, sizeof(T)), sizeof(T));
        return value;
    }
    template<typename T>
    void write(uint64_t vaddr, T value) {
        std::memcpy(at(vaddr, sizeof(T)), &value, sizeof(T));
    }
    uint8_t MemoryRead8(uint64_t a) override { return read<uint8_t>(a); }
    uint16_t MemoryRead16(uint64_t a) override { return read<uint16_t>(a); }
    uint32_t MemoryRead32(uint64_t a) override { return read<uint32_t>(a); }
    uint64_t MemoryRead64(uint64_t a) override { return read<uint64_t>(a); }
    A64::Vector MemoryRead128(uint64_t a) override { return read<A64::Vector>(a); }
    void MemoryWrite8(uint64_t a, uint8_t v) override { write(a, v); }
    void MemoryWrite16(uint64_t a, uint16_t v) override { write(a, v); }
    void MemoryWrite32(uint64_t a, uint32_t v) override { write(a, v); }
    void MemoryWrite64(uint64_t a, uint64_t v) override { write(a, v); }
    void MemoryWrite128(uint64_t a, A64::Vector v) override { write(a, v); }
    void InterpreterFallback(uint64_t, size_t) override { stop(); }
    void ExceptionRaised(uint64_t, A64::Exception) override { stop(); }
    void CallSVC(uint32_t) override {
        done = true;
        jit->HaltExecution();
    }
    void CodeCacheCleared() override { ++emptied; }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
    uint64_t GetCNTPCT() override { return 0; }

    void stop() {
        wrong = done = true;
        jit->HaltExecution();
    }
};

uint32_t branch(int words) { return 0x14000000u | (static_cast<uint32_t>(words) & 0x03FFFFFFu); }

// One instruction that changes registers 0 to 7 or memory.
uint32_t plain(Rng& rng) {
    const uint32_t d = rng.below(8), n = rng.below(8), m = rng.below(8);
    const uint32_t base = rng.below(4) ? 28 : 27;
    switch (rng.below(8)) {
    case 0: return 0x91000000u | rng.below(4096) << 10 | n << 5 | d;    // add x, x, #
    case 1: return 0xCB000000u | m << 16 | n << 5 | d;                  // sub x, x, x
    case 2: return 0xCA000000u | m << 16 | rng.below(64) << 10 | n << 5 | d;  // eor x, x, x, lsl #
    case 3: return 0xF1000000u | rng.below(8) << 10 | n << 5 | 31;      // cmp x, #
    case 4: return 0xF9400000u | rng.below(500) << 10 | base << 5 | d;  // ldr x
    case 5: return 0xF9000000u | rng.below(500) << 10 | base << 5 | d;  // str x
    case 6: return 0x39400000u | rng.below(4000) << 10 | base << 5 | d;  // ldrb w
    default: return 0x79000000u | rng.below(2000) << 10 | base << 5 | d;  // strh w
    }
}

// Program `index`: forward branches and calls, three times over, then the next program.
void generate(std::vector<uint32_t>& code, size_t index, uint64_t seed) {
    Rng rng{seed * 0x9E3779B97F4A7C15ull + index + 1};
    const size_t first = index * kProgramWords, loop = kProgramWords - 3;
    code[first] = 0xD2800000u | 3 << 5 | 26;  // mov x26, #3
    for (size_t i = 1; i < loop; ++i) {
        const uint32_t ahead = 1 + rng.below(static_cast<unsigned>(std::min<size_t>(12, loop - i)));
        uint32_t word;
        switch (rng.below(12)) {
        case 0: word = branch(static_cast<int>(ahead)); break;
        case 1: word = 0x54000000u | ahead << 5 | rng.below(14); break;                                   // b.cond
        case 2: word = (rng.below(2) ? 0xB4000000u : 0x35000000u) | ahead << 5 | rng.below(8); break;     // cbz x, cbnz w
        case 3: word = 0x36000000u | rng.below(4) << 19 | ahead << 5 | rng.below(8); break;               // tbz
        case 4: word = 0x94000000u | static_cast<uint32_t>(kPrograms * kProgramWords + rng.below(kLeaves) * kLeafWords - first - i); break;  // bl
        default: word = plain(rng); break;
        }
        code[first + i] = word;
    }
    code[first + loop] = 0xD1000000u | 1 << 10 | 26 << 5 | 26;                                            // sub x26, x26, #1
    code[first + loop + 1] = 0xB5000000u | (static_cast<uint32_t>(-static_cast<int>(loop)) & 0x7FFFFu) << 5 | 26;  // cbnz x26, the second instruction
    code[first + loop + 2] = index + 1 == kPrograms ? kSvc : branch(1);
}

enum class Case { Undisturbed, SmallCache, Replaced, OtherThread };

enum class Tables { HashMaps, Compact, Both, CompactForget, BothForget };

uint64_t run(Case which, Tables tables, bool recompile, bool counting) {
    Env env;
    env.code.resize(kCodeWords);
    for (size_t i = 0; i < kPrograms; ++i) generate(env.code, i, 1);
    Rng rng{77};
    for (size_t i = 0; i < kLeaves * kLeafWords; ++i) env.code[kPrograms * kProgramWords + i] = i % kLeafWords == kLeafWords - 1 ? kRet : plain(rng);

    ExclusiveMonitor monitor{1};
    A64::UserConfig config;
    config.callbacks = &env;
    config.global_monitor = &monitor;
    config.fastmem_pointer = 0;
    config.fastmem_address_space_bits = 64;
    config.silently_mirror_fastmem = false;
    config.recompile_on_fastmem_failure = recompile;
    config.enable_cycle_counting = counting;
    config.guest_call_stack = true;
    config.omit_dead_flags = true;
    config.code_cache_size = 64 << 20;
    config.compact_tables = tables != Tables::HashMaps;
    config.check_compact_tables = tables == Tables::Both || tables == Tables::BothForget;
    config.forget_dead_links = tables == Tables::CompactForget || tables == Tables::BothForget;
    if (which == Case::SmallCache) {
        // The cache is emptied when less than 1 MiB of it is free. How much the
        // translator's own routines take depends on the host.
        config.code_cache_size = A64::Jit{config}.CodeCacheUsed() + (1 << 20) + kSmallCacheRoom;
    }
    A64::Jit jit{config};
    env.jit = &jit;

    std::atomic<bool> finished{false};
    std::thread other;
    if (which == Case::OtherThread) {
        other = std::thread([&] {
            Rng dice{2024};
            while (!finished.load()) {
                for (int i = 0; i < 100; ++i) jit.Precompile(kCode + dice.below(kCodeWords) * 4, 0, 1 << 20);
                // The same code again: only where it is translated to changes.
                jit.InvalidateCacheRange(kCode + dice.below(kCodeWords) * 4, 4 + dice.below(2000));
                std::this_thread::sleep_for(std::chrono::microseconds(100));  // or the program gets nowhere
            }
        });
    }

    uint64_t hash = 0xcbf29ce484222325ull;
    const auto mix = [&](uint64_t value) { hash = (hash ^ value) * 0x100000001b3ull; };
    const int runs = which == Case::Undisturbed ? 2 : 12;
    for (int i = 0; i < 28; ++i) jit.SetRegister(i, i < 8 ? rng.next() : 0);
    for (int repeat = 0; repeat < runs; ++repeat) {
        if (which == Case::Replaced && repeat) {
            for (int i = 0; i < 40; ++i) {
                const size_t index = rng.below(kPrograms);
                generate(env.code, index, rng.next());
                jit.InvalidateCacheRange(kCode + index * kProgramWords * 4, kProgramWords * 4);
            }
        }
        jit.SetRegister(27, kNoMemory);
        jit.SetRegister(28, reinterpret_cast<uint64_t>(env.data.data()));
        jit.SetPC(kCode);
        for (env.done = false; !env.done;) jit.Run();
        jit.ClearHalt();
        for (int i = 0; i < 27; ++i) mix(jit.GetRegister(i));
        mix(jit.GetPC());
        for (size_t i = 0; i < kDataSize; i += 8) {
            uint64_t words[2];
            std::memcpy(&words[0], &env.data[i], 8);
            std::memcpy(&words[1], &env.elsewhere[i], 8);
            mix(words[0]);
            mix(words[1]);
        }
    }
    finished = true;
    if (other.joinable()) other.join();
    CHECK(!env.wrong);
    CHECK(env.callbacks != 0);
#if defined(_M_X64) || defined(__x86_64__)
    CHECK(which != Case::SmallCache || env.emptied != 0);
#endif
    return hash;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    for (unsigned locations : {1u, 7u, 1000u, 200000u}) test_map(locations, locations < 1000 ? 5000 : locations * 4);
    test_blocks();
    test_links();
    test_dead_code();
    for (bool compact : {false, true}) {
        test_accesses(compact, false, 300000);
        test_accesses(compact, true, 5000);
    }
    CHECK(g_attempts_failed > 100);
    std::printf("the tables alone: %u attempts without memory, %d failures\n", g_attempts_failed, g_failures);
    for (bool counting : {false, true}) {
        for (bool recompile : {true, false}) {
            const auto expected = [&](Case which) { return run(which, Tables::HashMaps, recompile, counting); };
            const uint64_t undisturbed = expected(Case::Undisturbed), longer = expected(Case::SmallCache), replaced = expected(Case::Replaced);
            CHECK(expected(Case::OtherThread) == longer);
            for (Tables tables : {Tables::Compact, Tables::Both, Tables::CompactForget, Tables::BothForget}) {
                CHECK(run(Case::Undisturbed, tables, recompile, counting) == undisturbed);
                CHECK(run(Case::Replaced, tables, recompile, counting) == replaced);
                CHECK(run(Case::SmallCache, tables, recompile, counting) == longer);
                CHECK(run(Case::OtherThread, tables, recompile, counting) == longer);
            }
            std::printf("translated code, %s, %s: %d failures\n", counting ? "counting cycles" : "not counting", recompile ? "compiled again after a fault" : "faulting every time", g_failures);
        }
    }
    std::puts(g_failures ? "JIT_TABLES_FAIL" : "JIT_TABLES_PASS");
    return g_failures ? 1 : 0;
}
