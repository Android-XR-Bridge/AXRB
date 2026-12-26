// A guest jump on its own (`b target`), whose code is then changed.
//
// The translator puts a block in the place of the jump that ends the block
// before it. If the new block is a jump and nothing else, both jumps were at one
// address: when the guest changed the second one, and what it had led to went
// away later, the block before it was sent there again, to code that had been
// replaced. (`bl f; b x`, with `b x` patched to `b y`, then x changed.)
//
// 1. The jump behind a call, a conditional branch and another jump.
// 2. Random functions with many such jumps, of which words are changed or only
//    flushed. After each run, a translator that has lived all the time must have
//    the same registers as one that has just been emptied.
//
// Each with the options of the ART-based mode and of the HLE runtime
// (src/cpu.cpp), and with those that link blocks in other ways.
//
// Prints JIT_LONE_JUMP_PASS. Arguments: the first seed and the number of runs.

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <vector>

namespace {

using namespace Dynarmic;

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

constexpr uint64_t kCode = 0x10000;
constexpr size_t kFunctions = 24, kFunctionWords = 16;
constexpr size_t kJumps = 24;  // behind the functions: words that are a jump each
constexpr size_t kEnd = kFunctions * kFunctionWords + kJumps;
constexpr uint32_t kRet = 0xD65F03C0u, kSvc = 0xD4000001u, kPush = 0xA9BF7BFDu, kPop = 0xA8C17BFDu;  // of x29 and x30

uint32_t b(size_t from, size_t to) { return 0x14000000u | (static_cast<uint32_t>(to - from) & 0x03FFFFFFu); }
uint32_t bl(size_t from, size_t to) { return 0x80000000u | b(from, to); }
uint32_t cbz(size_t from, size_t to, unsigned x) { return 0xB4000000u | static_cast<uint32_t>(to - from) << 5 | x; }
uint32_t mov(unsigned d, unsigned value) { return 0xD2800000u | value << 5 | d; }

struct Env final : A64::UserCallbacks {
    std::vector<uint32_t> code = std::vector<uint32_t>(kEnd + 1, kSvc);
    alignas(16) std::array<uint8_t, 0x1000> stack{};
    A64::Jit* jit = nullptr;
    bool done = false, wrong = false;

    std::optional<uint32_t> MemoryReadCode(uint64_t vaddr) override {
        const uint64_t index = (vaddr - kCode) / 4;
        return index < code.size() ? std::optional{code[index]} : std::nullopt;
    }
    // (Only the stack is used, and it does not fault.)
    uint8_t MemoryRead8(uint64_t) override { return stop(), uint8_t{}; }
    uint16_t MemoryRead16(uint64_t) override { return stop(), uint16_t{}; }
    uint32_t MemoryRead32(uint64_t) override { return stop(), 0; }
    uint64_t MemoryRead64(uint64_t) override { return stop(), 0; }
    A64::Vector MemoryRead128(uint64_t) override { return stop(), A64::Vector{}; }
    void MemoryWrite8(uint64_t, uint8_t) override { stop(); }
    void MemoryWrite16(uint64_t, uint16_t) override { stop(); }
    void MemoryWrite32(uint64_t, uint32_t) override { stop(); }
    void MemoryWrite64(uint64_t, uint64_t) override { stop(); }
    void MemoryWrite128(uint64_t, A64::Vector) override { stop(); }
    void InterpreterFallback(uint64_t, size_t) override { stop(); }
    void ExceptionRaised(uint64_t, A64::Exception) override { stop(); }
    void CallSVC(uint32_t) override {
        done = true;
        jit->HaltExecution();
    }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
    uint64_t GetCNTPCT() override { return 0; }

    void stop() {
        wrong = done = true;
        jit->HaltExecution();
    }
};

struct Setting {
    const char* name;
    bool hle;  // else the ART-based mode
    unsigned side_exits = 0;
    bool counting = false;  // cycles
};

struct Machine {
    Env env;
    ExclusiveMonitor monitor{1};
    std::unique_ptr<A64::Jit> jit;

