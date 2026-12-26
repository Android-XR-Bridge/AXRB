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
//   - have a code cache so small that it is emptied on the way,
//   - are told to empty it between programs,
//   - are compiled for by another thread while they run,
// each in both settings, with blocks that are compiled again after a fault and
// with blocks that fault every time. Prints JIT_FALLBACKS_PASS.

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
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
constexpr size_t kPrograms = 240;
constexpr size_t kDataSize = 0x1000;
constexpr uint32_t kSvc = 0xD4000001u;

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
    template <typename T>
    T read(uint64_t vaddr) {
        ++callbacks;
        T value{};
        if (vaddr - base <= kDataSize - sizeof(T)) std::memcpy(&value, &data[vaddr - base], sizeof(T));
        else wrong = true;
        return value;
    }
    template <typename T>
    void write(uint64_t vaddr, T value) {
        ++callbacks;
        if (vaddr - base <= kDataSize - sizeof(T)) std::memcpy(&data[vaddr - base], &value, sizeof(T));
        else wrong = true;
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

// `kProgramWords` instructions, the last one svc #0.
void make_program(Rng& rng, std::vector<uint32_t>& code) {
    const size_t end = code.size() + kProgramWords;
    const auto value = [&] {  // sometimes xzr
        uint32_t r;
        do r = rng.below(32);
        while (is_address(r) || r == 30);  // x30 is a status register
        return r;
    };
    while (code.size() < end - 3) {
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

    State run(size_t program) {
        Rng rng{0x9E3779B97F4A7C15ull * (program + 1)};
        const auto wide = [&] { return uint64_t{rng.next()} << 32 | rng.next(); };
        State state;
        for (auto& x : state.x) x = wide();
        for (auto& v : state.v) v = {wide(), wide()};
        for (auto& byte : env->data) byte = static_cast<uint8_t>(rng.next());
        for (uint32_t r : kAddress) state.x[r] = env->base + 16 * rng.below(kDataSize / 32);
        jit->SetRegisters(state.x);
        jit->SetVectors(state.v);
        jit->SetPstate(0);
        jit->SetPC(kCode + program * kProgramWords * 4);
        jit->Run();
        state = {jit->GetRegisters(), jit->GetVectors(), env->data};
        for (uint32_t r : kAddress) state.x[r] -= env->base;
        return state;
    }
};

int g_failures = 0;
bool g_on_demand = false, g_compile_again = false;  // the setting under test
void check(bool ok, const char* mode, const char* what, size_t program) {
    if (ok) return;
    if (++g_failures <= 20)
        std::printf("FAIL %s, made %s%s: %s (program %zu)\n", mode, g_on_demand ? "on demand" : "up front",
                    g_compile_again ? ", compiled again" : "", what, program);
}

}  // namespace

int main() {
    std::vector<uint32_t> code;
    Rng rng{0x1234567};
    for (size_t i = 0; i < kPrograms; ++i) make_program(rng, code);
    const uint64_t base = no_memory();

    std::vector<State> expected;
    {
        Guest guest(code, 0, false, false);
        for (size_t i = 0; i < kPrograms; ++i) expected.push_back(guest.run(i));
        bool called = guest.env->callbacks != 0;
#ifdef __aarch64__
        called = false;  // that translator always calls for a pair of registers
#endif
        if (called || guest.env->wrong) return std::printf("FAIL: the reference left its memory\n"), 1;
    }
    [[maybe_unused]] size_t used_up_front = 0;
    for (unsigned setting = 0; setting < 4; ++setting) {
        const bool on_demand = g_on_demand = (setting & 2) != 0, compile_again = g_compile_again = (setting & 1) != 0;
        const auto compare = [&](Guest& guest, const char* mode, size_t i) {
            const uint64_t before = guest.env->callbacks;
            check(guest.run(i) == expected[i], mode, "different result", i);
            check(!guest.env->wrong, mode, "an access outside the data, or an exception", i);
            check(guest.env->callbacks > before + kProgramWords / 2, mode, "accesses did not reach the callbacks", i);
        };
        size_t prelude = 0;
        for (size_t i = 0; i < kPrograms; i += 8) {
            Guest guest(code, base, on_demand, compile_again);
            prelude = guest.jit->CodeCacheUsed();
            compare(guest, "new translators", i);
        }
#ifndef __aarch64__
        if (!on_demand) used_up_front = prelude;
        else check(prelude + (size_t{512} << 10) < used_up_front, "new translators", "as large as with all routines", 0);
#endif
        {
            Guest guest(code, base, on_demand, compile_again);
            for (size_t round = 0; round < 2; ++round)
                for (size_t i = 0; i < kPrograms; ++i) compare(guest, "one translator", i);
        }
        // The cache is emptied when less than 1 MiB is left: every block does
        // it, or every few.
        for (size_t room : {size_t{0}, size_t{64} << 10, size_t{512} << 10}) {
            Guest guest(code, base, on_demand, compile_again, prelude + (size_t{1} << 20) + room);
            for (size_t round = 0; round < 2; ++round)
                for (size_t i = 0; i < kPrograms; ++i) compare(guest, "small code cache", i);
            check(guest.env->emptied > 1, "small code cache", "never emptied", room);
        }
        {
            Guest guest(code, base, on_demand, compile_again);
            for (size_t i = 0; i < kPrograms; ++i) {
                guest.jit->ClearCache();
                compare(guest, "emptied on request", i / 2);
            }
        }
        {
            Guest guest(code, base, on_demand, compile_again);
            std::atomic<bool> stop{false};
            std::atomic<size_t> running{0};
            size_t compiled = 0;
            std::thread ahead([&] {
                while (!stop) {
                    for (size_t i = running + 1; i < kPrograms && i < running + 32; ++i)
                        compiled += guest.jit->Precompile(kCode + i * kProgramWords * 4, guest.jit->GetFpcr(), 0) == A64::Jit::PrecompileResult::Compiled;
                    std::this_thread::yield();
                }
            });
            for (size_t round = 0; round < 2; ++round)
                for (size_t i = 0; i < kPrograms; ++i) {
                    running = i;
                    compare(guest, "compiled by another thread", i);
                }
            stop = true;
            ahead.join();
            check(compiled > 0, "compiled by another thread", "nothing was", 0);
        }
    }
    if (g_failures) return std::printf("%d failures\n", g_failures), 1;
    std::printf("JIT_FALLBACKS_PASS\n");
    return 0;
}
