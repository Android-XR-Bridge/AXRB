// What the translator keeps of blocks that were thrown away because their code
// changed (Dynarmic's A64::UserConfig::forget_dead_links, which the HLE runtime
// sets). Programs with a JIT of their own patch a call or a jump, flush it and
// run it, again and again.
//
// 1. A call that is patched and flushed again and again: each time costs the
//    same, where it costs more and more with the option off.
// 2. A block that is a jump and nothing else, in the place of the jump of the
//    block before it: when it is patched, and what it led to before changes
//    afterwards, the block before it must not go there again.
// 3. Blocks that leave out condition flags because the code behind them, the same
//    for all, overwrites them: all are translated again when that code changes.
// 4. Random functions, of which single words are changed or only flushed, between
//    runs, in the middle of a run (in a supervisor call), and while accesses to
//    memory that is not there have the running block translated again. After
//    each run a translator that has lived all the time must have the same state
//    as one that has just been emptied.
//
// Prints JIT_DEAD_LINKS_PASS. Arguments: the first seed and the number of runs.

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
constexpr size_t kJumps = 16;  // behind the functions: words that are a jump each
constexpr size_t kEnd = kFunctions * kFunctionWords + kJumps;
constexpr size_t kDataSize = 0x1000;
// Nothing is mapped there on any host: accesses fault, and go to the callbacks.
constexpr uint64_t kNoMemory = 0x100;
constexpr uint32_t kRet = 0xD65F03C0u, kSvc = 0xD4000001u, kPush = 0xA9BF7BFDu, kPop = 0xA8C17BFDu;  // of x29 and x30

uint32_t b(size_t from, size_t to) { return 0x14000000u | (static_cast<uint32_t>(to - from) & 0x03FFFFFFu); }
uint32_t bl(size_t from, size_t to) { return 0x80000000u | b(from, to); }
uint32_t mov(unsigned d, unsigned value) { return 0xD2800000u | value << 5 | d; }

struct Env final : A64::UserCallbacks {
    std::vector<uint32_t> code = std::vector<uint32_t>(kEnd + 1, kSvc);
    alignas(16) std::array<uint8_t, kDataSize> data{}, elsewhere{}, stack{};  // at x28, what x27 seems to point to, at sp
    A64::Jit* jit = nullptr;
    bool done = false, wrong = false;
    uint64_t faults = 0, changes_in_calls = 0;
    Rng in_calls{1};
    void (*change)(Env&, Rng&) = nullptr;

    std::optional<uint32_t> MemoryReadCode(uint64_t vaddr) override {
        const uint64_t index = (vaddr - kCode) / 4;
        return index < code.size() ? std::optional{code[index]} : std::nullopt;
    }
    // What x27 seems to point to; or the others, where an instruction replaced one that faulted.
    uint8_t* at(uint64_t vaddr, size_t bytes) {
        ++faults;
        if (vaddr - kNoMemory <= kDataSize - bytes) return &elsewhere[vaddr - kNoMemory];
        for (auto* memory : {&data, &stack}) {
            const uint64_t offset = vaddr - reinterpret_cast<uint64_t>(memory->data());
            if (offset <= kDataSize - bytes) return &(*memory)[offset];
        }
        stop();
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
    void CallSVC(uint32_t number) override {
        if (number == 0) {
            done = true;
            jit->HaltExecution();
        } else {
            ++changes_in_calls;
            change(*this, in_calls);
        }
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
    bool compact, check, forget, recompile;
    bool counting = false;  // cycles, with side exits: other kinds of links, some of them in cold code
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
        config.recompile_on_fastmem_failure = setting.recompile;
        config.enable_cycle_counting = setting.counting;
        config.guest_call_stack = true;
        config.omit_dead_flags = true;
        config.block_side_exits = setting.counting ? 4 : 0;
        config.code_cache_size = 256 << 20;
        config.compact_tables = setting.compact;
        config.check_compact_tables = setting.check;
        config.forget_dead_links = setting.forget;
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
        jit->SetSP(reinterpret_cast<uint64_t>(env.stack.data()) + kDataSize);
        jit->SetRegister(30, kCode + kEnd * 4);
        jit->SetPC(kCode + word * 4);
        for (env.done = false; !env.done;) jit->Run();
        jit->ClearHalt();
        return jit->GetRegister(0);
    }
};

// ---- 1. The same call patched again and again ------------------------------

bool test_growth() {
    constexpr int kChunks = 60, kPatches = 100;
    // Both at the same time, so that whatever else the computer does slows both.
    Machine kept{{"", true, false, false, true}}, forgotten{{"", true, false, true, true}};
    double kept_last = 1e9, first = 1e9, last = 1e9;
    for (Machine* machine : {&kept, &forgotten}) {
        std::vector<uint32_t>& code = machine->env.code;
        code[0] = kPush;
        code[2] = kPop;
        code[3] = kRet;
        for (unsigned i = 0; i < 2; ++i) {
            code[32 + i * 16] = mov(0, i + 1);
            code[33 + i * 16] = kRet;
        }
    }
    for (int chunk = 0; chunk < kChunks; ++chunk) {
        for (Machine* machine : {&kept, &forgotten}) {
            const auto start = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < kPatches; ++i) {
                machine->env.code[1] = bl(1, 32 + i % 2 * 16);
                machine->flush(0, 16);  // a cache line, and so what follows the call as well
                if (machine->call(0) != i % 2 + 1) {
                    std::puts("FAIL: a patched call went to the old function");
                    return false;
                }
            }
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / kPatches;
            if (chunk >= kChunks - 15) {
                double& least = machine == &kept ? kept_last : last;
                least = std::min(least, us);
            } else if (chunk < 15 && machine == &forgotten) {
                first = std::min(first, us);
            }
        }
    }
    const bool passed = last < first * 3 && kept_last > last * 2;
    std::printf("%s: a patched call after %d patches: %.1f us (%.1f us at first; %.1f us with the option off)\n",
                passed ? "ok" : "FAIL", kChunks * kPatches, last, first, kept_last);
    return passed;
}