    explicit Machine(const Setting& setting) {
        A64::UserConfig config;
        config.callbacks = &env;
        config.global_monitor = &monitor;
        config.fastmem_pointer = 0;
        config.fastmem_address_space_bits = 64;
        config.silently_mirror_fastmem = false;
        config.recompile_on_fastmem_failure = true;
        config.fastmem_exclusive_access = true;
        config.guest_call_stack = setting.hle;
        config.omit_dead_flags = setting.hle;
        config.exclusive_loops_as_atomics = setting.hle;
        config.block_side_exits = setting.side_exits;
        config.block_instruction_limit = 64;
        config.enable_cycle_counting = setting.counting;
        config.wall_clock_cntpct = true;
        config.define_unpredictable_behaviour = true;
        config.unsafe_optimizations = true;
        config.optimizations |= OptimizationFlag::Unsafe_InaccurateNaN | OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        if (!setting.hle) config.optimizations |= OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
        config.code_cache_size = 64 << 20;
        jit = std::make_unique<A64::Jit>(config);
        env.jit = jit.get();
    }
    void change(size_t word, uint32_t value) {
        env.code[word] = value;
        flush(word, 1);
    }
    void flush(size_t word, size_t words) { jit->InvalidateCacheRange(kCode + word * 4, words * 4); }
    // Until it returns; its x0.
    uint64_t call(size_t word) {
        jit->SetSP(reinterpret_cast<uint64_t>(env.stack.data()) + env.stack.size());
        jit->SetRegister(30, kCode + kEnd * 4);
        jit->SetPC(kCode + word * 4);
        for (env.done = false; !env.done;) jit->Run();
        jit->ClearHalt();
        return jit->GetRegister(0);
    }
};

// ---- 1. A jump in the place of a jump --------------------------------------

bool test_patched(const Setting& setting) {
    constexpr size_t kLone = 8, kFunction = 16, kOld = 32, kNew = 48, kOther = 64;
    struct Before {
        const char* name;
        size_t lone;
        std::vector<uint32_t> code;  // at 0; x1 is 1
    };
    const Before cases[] = {
        {"a call", 2, {kPush, bl(1, kFunction)}},
        {"a conditional branch", 2, {kPush, cbz(1, kOther, 1)}},
        {"a jump", kLone, {kPush, b(1, kLone)}},
        {"a jump that follows a jump", kLone, {kPush, b(1, kLone - 1), kSvc, kSvc, kSvc, kSvc, kSvc, b(kLone - 1, kLone)}},
    };
    bool passed = true;
    for (const Before& before : cases) {
        Machine machine{setting};
        std::vector<uint32_t>& code = machine.env.code;
        std::copy(before.code.begin(), before.code.end(), code.begin());
        code[before.lone] = b(before.lone, kOld);
        code[kFunction] = kRet;
        for (size_t at : {kOld, kNew}) {
            code[at] = mov(0, at == kOld ? 1 : 2);
            code[at + 1] = kPop;
            code[at + 2] = kRet;
        }
        code[kOther] = kPush;
        code[kOther + 1] = b(kOther + 1, kOld);
        machine.jit->SetRegister(1, 1);
        const auto expect = [&](const char* when, size_t entry, uint64_t value) {
            if (const uint64_t x0 = machine.call(entry); x0 != value) {
                std::printf("FAIL: %s, a jump behind %s: %llu instead of %llu %s\n", setting.name, before.name,
                            static_cast<unsigned long long>(x0), static_cast<unsigned long long>(value), when);
                passed = false;
            }
        };
        expect("at first", 0, 1);
        machine.change(before.lone, b(before.lone, kNew));
        expect("after it was patched", 0, 2);
        machine.change(kOld, mov(0, 3));
        expect("after its old target was changed", 0, 2);
        expect("from elsewhere", kOther, 3);
        expect("after its old target was translated again", 0, 2);
        machine.change(kNew, mov(0, 4));
        expect("after its new target was changed", 0, 4);
    }
    if (passed) std::printf("ok: %s: patched jumps behind other code\n", setting.name);
    return passed;
}

// ---- 2. Random changes -----------------------------------------------------

size_t function(Rng& rng) { return rng.below(kFunctions) * kFunctionWords; }
// A function, or a jump behind `after`.
size_t function_or_jump(Rng& rng, size_t after) {
    const size_t first = std::max(after + 1, kFunctions * kFunctionWords);
    return first < kEnd && rng.below(3) ? first + rng.below(static_cast<unsigned>(kEnd - first)) : function(rng);
}

// The word at this place. A function counts x26 down and returns when it is 0:
// however they call each other, it ends.
uint32_t word_at(size_t word, Rng& rng) {
    if (word >= kFunctions * kFunctionWords) return b(word, function_or_jump(rng, word));
    // (x15 to x17 are where the state's displacement is shortest on x64.)
    const uint32_t d = 12 + rng.below(8), n = 12 + rng.below(8);
    const size_t place = word % kFunctionWords;
    switch (place) {
    case 0: return cbz(0, 14, 26);
    case 1: return 0xD1000000u | 1 << 10 | 26 << 5 | 26;  // sub x26, x26, #1
    case 2: return kPush;
    case 12: return kPop;
    case 13: return rng.below(3) ? kRet : b(word, function_or_jump(rng, word));
    case 14:
    case 15: return kRet;
    default: break;
    }
    const uint32_t ahead = 1 + rng.below(static_cast<unsigned>(12 - place));
    switch (rng.below(12)) {
    case 0:
    case 1:
    case 2: return bl(word, function_or_jump(rng, word));
    case 3:
    case 4: return b(word, word + ahead);
    case 5: return 0x54000000u | ahead << 5 | rng.below(14);                                     // b.cond
    case 6: return cbz(0, ahead, d) | rng.below(2) << 24;                                        // cbz x, cbnz x
    case 7: return 0x36000000u | rng.below(2) << 24 | rng.below(4) << 19 | ahead << 5 | d;       // tbz w, tbnz w
    case 8: return 0xF1000000u | rng.below(8) << 10 | n << 5 | 31;                               // cmp x, #
    case 9: return 0x9A9F07E0u | rng.below(14) << 12 | d;                                        // cset x, cond
    default: return 0x91000000u | rng.below(4096) << 10 | n << 5 | d;                            // add x, x, #
    }
}

// Changes a word, or nothing, and flushes no more than that.
void change(Env& env, Rng& rng) {
    const size_t word = rng.below(3) ? rng.below(static_cast<unsigned>(kEnd)) : kFunctions * kFunctionWords + rng.below(kJumps);
    if (rng.below(4)) env.code[word] = word_at(word, rng);
    env.jit->InvalidateCacheRange(kCode + word * 4, 4);
}

std::array<uint64_t, 32> run(Machine& machine, size_t entry, Rng rng) {
    for (int i = 0; i < 26; ++i) machine.jit->SetRegister(i, rng.below(3) ? rng.next() : 0);
    machine.jit->SetRegister(26, 60);
    machine.call(entry);
    std::array<uint64_t, 32> state{};
    for (int i = 0; i < 31; ++i) state[i] = machine.jit->GetRegister(i);
    state[29] = 0;  // the frame pointer: each has its own stack
    state[31] = machine.jit->GetPC();
    return state;
}

bool test_random(const Setting& setting, uint64_t seed, int runs) {
    Machine lives{setting}, emptied{setting};
    Rng rng{seed * 0x9E3779B97F4A7C15ull + 1};
    for (size_t i = 0; i < kEnd; ++i) lives.env.code[i] = emptied.env.code[i] = word_at(i, rng);
    for (int i = 0; i < runs; ++i) {
        const Rng before = rng;
        for (Machine* machine : {&lives, &emptied}) {
            rng = before;
            for (unsigned changes = rng.below(4); changes; --changes) change(machine->env, rng);
        }
        emptied.jit->ClearCache();
        const size_t entry = function(rng);
        const Rng registers{rng.next() | 1ull};
        if (run(lives, entry, registers) != run(emptied, entry, registers) || lives.env.wrong || emptied.env.wrong || lives.env.code != emptied.env.code) {
            std::printf("FAIL: %s, seed %llu: run %d went another way than in an empty translator\n", setting.name, static_cast<unsigned long long>(seed), i);
            return false;
        }
    }
    std::printf("ok: %s, seed %llu: %d runs\n", setting.name, static_cast<unsigned long long>(seed), runs);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const uint64_t first_seed = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1;
    const int runs = argc > 2 ? std::atoi(argv[2]) : 2000;
    const Setting settings[] = {
        {"ART-based mode", false},
        {"HLE runtime", true},
        {"ART-based mode with side exits", false, 4},
        {"HLE runtime with side exits", true, 4},
        {"HLE runtime, counting cycles", true, 4, true},
    };
    bool passed = true;
    uint64_t seed = first_seed;
    for (const Setting& setting : settings) {
        passed &= test_patched(setting);
        for (int i = 0; i < 2; ++i) passed &= test_random(setting, seed++, runs);
    }
    std::puts(passed ? "JIT_LONE_JUMP_PASS" : "JIT_LONE_JUMP_FAIL");
    return passed ? 0 : 1;
}
