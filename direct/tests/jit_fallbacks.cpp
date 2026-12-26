// The routines that call the memory callbacks for an access that faulted
// (Dynarmic's A64EmitX64::ReadFallback and others), made with the translator or,
// with UserConfig::memory_fallbacks_on_demand, when a block first needs one.
//
// Random programs of loads and stores run twice: on ordinary memory, where no
// access faults, and on addresses without memory, where every access goes
// through such a routine to the callbacks. Registers, vectors and memory must
// be the same afterwards: a routine that reads or writes the wrong register,
// changes one it must keep, or was forgotten or overwritten shows. The
// programs cover each size, ordered and exclusive accesses and the atomics,
// from many registers, in translators that
//   - are new for each program, or run all of them,
//   - belong to threads that start, fault at once and end, eight at a time,
//   - have a code cache so small that it is emptied on the way,
//   - are told to empty it between programs, or by another thread at any time,
//   - are compiled for by another thread while they run,
//   - translate a block that needs most of the routines when the code cache is
//     anything from empty to full,
// each in both settings, with blocks that are compiled again after a fault and
// with blocks that fault every time. Prints JIT_FALLBACKS_PASS.
//
//   jit_fallbacks [PROGRAMS [SEED]]   (default 240 programs)

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace {

using namespace Dynarmic;

constexpr uint64_t kCode = 0x10000;
constexpr size_t kProgramWords = 64;
constexpr size_t kDataSize = 0x1000;
// Programs at a time, and what the translator keeps free for routines it makes
// on demand. (The arm64 backend has none, and the test often runs in qemu.)
#ifdef __aarch64__
constexpr size_t kPrograms = 48, kRoutineRoom = 0;
#else
constexpr size_t kPrograms = 240, kRoutineRoom = size_t{4} << 20;
#endif
constexpr uint32_t kSvc = 0xD4000001u;
constexpr uint32_t kEnd = 0x14000000u;  // b . (never reached)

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

// Address space of kDataSize bytes that cannot be accessed.
uint64_t no_memory() {
#ifdef _WIN32
    return reinterpret_cast<uint64_t>(VirtualAlloc(nullptr, kDataSize, MEM_RESERVE, PAGE_NOACCESS));
#else
    return reinterpret_cast<uint64_t>(mmap(nullptr, kDataSize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
#endif
}

struct Env final : A64::UserCallbacks {
    const std::vector<uint32_t>* code = nullptr;
    uint64_t base = 0;  // the guest address of `data`
    alignas(16) std::array<uint8_t, kDataSize> data{};
    A64::Jit* jit = nullptr;
    uint64_t callbacks = 0;
    uint64_t emptied = 0;
    bool wrong = false;

    std::optional<uint32_t> MemoryReadCode(uint64_t vaddr) override {
        const uint64_t index = (vaddr - kCode) / 4;
        return index < code->size() ? std::optional{(*code)[index]} : std::nullopt;
    }
    // Where in `data`: a block that was compiled again calls for ordinary memory too.
    uint8_t* find(uint64_t vaddr, size_t size) {
        ++callbacks;
        for (const uint64_t start : {base, reinterpret_cast<uint64_t>(data.data())})
            if (vaddr - start <= kDataSize - size) return &data[vaddr - start];
        wrong = true;
        return nullptr;
    }
    template <typename T>
    T read(uint64_t vaddr) {
        T value{};
        if (const uint8_t* from = find(vaddr, sizeof(T))) std::memcpy(&value, from, sizeof(T));
        return value;
    }
    template <typename T>
    void write(uint64_t vaddr, T value) {
        if (uint8_t* to = find(vaddr, sizeof(T))) std::memcpy(to, &value, sizeof(T));
    }
    template <typename T>
    bool exclusive(uint64_t vaddr, T value, T expected) {
        if (read<T>(vaddr) != expected) return false;
        write(vaddr, value);
        return true;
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
    bool MemoryWriteExclusive8(uint64_t a, uint8_t v, uint8_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive16(uint64_t a, uint16_t v, uint16_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive32(uint64_t a, uint32_t v, uint32_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive64(uint64_t a, uint64_t v, uint64_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive128(uint64_t a, A64::Vector v, A64::Vector e) override { return exclusive(a, v, e); }
    void InterpreterFallback(uint64_t, size_t) override { fail(); }
    void CallSVC(uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(uint64_t, A64::Exception) override { fail(); }
    void CodeCacheCleared() override { ++emptied; }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
    uint64_t GetCNTPCT() override { return 0; }

    void fail() {
        wrong = true;
        jit->HaltExecution();
    }
};

// Registers that hold addresses; no instruction writes them.
constexpr std::array<uint32_t, 5> kAddress{0, 3, 9, 19, 28};
bool is_address(uint32_t r) {
    for (uint32_t a : kAddress)
        if (a == r) return true;
    return false;
}

// `words` instructions; svc #0 ends it. What follows a system call is translated
// with it, up to 64 blocks: here nothing, but for one program in four the next.
void make_program(Rng& rng, std::vector<uint32_t>& code, size_t words = kProgramWords) {
    const size_t end = code.size() + words;
    const auto value = [&] {  // sometimes xzr
        uint32_t r;
        do r = rng.below(32);
        while (is_address(r) || r == 30);  // x30 is a status register
        return r;
    };
    while (code.size() < end - 4) {
        const uint32_t n = kAddress[rng.below(static_cast<unsigned>(kAddress.size()))] << 5, t = value(), size = rng.below(4) << 30;
        const uint32_t offset = rng.below(3) ? rng.below(16) << 10 : 0;
        switch (rng.below(10)) {
        case 0: case 1: code.push_back(0x39400000u | size | offset | n | t); break;                         // ldr{b,h,,}
        case 2: case 3: code.push_back(0x39000000u | size | offset | n | t); break;                         // str{b,h,,}
        case 4: code.push_back((rng.below(2) ? 0x3D400000u : 0x3D000000u) | size | offset | n | t); break;  // ldr, str b, h, s, d
        case 5: code.push_back((rng.below(2) ? 0x3DC00000u : 0x3D800000u) | offset | n | t); break;         // ldr, str q
        case 6: code.push_back((rng.below(2) ? 0x08DFFC00u : 0x089FFC00u) | size | n | t); break;           // ldar, stlr
        case 7:                                                                                             // ldaxr, stlxr
            code.push_back(0x085FFC00u | size | n | t);
            code.push_back(0x0800FC00u | size | 30 << 16 | n | value());
            break;
        case 8: {                                                                                           // ldaxp, stlxp
            uint32_t second;
            do second = value();
            while (second == t);
            code.push_back(0xC87F8000u | second << 10 | n | t);
            code.push_back(0xC8208000u | 30 << 16 | value() << 10 | n | value());
            break;
        }
        default:                                                                                            // ldaddal, casal
            code.push_back((rng.below(2) ? 0x38E00000u : 0x08E0FC00u) | size | value() << 16 | n | t);
            break;
        }
    }
    code.resize(end, kSvc);
    if (rng.below(4)) code.back() = kEnd;
}

struct State {
    std::array<uint64_t, 31> x;
    std::array<A64::Vector, 32> v;
    std::array<uint8_t, kDataSize> data;
    bool operator==(const State&) const = default;
};

struct Guest {
    std::unique_ptr<Env> env = std::make_unique<Env>();
    ExclusiveMonitor monitor{1};
    std::unique_ptr<A64::Jit> jit;

    // `base`: 0 for ordinary memory.
    Guest(const std::vector<uint32_t>& code, uint64_t base, bool on_demand, bool compile_again, size_t cache = 0) {
        env->code = &code;
        env->base = base ? base : reinterpret_cast<uint64_t>(env->data.data());
        // As cpu.cpp sets it.
        A64::UserConfig config;
        config.callbacks = env.get();
        config.global_monitor = &monitor;
        config.fastmem_pointer = 0;
        config.fastmem_address_space_bits = 64;
        config.silently_mirror_fastmem = false;
        config.recompile_on_fastmem_failure = compile_again;
        config.fastmem_exclusive_access = true;
        config.recompile_on_exclusive_fastmem_failure = compile_again;
        config.memory_fallbacks_on_demand = on_demand;
        config.top_byte_ignore = true;
        config.guest_call_stack = true;
        config.enable_cycle_counting = false;
        config.define_unpredictable_behaviour = true;
        if (cache) config.code_cache_size = cache;
        jit = std::make_unique<A64::Jit>(config);
        env->jit = jit.get();
    }

    // `mixed`: some of the addresses are ordinary memory, the same data.
    State run(size_t program, bool mixed = false) {
        Rng rng{0x9E3779B97F4A7C15ull * (program + 1)};
        const auto wide = [&] { return uint64_t{rng.next()} << 32 | rng.next(); };
        State state;
        for (auto& x : state.x) x = wide();
        for (auto& v : state.v) v = {wide(), wide()};
        for (auto& byte : env->data) byte = static_cast<uint8_t>(rng.next());
        const auto base_of = [&](uint32_t r) { return mixed && (program + r) % 2 ? reinterpret_cast<uint64_t>(env->data.data()) : env->base; };
        for (uint32_t r : kAddress) state.x[r] = base_of(r) + 16 * rng.below(kDataSize / 32);
        jit->SetRegisters(state.x);
        jit->SetVectors(state.v);
        jit->SetPstate(0);
        jit->SetPC(kCode + program * kProgramWords * 4);
        // A request to empty the cache ends Run as well.
        while (!Has(jit->Run(), HaltReason::UserDefined1)) {}
        state = {jit->GetRegisters(), jit->GetVectors(), env->data};
        for (uint32_t r : kAddress) state.x[r] -= base_of(r);
        return state;
    }
};

std::atomic<int> g_failures{0};
bool g_on_demand = false, g_compile_again = false;  // the setting under test
void check(bool ok, const char* mode, const char* what, size_t program) {
    if (ok) return;
    if (++g_failures <= 20)
        std::printf("FAIL %s, made %s%s: %s (program %zu)\n", mode, g_on_demand ? "on demand" : "up front",
                    g_compile_again ? ", compiled again" : "", what, program);
}

void test(uint64_t seed, uint64_t base) {
    std::vector<uint32_t> code;
    Rng rng{0x1234567 + seed * 0x9E3779B97F4A7C15ull};
    for (size_t i = 0; i < kPrograms; ++i) make_program(rng, code);

    std::vector<State> expected;
    {
        Guest guest(code, 0, false, false);
        for (size_t i = 0; i < kPrograms; ++i) expected.push_back(guest.run(i));
        bool called = guest.env->callbacks != 0;
#ifdef __aarch64__
        called = false;  // that translator always calls for a pair of registers
#endif
        check(!called && !guest.env->wrong, "ordinary memory", "the reference left its memory", 0);
    }
    [[maybe_unused]] size_t used_up_front = 0;
    for (unsigned setting = 0; setting < 4; ++setting) {
        const bool on_demand = g_on_demand = (setting & 2) != 0, compile_again = g_compile_again = (setting & 1) != 0;
        const auto compare = [&](Guest& guest, const char* mode, size_t i, bool mixed = false) {
            const uint64_t before = guest.env->callbacks;
            check(guest.run(i, mixed) == expected[i], mode, "different result", i);
            check(!guest.env->wrong, mode, "an access outside the data, or an exception", i);
            check(mixed || guest.env->callbacks > before + kProgramWords / 2, mode, "accesses did not reach the callbacks", i);
        };
        const auto compare_all = [&](Guest& guest, const char* mode) {
            for (size_t i = 0; i < 3 * kPrograms; ++i) compare(guest, mode, i % kPrograms, i / kPrograms == 1);
        };
        const size_t prelude = Guest(code, base, on_demand, compile_again).jit->CodeCacheUsed();
#ifndef __aarch64__
        if (!on_demand) {
            used_up_front = prelude;
        } else {
            check(prelude + (size_t{512} << 10) < used_up_front, "new translators", "as large as with all routines", 0);
            // The room that a translator keeps for them (Jit::Impl::SpaceForBlocks).
            check(used_up_front - prelude < kRoutineRoom / 2, "new translators", "all routines take more than 2 MiB", 0);
        }
#endif
        {
            std::vector<std::thread> threads;
            for (size_t t = 0; t < 8; ++t)
                threads.emplace_back([&, t] {
                    for (size_t i = t; i < kPrograms; i += 8) {
                        Guest guest(code, base, on_demand, compile_again);
                        compare(guest, "new translators", i);
                    }
                });
            for (auto& thread : threads) thread.join();
        }
        {
            Guest guest(code, base, on_demand, compile_again);
            compare_all(guest, "one translator");
        }
        // The cache is emptied when less than 1 MiB is left, and 4 MiB for the
        // routines that are made on demand: every block does it, or every few.
        const size_t least = prelude + (size_t{1} << 20) + (on_demand ? kRoutineRoom : 0);
        for (size_t room : {size_t{0}, size_t{64} << 10, size_t{512} << 10}) {
            Guest guest(code, base, on_demand, compile_again, least + room);
            compare_all(guest, "small code cache");
            check(guest.env->emptied > 1 || room >= size_t{512} << 10, "small code cache", "never emptied", room);
        }
        {
            Guest guest(code, base, on_demand, compile_again);
            for (size_t i = 0; i < kPrograms; ++i) {
                guest.jit->ClearCache();
                compare(guest, "emptied on request", i / 2);
            }
        }
        // What another thread does to the translator while it runs.
        const auto beside = [&](const char* mode, auto&& other) {
            Guest guest(code, base, on_demand, compile_again);
            std::atomic<bool> stop{false};
            std::atomic<size_t> running{0}, done{0};
            std::thread thread([&] {
                while (!stop) {
                    done += other(*guest.jit, running.load());
                    std::this_thread::yield();
                }
            });
            while (!done) std::this_thread::yield();
            for (size_t round = 0; round < 2; ++round)
                for (size_t i = 0; i < kPrograms; ++i) {
                    running = i;
                    compare(guest, mode, i);
                }
            stop = true;
            thread.join();
        };
        beside("compiled by another thread", [&](A64::Jit& jit, size_t running) {
            size_t compiled = 0;
            for (size_t i = running + 1; i < kPrograms && i < running + 32; ++i)
                compiled += jit.Precompile(kCode + i * kProgramWords * 4, jit.GetFpcr(), 0) == A64::Jit::PrecompileResult::Compiled;
            return compiled;
        });
        // Run returns without running a block when the cache was to be emptied
        // while that was translated. Requests that always come sooner than a
        // translation ends (on Linux: this thread sleeps for 20 us if told to)
        // would keep the program where it is, so some of the pauses are long.
        beside("emptied by another thread", [&, times = 0u](A64::Jit& jit, size_t running) mutable {
            if (running % 2) jit.ClearCache();
            else jit.InvalidateCacheRange(kCode + running * kProgramWords * 4, kProgramWords * 4);
            std::this_thread::sleep_for(std::chrono::microseconds(20 << times++ % 9));
            return size_t{1};
        });
    }
}

// The cache's cold half fills up with blocks that need one routine; then one
// block needs hundreds, more than would be left if the translator emptied the
// cache without counting them. And one so long that its cold code and the
// routines together are more than what is committed when a block begins.
void test_long_blocks(uint64_t base) {
    constexpr size_t kFillers = 64, kFillerPrograms = 32, kWords = 12000, kLongerWords = 40000;
    std::vector<uint32_t> code;
    Rng rng{0x7654321};
    for (size_t i = 0; i < kFillers; ++i) {
        code.resize(code.size() + kFillerPrograms * kProgramWords - 2, 0xF9000001u);  // str x1, [x0]
        code.insert(code.end(), {kSvc, kEnd});
    }
    make_program(rng, code, kWords);
    code.resize((code.size() + kProgramWords - 1) / kProgramWords * kProgramWords, kEnd);
    const size_t longer = code.size() / kProgramWords;
    make_program(rng, code, kLongerWords);
    const State expected[2] = {Guest(code, 0, false, false).run(kFillers * kFillerPrograms), Guest(code, 0, false, false).run(longer)};
    for (const bool on_demand : {false, true}) {
        g_on_demand = on_demand;
        g_compile_again = false;
        const size_t prelude = Guest(code, base, on_demand, false).jit->CodeCacheUsed();
        size_t emptied = 0, kept = 0;
        for (size_t fill : {0, 4, 8, 12, 44, 48, 52, 56, 60, 64}) {
            // Where the cache is emptied, with and without room for the routines.
            Guest guest(code, base, on_demand, false, prelude + (size_t{fill < 16 ? 5u : 3u} << 20) + (size_t{256} << 10));
            for (size_t i = 0; i < fill; ++i) {
                guest.jit->SetRegister(0, reinterpret_cast<uint64_t>(guest.env->data.data()));  // does not fault
                guest.jit->SetPC(kCode + i * kFillerPrograms * kProgramWords * 4);
                guest.jit->Run();
            }
            check(guest.run(kFillers * kFillerPrograms) == expected[0] && !guest.env->wrong, "long block", "different result", fill);
            ++(guest.env->emptied ? emptied : kept);
        }
#ifndef __aarch64__
        check(emptied && kept, "long block", "the cache was always emptied, or never", 0);
#endif
        Guest guest(code, base, on_demand, false);
        check(guest.run(longer) == expected[1] && !guest.env->wrong, "longer block", "different result", 0);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const uint64_t programs = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : kPrograms;
    const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 0;
    const uint64_t base = no_memory();
    test_long_blocks(base);
    for (uint64_t i = 0; i * kPrograms < programs && !g_failures; ++i) test(seed + i, base);
    if (g_failures) return std::printf("%d failures\n", g_failures.load()), 1;
    std::printf("JIT_FALLBACKS_PASS\n");
    return 0;
}