// ---- 2. A jump in the place of a jump --------------------------------------

bool test_jump_after_call(const Setting& setting) {
    Machine machine{setting};
    std::vector<uint32_t>& code = machine.env.code;
    code[0] = kPush;
    code[1] = bl(1, 16);  // the block behind it takes the place of the jump to it,
    code[2] = b(2, 32);   // and is a jump itself
    code[16] = kRet;
    for (size_t i = 0; i < 2; ++i) {
        code[32 + i * 16] = mov(0, static_cast<unsigned>(i + 1));
        code[33 + i * 16] = kPop;
        code[34 + i * 16] = kRet;
    }
    code[64] = kPush;
    code[65] = b(65, 32);
    bool passed = machine.call(0) == 1;
    machine.change(2, b(2, 48));
    passed &= machine.call(0) == 2;
    machine.flush(32, 3);  // where it led to is thrown away,
    passed &= machine.call(0) == 2;
    passed &= machine.call(64) == 1;  // and translated again
    passed &= machine.call(0) == 2;
    if (!passed) std::printf("FAIL: %s: a patched jump went to the old target\n", setting.name);
    return passed;
}

// ---- 3. Blocks that rely on the same code ----------------------------------

bool test_common_exit(const Setting& setting) {
    constexpr size_t kBlocks = 100;
    Machine machine{setting};
    std::vector<uint32_t>& code = machine.env.code;
    code[0] = 0xF100003Fu;  // cmp x1, #0
    code[1] = mov(0, 7);
    code[2] = kRet;
    for (size_t i = 0; i < kBlocks; ++i) {
        code[4 + i * 2] = 0xF100001Fu | static_cast<uint32_t>(i) << 10;  // cmp x0, #i
        code[5 + i * 2] = b(5 + i * 2, 0);
    }
    bool passed = true;
    for (int repeat = 0; repeat < 4; ++repeat) {
        for (size_t i = 0; i < kBlocks; ++i) {
            passed &= machine.call(4 + i * 2) == 7;
            if (i % 3 == 0) machine.flush(4 + i * 2, 1);
        }
    }
    code[0] = 0x9A9F17E0u;  // cset x0, eq
    code[1] = kRet;
    machine.flush(0, 2);
    for (size_t i = 0; i < kBlocks; ++i) {
        machine.jit->SetRegister(0, i);
        passed &= machine.call(4 + i * 2) == 1;
        machine.jit->SetRegister(0, i + 1);
        passed &= machine.call(4 + i * 2) == 0;
    }
    if (!passed) std::printf("FAIL: %s: flags that are needed now were left out\n", setting.name);
    return passed;
}

// ---- 4. Random changes -----------------------------------------------------

size_t function(Rng& rng) { return rng.below(kFunctions) * kFunctionWords; }
// A function, or a jump behind `after`.
size_t function_or_jump(Rng& rng, size_t after) {
    const size_t first = std::max(after + 1, kFunctions * kFunctionWords);
    return first < kEnd && rng.below(2) ? first + rng.below(static_cast<unsigned>(kEnd - first)) : function(rng);
}

// The word at this place. A function counts x26 down and returns when it is 0:
// however they call each other, it ends.
uint32_t word_at(size_t word, Rng& rng) {
    if (word >= kFunctions * kFunctionWords) return b(word, function_or_jump(rng, word));
    const uint32_t d = rng.below(8), n = rng.below(8), m = rng.below(8);
    const uint32_t base = rng.below(3) ? 28 : 27;
    const size_t place = word % kFunctionWords;
    switch (place) {
    case 0: return 0xB4000000u | 14 << 5 | 26;                  // cbz x26, the last word
    case 1: return 0xD1000000u | 1 << 10 | 26 << 5 | 26;        // sub x26, x26, #1
    case 2: return kPush;
    case 12: return kPop;
    case 13: return rng.below(3) ? kRet : b(word, function_or_jump(rng, word));
    case 14: return kRet;
    case 15: return kRet;
    default: break;
    }
    const uint32_t ahead = 1 + rng.below(static_cast<unsigned>(12 - place));
    switch (rng.below(16)) {
    case 0:
    case 1:
    case 2: return bl(word, function_or_jump(rng, word));
    case 3:
    case 4: return b(word, word + ahead);
    case 5:
    case 6: return 0x54000000u | ahead << 5 | rng.below(14);                                       // b.cond
    case 7: return (rng.below(2) ? 0xB4000000u : 0x35000000u) | ahead << 5 | d;                    // cbz x, cbnz w
    case 8: return 0xF1000000u | rng.below(8) << 10 | n << 5 | 31;                                 // cmp x, #
    case 9: return 0x9A9F07E0u | rng.below(14) << 12 | d;                                          // cset x, cond
    case 10: return (rng.below(2) ? 0xF9400000u : 0xF9000000u) | rng.below(500) << 10 | base << 5 | d;  // ldr x, str x
    case 11: return rng.below(4) ? 0x39400000u | rng.below(4000) << 10 | base << 5 | d : 0xD4000001u | 1 << 5;  // ldrb w; svc #1
    case 12: return 0xCB000000u | m << 16 | n << 5 | d;                                            // sub x, x, x
    case 13: return 0xCA000000u | m << 16 | rng.below(64) << 10 | n << 5 | d;                      // eor x, x, x, lsl #
    default: return 0x91000000u | rng.below(4096) << 10 | n << 5 | d;                              // add x, x, #
    }
}

// Changes a word or a function, or nothing, and flushes no more than that.
void change(Env& env, Rng& rng) {
    size_t first = rng.below(static_cast<unsigned>(kEnd)), words = 1;
    switch (rng.below(8)) {
    case 0:
        first = function(rng);
        words = kFunctionWords;
        break;
    case 1:
    case 2:
        first = kFunctions * kFunctionWords + rng.below(kJumps);
        break;
    default:
        break;
    }
    if (rng.below(4)) {
        for (size_t i = 0; i < words; ++i) env.code[first + i] = word_at(first + i, rng);
    } else if (rng.below(8) == 0) {
        words = 1 + rng.below(static_cast<unsigned>(kEnd - first));
    }
    env.jit->InvalidateCacheRange(kCode + first * 4, words * 4);
}

uint64_t run(Machine& machine, size_t entry, uint64_t seed) {
    Rng rng{seed};
    for (int i = 0; i < 8; ++i) machine.jit->SetRegister(i, rng.next());
    machine.jit->SetRegister(26, 60);
    machine.jit->SetRegister(27, kNoMemory);
    machine.jit->SetRegister(28, reinterpret_cast<uint64_t>(machine.env.data.data()));
    machine.env.in_calls = rng;
    machine.env.change = change;
    machine.call(entry);

    uint64_t hash = 0xcbf29ce484222325ull;
    const auto mix = [&](uint64_t value) { hash = (hash ^ value) * 0x100000001b3ull; };
    for (int i = 0; i < 27; ++i) mix(machine.jit->GetRegister(i));
    mix(machine.jit->GetPC());
    for (const auto* memory : {&machine.env.data, &machine.env.elsewhere}) {
        for (size_t i = 0; i < kDataSize; i += 8) {
            uint64_t value;
            std::memcpy(&value, &(*memory)[i], 8);
            mix(value);
        }
    }
    return hash;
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
        const uint64_t run_seed = rng.next() | 1;
        if (run(lives, entry, run_seed) != run(emptied, entry, run_seed) || lives.env.wrong || emptied.env.wrong || lives.env.code != emptied.env.code) {
            std::printf("FAIL: %s, seed %llu: run %d went another way than in an empty translator\n", setting.name, static_cast<unsigned long long>(seed), i);
            return false;
        }
    }
    std::printf("ok: %s, seed %llu: %d runs, %llu changes in the middle of one, %llu accesses in callbacks\n", setting.name, static_cast<unsigned long long>(seed),
                runs, static_cast<unsigned long long>(lives.env.changes_in_calls), static_cast<unsigned long long>(lives.env.faults));
    return lives.env.changes_in_calls != 0 && lives.env.faults != 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const uint64_t first_seed = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1;
    const int runs = argc > 2 ? std::atoi(argv[2]) : 1500;
    // JIT_DEAD_LINKS_KEEP=1: with the option off, which the test must notice (on x64).
    const char* const keep = std::getenv("JIT_DEAD_LINKS_KEEP");
    const bool forget = !(keep && *keep == '1');
    const Setting settings[] = {
        {"compact tables", true, false, forget, true},
        {"compact tables, compared with the hash maps", true, true, forget, true},
        {"compact tables, compared with the hash maps, counting cycles", true, true, forget, true, true},
        {"compact tables, faulting every time", true, false, forget, false},
        {"hash maps", false, false, forget, true},
    };
    bool passed = test_growth();
    uint64_t seed = first_seed;
    for (const Setting& setting : settings) {
        passed &= test_jump_after_call(setting);
        passed &= test_common_exit(setting);
        for (int i = 0; i < 2; ++i) passed &= test_random(setting, seed++, runs);
    }
    std::puts(passed ? "JIT_DEAD_LINKS_PASS" : "JIT_DEAD_LINKS_FAIL");
    return passed ? 0 : 1;
}
