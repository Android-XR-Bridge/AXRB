// Blocks that continue behind an unconditional B (Dynarmic's
// A64::TranslationOptions::block_follow_jumps, AXRB_DIRECT_BLOCK_JUMPS=<n>).
//
//   jit_block_jumps               everything below; prints JIT_BLOCK_JUMPS_PASS
//   jit_block_jumps child EXITS   the programs once, with block_side_exits=EXITS
//                                 and whatever AXRB_DIRECT_BLOCK_JUMPS says: one
//                                 line per result (what the parent compares)
//   jit_block_jumps asm           the host code of the example block, off and on
//
// JUMPS_CYCLES in the environment (set to anything) runs all of it with cycle
// counting; both modes have to pass.
//
// 1. The translator alone: which B is followed (forwards, near, same page,
//    within the count and the instruction limit, not single-stepping, never
//    BL), that the block's range covers every instruction it was made from,
//    and that a register read behind the jump takes the value the block holds.
// 2. Translated code: random programs of forward branches, and programs that
//    rewrite their code with targeted invalidation, run with the option off
//    and on (and with side exits off and on) in child processes. Their final
//    states, tick counts, exception addresses and single-stepped runs must be
//    identical, and the option must really have merged blocks.
//
// Built by direct/CMakeLists.txt as axrb-jit-block-jumps-test, with Dynarmic's
// src directory and Boost on the include path and dynarmic, fmt::fmt and
// merry::mcl linked (it uses Dynarmic's internal headers). The tests
// "jit-block-jumps" and "jit-block-jumps-cycles" (JUMPS_CYCLES=1) run it:
//   ctest --test-dir build/direct -C Release -R jit-block-jumps
// Both start without AXRB_DIRECT_BLOCK_JUMPS, whatever the caller has set.

#include <dynarmic/frontend/A64/a64_location_descriptor.h>
#include <dynarmic/frontend/A64/a64_types.h>
#include <dynarmic/frontend/A64/translate/a64_translate.h>
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/ir/basic_block.h>
#include <dynarmic/ir/opcodes.h>
#include <dynarmic/ir/opt/passes.h>
#include <dynarmic/ir/terminal.h>

#include <boost/variant/get.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace Dynarmic;

constexpr uint64_t kCode = 0x10000;
constexpr size_t kCodeWords = 0x2000;  // eight pages
constexpr uint64_t kData = 0x80000;
constexpr size_t kDataSize = 0x1000;

// ---- A64 encodings -------------------------------------------------------
uint32_t add_x(unsigned d, unsigned n, unsigned imm) { return 0x91000000u | imm << 10 | n << 5 | d; }
uint32_t add_w(unsigned d, unsigned n, unsigned imm) { return 0x11000000u | imm << 10 | n << 5 | d; }
uint32_t sub_x(unsigned d, unsigned n, unsigned imm) { return 0xD1000000u | imm << 10 | n << 5 | d; }
uint32_t movz_x(unsigned d, unsigned imm) { return 0xD2800000u | imm << 5 | d; }
uint32_t add_r(unsigned d, unsigned n, unsigned m) { return 0x8B000000u | m << 16 | n << 5 | d; }
uint32_t eor_r(unsigned d, unsigned n, unsigned m) { return 0xCA000000u | m << 16 | n << 5 | d; }
uint32_t cmp_x(unsigned n, unsigned imm) { return 0xF1000000u | imm << 10 | n << 5 | 31; }
uint32_t b(int words) { return 0x14000000u | (static_cast<uint32_t>(words) & 0x03FFFFFFu); }
uint32_t bl(int words) { return 0x94000000u | (static_cast<uint32_t>(words) & 0x03FFFFFFu); }
uint32_t b_cond(unsigned cond, int words) { return 0x54000000u | (static_cast<uint32_t>(words) & 0x7FFFFu) << 5 | cond; }
uint32_t cbz_x(unsigned t, int words) { return 0xB4000000u | (static_cast<uint32_t>(words) & 0x7FFFFu) << 5 | t; }
uint32_t cbnz_w(unsigned t, int words) { return 0x35000000u | (static_cast<uint32_t>(words) & 0x7FFFFu) << 5 | t; }
uint32_t tbz(unsigned t, unsigned bit, int words) { return 0x36000000u | bit << 19 | (static_cast<uint32_t>(words) & 0x3FFFu) << 5 | t; }
uint32_t ldr_x(unsigned t, unsigned n, unsigned offset) { return 0xF9400000u | (offset / 8) << 10 | n << 5 | t; }
uint32_t str_x(unsigned t, unsigned n, unsigned offset) { return 0xF9000000u | (offset / 8) << 10 | n << 5 | t; }
uint32_t scvtf_d(unsigned d, unsigned n) { return 0x9E620000u | n << 5 | d; }
uint32_t fadd_d(unsigned d, unsigned n, unsigned m) { return 0x1E602800u | m << 16 | n << 5 | d; }
uint32_t adr(unsigned d, int bytes) { return 0x10000000u | (static_cast<uint32_t>(bytes) & 3u) << 29 | ((static_cast<uint32_t>(bytes) >> 2) & 0x7FFFFu) << 5 | d; }
constexpr uint32_t kSvc = 0xD4000001u;
constexpr uint32_t kRet = 0xD65F03C0u;
constexpr uint32_t kNop = 0xD503201Fu;

int g_failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
            ++g_failures; \
        } \
    } while (0)

// ---- 1. The translator ---------------------------------------------------
struct Image {
    std::map<uint64_t, uint32_t> words;
    std::set<uint64_t> fetched;
    uint32_t fill = kRet;
    std::set<uint64_t> holes;  // not readable

    void put(uint64_t at, std::initializer_list<uint32_t> code) {
        for (uint32_t word : code) {
            words[at] = word;
            at += 4;
        }
    }
    A64::MemoryReadCodeFuncType reader() {
        return [this](uint64_t vaddr) -> std::optional<uint32_t> {
            fetched.insert(vaddr);
            if (holes.count(vaddr)) return std::nullopt;
            const auto found = words.find(vaddr);
            return found == words.end() ? fill : found->second;
        };
    }
};

struct Translated {
    IR::Block block;
    uint64_t end;
    size_t cycles;
    std::set<uint64_t> fetched;
};

A64::TranslationOptions options_with(unsigned jumps, unsigned exits = 0, unsigned limit = 64) {
    A64::TranslationOptions options;
    options.block_follow_jumps = jumps;
    options.block_side_exits = exits;
    options.block_instruction_limit = limit;
    return options;
}

Translated translate(Image& image, uint64_t pc, A64::TranslationOptions options, bool single_step = false) {
    image.fetched.clear();
    const A64::LocationDescriptor location{pc, FP::FPCR{0}, single_step};
    IR::Block block = A64::Translate(location, image.reader(), options);
    Optimization::A64GetSetElimination(block);
    Optimization::DeadCodeElimination(block);
    Optimization::ConstantPropagation(block);
    Optimization::DeadCodeElimination(block);
    Optimization::VerificationPass(block);
    const uint64_t end = A64::LocationDescriptor{block.EndLocation()}.PC();
    const size_t cycles = block.CycleCount();
    // The range the backend registers for invalidation is [pc, end): every
    // instruction the block was made from has to be inside.
    for (uint64_t at : image.fetched) {
        if (at < pc || at >= end) {
            std::printf("FAIL: block %llx..%llx fetched %llx outside its range\n", static_cast<unsigned long long>(pc),
                        static_cast<unsigned long long>(end), static_cast<unsigned long long>(at));
            ++g_failures;
        }
    }
    return {std::move(block), end, cycles, image.fetched};
}

std::optional<uint64_t> links_to(const IR::Block& block) {
    const IR::Terminal terminal = block.GetTerminal();
    if (const auto* link = boost::get<IR::Term::LinkBlock>(&terminal)) return A64::LocationDescriptor{link->next}.PC();
    return std::nullopt;
}

size_t count(const IR::Block& block, IR::Opcode opcode) {
    size_t n = 0;
    for (const auto& inst : block)
        if (inst.GetOpcode() == opcode) ++n;
    return n;
}

size_t reads_of_x(const IR::Block& block, A64::Reg reg) {
    size_t n = 0;
    for (const auto& inst : block)
        if ((inst.GetOpcode() == IR::Opcode::A64GetX || inst.GetOpcode() == IR::Opcode::A64GetW) && inst.GetArg(0).GetA64RegRef() == reg) ++n;
    return n;
}

void translator_tests() {
    const uint64_t B = kCode;

    {  // The example: a value computed before the jump, used behind it.
        Image image;
        image.put(B, {add_x(0, 0, 1), b(2), add_x(0, 0, 0x100), add_x(1, 0, 2), str_x(0, 28, 0), kRet});
        const Translated off = translate(image, B, options_with(0));
        CHECK(off.end == B + 8 && off.cycles == 2 && links_to(off.block) == B + 12);
        const Translated tail = translate(image, B + 12, options_with(0));
        CHECK(reads_of_x(tail.block, A64::Reg::R0) == 1);  // on its own, the target reads X0 from the guest state

        const Translated on = translate(image, B, options_with(4));
        CHECK(on.end == B + 24 && on.cycles == 5 && !links_to(on.block));
        CHECK(on.fetched.count(B + 8) == 0);                // the instruction jumped over is not translated
        CHECK(reads_of_x(on.block, A64::Reg::R0) == 1);     // X0 is read once, by the first instruction
        CHECK(count(on.block, IR::Opcode::A64SetX) == 2);   // X0 and X1, once each
    }
    {  // Backwards: a loop. Never followed.
        Image image;
        image.put(B, {add_x(0, 0, 1), kNop, b(-2)});
        const Translated t = translate(image, B + 4, options_with(8));
        CHECK(t.end == B + 12 && links_to(t.block) == B);
        image.put(B + 0x20, {b(0)});  // to itself
        const Translated self = translate(image, B + 0x20, options_with(8));
        CHECK(self.end == B + 0x24 && links_to(self.block) == B + 0x20 && self.cycles == 1);
    }
    {  // BL is a call: the block ends.
        Image image;
        image.put(B, {add_x(0, 0, 1), bl(2), kNop, add_x(1, 0, 2), kRet});
        const Translated t = translate(image, B, options_with(8));
        CHECK(t.end == B + 8 && links_to(t.block) == B + 12 && count(t.block, IR::Opcode::PushRSB) == 1);
    }
    {  // The distance: 256 bytes by default.
        Image image;
        image.fill = kRet;
        image.put(B, {b(64)});
        CHECK(translate(image, B, options_with(8)).end == B + 256 + 4);
        image.put(B, {b(65)});
        const Translated beyond = translate(image, B, options_with(8));
        CHECK(beyond.end == B + 4 && links_to(beyond.block) == B + 260);
        A64::TranslationOptions wide = options_with(8);
        wide.block_jump_span = 1024;
        CHECK(translate(image, B, wide).end == B + 260 + 4);
    }
    {  // Not to another page, however near.
        Image image;
        image.put(B + 0xFF8, {add_x(0, 0, 1), b(1), add_x(1, 0, 2), kRet});
        const Translated t = translate(image, B + 0xFF8, options_with(8));
        CHECK(t.end == B + 0x1000 && links_to(t.block) == B + 0x1000);
        image.put(B + 0xFF0, {b(2), kNop, add_x(1, 0, 2), kRet});  // up to the page's last instruction: followed
        CHECK(translate(image, B + 0xFF0, options_with(8)).end == B + 0x1000);
    }
    {  // Single-stepping: one instruction, and the step lands on the target.
        Image image;
        image.put(B, {b(2), kNop, add_x(1, 0, 2), kRet});
        const Translated t = translate(image, B, options_with(8), true);
        CHECK(t.end == B + 4 && t.cycles == 1 && links_to(t.block) == B + 8);
    }
    {  // The count, and a B to a B to a B.
        Image image;
        image.put(B, {b(2), kRet, b(2), kRet, b(2), kRet, add_x(0, 0, 1), kRet});
        const Translated two = translate(image, B, options_with(2));
        CHECK(two.end == B + 20 && two.cycles == 3 && links_to(two.block) == B + 24);
        const Translated three = translate(image, B, options_with(3));
        CHECK(three.end == B + 32 && three.cycles == 5 && !links_to(three.block));
        CHECK(three.fetched.size() == 5);
    }
    {  // The instruction limit.
        Image image;
        image.put(B, {add_x(0, 0, 1), add_x(0, 0, 1), b(2), kNop, add_x(1, 0, 2), kRet});
        const Translated limited = translate(image, B, options_with(8, 0, 3));
        CHECK(limited.end == B + 12 && links_to(limited.block) == B + 16);
        CHECK(translate(image, B, options_with(8, 0, 4)).end == B + 24);
    }
    {  // Code that cannot be read at the target: the fault is the target's.
        Image image;
        image.put(B, {add_x(0, 0, 1), b(3), kNop, kNop, kNop});
        image.holes.insert(B + 16);
        const Translated t = translate(image, B, options_with(8));
        CHECK(t.end == B + 20);  // the range includes the address that faulted: mapping it invalidates the block
        bool found = false;
        for (const auto& inst : t.block)
            if (inst.GetOpcode() == IR::Opcode::A64ExceptionRaised) found = inst.GetArg(0).GetU64() == B + 16;
        CHECK(found);
    }
    {  // PC-relative instructions behind the jump use their own address.
        Image image;
        image.put(B, {b(4), kNop, kNop, kNop, adr(3, 0), kRet});
        const Translated t = translate(image, B, options_with(8));
        bool found = false;
        for (const auto& inst : t.block)
            if (inst.GetOpcode() == IR::Opcode::A64SetX && inst.GetArg(1).IsImmediate()) found = inst.GetArg(1).GetU64() == B + 16;
        CHECK(found);
    }
    {  // With side exits: if/else in one block, the else path a side exit.
        Image image;
        image.put(B, {cmp_x(0, 0), b_cond(0, 3), add_x(1, 1, 1), b(2), add_x(1, 1, 2), add_x(2, 1, 3), kRet});
        const Translated t = translate(image, B, options_with(1, 1));
        CHECK(t.end == B + 28 && t.cycles == 6 && count(t.block, IR::Opcode::A64ExitIf) == 1);
        CHECK(reads_of_x(t.block, A64::Reg::R1) == 1);
        // A side exit's target may lie in what a jump skipped; it is a link like any other.
        CHECK(t.fetched.count(B + 16) == 0);
    }
}

// ---- 2. Translated code --------------------------------------------------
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

struct Env final : A64::UserCallbacks {
    std::vector<uint32_t> code = std::vector<uint32_t>(kCodeWords, kSvc);
    std::array<uint8_t, kDataSize> data{};
    std::set<uint64_t> holes;
    A64::Jit* jit = nullptr;
    uint64_t ticks = 0;
    uint64_t blocks = 0;
    bool done = false;
    std::optional<uint64_t> exception_pc;

    uint32_t& word(uint64_t at) { return code[(at - kCode) / 4]; }

    std::optional<uint32_t> MemoryReadCode(uint64_t vaddr) override {
        if (vaddr < kCode || vaddr >= kCode + kCodeWords * 4 || holes.count(vaddr)) return std::nullopt;
        return word(vaddr);
    }
    template <typename T>
    T read(uint64_t vaddr) {
        T value{};
        if (vaddr >= kData && vaddr + sizeof(T) <= kData + kDataSize) std::memcpy(&value, &data[vaddr - kData], sizeof(T));
        return value;
    }
    template <typename T>
    void write(uint64_t vaddr, T value) {
        if (vaddr >= kData && vaddr + sizeof(T) <= kData + kDataSize) std::memcpy(&data[vaddr - kData], &value, sizeof(T));
    }
    uint8_t MemoryRead8(uint64_t a) override { return read<uint8_t>(a); }
    uint16_t MemoryRead16(uint64_t a) override { return read<uint16_t>(a); }
    uint32_t MemoryRead32(uint64_t a) override { return read<uint32_t>(a); }
    uint64_t MemoryRead64(uint64_t a) override { return read<uint64_t>(a); }
    A64::Vector MemoryRead128(uint64_t a) override { return {read<uint64_t>(a), read<uint64_t>(a + 8)}; }
    void MemoryWrite8(uint64_t a, uint8_t v) override { write(a, v); }
    void MemoryWrite16(uint64_t a, uint16_t v) override { write(a, v); }
    void MemoryWrite32(uint64_t a, uint32_t v) override { write(a, v); }
    void MemoryWrite64(uint64_t a, uint64_t v) override { write(a, v); }
    void MemoryWrite128(uint64_t a, A64::Vector v) override {
        write(a, v[0]);
        write(a + 8, v[1]);
    }
    void InterpreterFallback(uint64_t pc, size_t) override {
        std::printf("FAIL: interpreter fallback at %llx\n", static_cast<unsigned long long>(pc));
        std::exit(3);
    }
    void CallSVC(uint32_t) override {
        done = true;
        jit->HaltExecution();
    }
    void ExceptionRaised(uint64_t pc, A64::Exception) override {
        exception_pc = pc;
        done = true;
        jit->HaltExecution();
    }
    void BlockCompiled(uint64_t, uint32_t, uint64_t) override { ++blocks; }
    void AddTicks(uint64_t n) override { ticks += n; }
    uint64_t GetTicksRemaining() override { return 1u << 20; }
    uint64_t GetCNTPCT() override { return 0; }
};

struct Machine {
    Env env;
    std::optional<A64::Jit> jit;
    bool counting = false;

    explicit Machine(unsigned side_exits) {
        A64::UserConfig config;
        config.callbacks = &env;
        config.block_side_exits = side_exits;
        // Without cycle counting, as AXRB Direct runs it. JUMPS_CYCLES=1 turns
        // it on: the ticks of a run then have to equal its instructions, and
        // the dispatcher has to be generated with its cycle checks (its exits
        // were once out of a short jump's reach, and no Jit could be made).
        config.enable_cycle_counting = std::getenv("JUMPS_CYCLES") != nullptr;
        counting = config.enable_cycle_counting;
        jit.emplace(config);
        env.jit = &*jit;
    }

    void reset(uint64_t seed) {
        Rng rng{seed * 0x9E3779B97F4A7C15ull + 1};
        for (size_t i = 0; i < 31; ++i) jit->SetRegister(i, i < 8 ? rng.below(4) + (static_cast<uint64_t>(rng.below(3)) << 32) : rng.next());
        jit->SetRegister(28, kData);
        for (size_t i = 0; i < 32; ++i) jit->SetVector(i, {rng.next(), 0});
        jit->SetSP(kData + kDataSize);
        jit->SetPstate(0);
        jit->SetFpcr(0);
        for (size_t i = 0; i < kDataSize; ++i) env.data[i] = static_cast<uint8_t>(rng.next());
        env.ticks = 0;
        env.done = false;
        env.exception_pc.reset();
    }

    // Runs to the SVC (or an exception); with `step`, one instruction at a time.
    uint64_t run(uint64_t pc, bool step = false) {
        jit->SetPC(pc);
        env.done = false;
        uint64_t steps = 0;
        while (!env.done) {
            jit->ClearHalt();
            if (step) {
                jit->Step();
            } else {
                jit->Run();
            }
            if (++steps > 100000) {
                std::printf("FAIL: program at %llx does not end\n", static_cast<unsigned long long>(pc));
                std::exit(3);
            }
        }
        jit->ClearHalt();
        return steps;
    }

    uint64_t state_hash() const {
        uint64_t hash = 0xcbf29ce484222325ull;
        const auto mix = [&hash](uint64_t value) {
            for (int i = 0; i < 8; ++i) {
                hash ^= (value >> (i * 8)) & 0xFF;
                hash *= 0x100000001b3ull;
            }
        };
        for (size_t i = 0; i < 31; ++i) mix(jit->GetRegister(i));
        for (size_t i = 0; i < 32; ++i) {
            mix(jit->GetVector(i)[0]);
            mix(jit->GetVector(i)[1]);
        }
        mix(jit->GetSP());
        mix(jit->GetPC());
        mix(jit->GetPstate());
        for (size_t i = 0; i < kDataSize; i += 8) {
            uint64_t value;
            std::memcpy(&value, &env.data[i], 8);
            mix(value);
        }
        return hash;
    }
};

// A program of forward branches only; what a taken branch skips changes
// registers too, so that a wrong path shows. Ends in SVCs.
void generate(Env& env, uint64_t base, uint64_t seed, unsigned length) {
    Rng rng{seed * 0xD1B54A32D192ED03ull + 7};
    const auto reg = [&] { return rng.below(8); };
    for (unsigned i = 0; i < length; ++i) {
        const int ahead = 1 + static_cast<int>(rng.below(rng.below(4) == 0 ? 70 : 10));  // some beyond the span
        uint32_t word;
        switch (rng.below(16)) {
        case 0: case 1: case 2: word = b(ahead); break;
        case 3: word = b_cond(rng.below(14), ahead); break;
        case 4: word = cbz_x(reg(), ahead); break;
        case 5: word = cbnz_w(reg(), ahead); break;
        case 6: word = tbz(reg(), rng.below(3), ahead); break;
        case 7: word = cmp_x(reg(), rng.below(4)); break;
        case 8: word = add_x(reg(), reg(), rng.below(5)); break;
        case 9: word = add_w(reg(), reg(), rng.below(5)); break;
        case 10: word = sub_x(reg(), reg(), rng.below(3)); break;
        case 11: word = rng.below(2) ? add_r(reg(), reg(), reg()) : eor_r(reg(), reg(), reg()); break;
        case 12: word = ldr_x(reg(), 28, rng.below(32) * 8); break;
        case 13: word = str_x(reg(), 28, rng.below(32) * 8); break;
        case 14: word = rng.below(2) ? scvtf_d(rng.below(4), reg()) : fadd_d(rng.below(4), rng.below(4), rng.below(4)); break;
        default: word = rng.below(2) ? movz_x(reg(), rng.below(1000)) : adr(reg(), static_cast<int>(rng.below(64)) * 4 - 128); break;
        }
        env.word(base + i * 4) = word;
    }
    for (unsigned i = length; i < length + 80; ++i) env.word(base + i * 4) = kSvc;
}

int child(unsigned side_exits) {
    Machine m{side_exits};
    Env& env = m.env;

    // Random programs, some across a page boundary; each also single-stepped.
    constexpr unsigned kPrograms = 400;
    for (unsigned index = 0; index < kPrograms; ++index) {
        const unsigned length = 24 + index % 40;
        const uint64_t base = index % 4 == 0 ? kCode + 0x1000 - (index % 23) * 4 : kCode + 0x100;
        generate(env, base, index, length);
        m.jit->InvalidateCacheRange(kCode, kCodeWords * 4);
        m.reset(index);
        m.run(base);
        const uint64_t hash = m.state_hash();
        const uint64_t ticks = env.ticks;
        m.reset(index);
        const uint64_t steps = m.run(base, true);
        // A step is one instruction: the same state, and as many steps as the run had ticks.
        if (m.state_hash() != hash || (m.counting && (steps != ticks || env.ticks != ticks))) {
            std::printf("FAIL: program %u stepped differs (ticks %llu, steps %llu)\n", index, static_cast<unsigned long long>(ticks),
                        static_cast<unsigned long long>(steps));
            return 2;
        }
        std::printf("program %u %016llx ticks %llu\n", index, static_cast<unsigned long long>(hash), static_cast<unsigned long long>(ticks));
    }

    // Targeted invalidation. The cache is never cleared as a whole from here.
    m.jit->InvalidateCacheRange(kCode, kCodeWords * 4);
    const uint64_t P = kCode + 0x2000;
    const auto put = [&](uint64_t at, uint32_t word) {
        env.word(at) = word;
        m.jit->InvalidateCacheRange(at, 4);
    };
    const auto result = [&](const char* what, uint64_t entry, uint64_t x0, uint64_t expected) {
        m.jit->SetRegister(0, x0);
        m.run(entry);
        const uint64_t got = m.jit->GetRegister(0);
        std::printf("invalidate %s %llu\n", what, static_cast<unsigned long long>(got));
        if (got != expected) {
            std::printf("FAIL: %s gave %llu, not %llu\n", what, static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected));
            std::exit(2);
        }
    };
    env.word(P + 0) = movz_x(0, 1);
    env.word(P + 4) = b(2);
    env.word(P + 8) = movz_x(0, 99);
    env.word(P + 12) = add_x(0, 0, 2);
    env.word(P + 16) = kSvc;
    const uint64_t blocks_before = env.blocks;
    result("first", P, 0, 3);
    const uint64_t blocks_for_example = env.blocks - blocks_before;
    // An instruction behind the jump changes: the block that began before the
    // jump contains it and has to go.
    put(P + 12, add_x(0, 0, 5));
    result("behind-jump", P, 0, 6);
    // The instruction jumped over changes: nothing runs it.
    put(P + 8, movz_x(0, 77));
    result("jumped-over", P, 0, 6);
    // The B itself goes away: now the instruction behind it runs.
    put(P + 4, kNop);
    result("branch-removed", P, 0, 82);
    put(P + 4, b(2));
    result("branch-restored", P, 0, 6);
    // Entering at the target (its own block), then changing it: both blocks go.
    result("enter-at-target", P + 12, 10, 15);
    put(P + 12, add_x(0, 0, 7));
    result("target-changed-entry", P + 12, 10, 17);
    result("target-changed-head", P, 0, 8);
    // The first instruction changes; the rest of the block is as before.
    put(P + 0, movz_x(0, 40));
    result("head-changed", P, 0, 47);

    // A branch chain, each hop rewritten in turn.
    const uint64_t Q = kCode + 0x2100;
    const uint32_t chain[] = {movz_x(0, 1), b(2), kSvc, b(2), kSvc, b(2), kSvc, add_x(0, 0, 1), kSvc};
    for (size_t i = 0; i < std::size(chain); ++i) env.word(Q + i * 4) = chain[i];
    result("chain", Q, 0, 2);
    put(Q + 20, add_x(0, 0, 16));  // the last hop becomes an instruction; the SVC behind it ends the run
    result("chain-last-hop", Q, 0, 17);
    put(Q + 12, add_x(0, 0, 32));
    result("chain-middle-hop", Q, 0, 33);

    // The target cannot be read: the fault is reported at the target, and
    // mapping the code there invalidates the block that held the fault.
    const uint64_t F = kCode + 0x2200;
    env.word(F + 0) = movz_x(0, 5);
    env.word(F + 4) = b(3);
    env.word(F + 16) = add_x(0, 0, 4);
    env.word(F + 20) = kSvc;
    env.holes.insert(F + 16);
    m.jit->SetRegister(0, 0);
    m.run(F);
    std::printf("fault at +%llu x0 %llu\n", static_cast<unsigned long long>(env.exception_pc.value_or(0) - F),
                static_cast<unsigned long long>(m.jit->GetRegister(0)));
    if (env.exception_pc != F + 16 || m.jit->GetRegister(0) != 5) {
        std::printf("FAIL: fault at the jump target\n");
        return 2;
    }
    env.exception_pc.reset();
    env.holes.clear();
    m.jit->InvalidateCacheRange(F + 16, 4);
    result("fault-mapped", F, 0, 9);

    // Halting inside: a halt requested from a callback in the merged block
    // leaves at the next block boundary with the state intact; running on
    // completes the program. (The SVC here is in the middle of the path.)
    const uint64_t H = kCode + 0x2300;
    const uint32_t halting[] = {movz_x(0, 1), b(2), kSvc, add_x(0, 0, 1), kSvc, add_x(0, 0, 2), b(2), kSvc, add_x(0, 0, 4), kSvc};
    for (size_t i = 0; i < std::size(halting); ++i) env.word(H + i * 4) = halting[i];
    m.jit->SetRegister(0, 0);
    m.run(H);
    const uint64_t at_halt = m.jit->GetPC() - H;
    const uint64_t x0_at_halt = m.jit->GetRegister(0);
    m.run(m.jit->GetPC());
    std::printf("halt at +%llu x0 %llu then +%llu x0 %llu\n", static_cast<unsigned long long>(at_halt), static_cast<unsigned long long>(x0_at_halt),
                static_cast<unsigned long long>(m.jit->GetPC() - H), static_cast<unsigned long long>(m.jit->GetRegister(0)));
    if (at_halt != 20 || x0_at_halt != 2 || m.jit->GetPC() != H + 40 || m.jit->GetRegister(0) != 8) {
        std::printf("FAIL: halt inside a merged block\n");
        return 2;
    }

    std::printf("BLOCKS %llu\n", static_cast<unsigned long long>(blocks_for_example));
    return 0;
}

int show_asm() {
    Machine m{0};
    const uint64_t P = kCode;
    const uint32_t program[] = {add_x(0, 0, 1), b(2), add_x(0, 0, 0x100), add_x(1, 0, 2), str_x(0, 28, 0), kSvc};
    for (size_t i = 0; i < std::size(program); ++i) m.env.word(P + i * 4) = program[i];
    m.reset(1);
    m.run(P);
    const std::vector<std::string> lines = m.jit->Disassemble();
    // The blocks are at the end of the listing, behind the JIT's own routines.
    const size_t first = lines.size() > 90 ? lines.size() - 90 : 0;
    for (size_t i = first; i < lines.size(); ++i) std::puts(lines[i].c_str());
    std::printf("blocks compiled: %llu\n", static_cast<unsigned long long>(m.env.blocks));
    return 0;
}

// The child's output with AXRB_DIRECT_BLOCK_JUMPS set to `jumps` ("" unsets it).
std::vector<std::string> run_child(const char* self, unsigned side_exits, const char* jumps) {
    _putenv_s("AXRB_DIRECT_BLOCK_JUMPS", jumps);
    const std::string command = "\"\"" + std::string(self) + "\" child " + std::to_string(side_exits) + "\"";
    std::vector<std::string> lines;
    FILE* pipe = _popen(command.c_str(), "r");
    if (!pipe) return lines;
    char buffer[512];
    while (std::fgets(buffer, sizeof(buffer), pipe)) lines.emplace_back(buffer);
    const int status = _pclose(pipe);
    if (status != 0) lines.push_back("child exited with " + std::to_string(status) + "\n");
    _putenv_s("AXRB_DIRECT_BLOCK_JUMPS", "");
    return lines;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "child") == 0) return child(static_cast<unsigned>(std::atoi(argv[2])));
    if (argc >= 2 && std::strcmp(argv[1], "asm") == 0) return show_asm();

    _putenv_s("AXRB_DIRECT_BLOCK_JUMPS", "");  // the translator tests give the count themselves
    translator_tests();
    if (g_failures) return 1;
    std::puts("translator: ok");

    const std::vector<std::string> reference = run_child(argv[0], 0, "");
    if (reference.size() < 400 || reference.back() != "BLOCKS 2\n") {
        std::printf("FAIL: the reference run (%zu lines, last: %s)\n", reference.size(), reference.empty() ? "" : reference.back().c_str());
        for (const auto& line : reference)
            if (line.rfind("FAIL", 0) == 0 || line.rfind("child", 0) == 0) std::fputs(line.c_str(), stdout);
        return 1;
    }
    struct Variant {
        unsigned side_exits;
        const char* jumps;
        const char* blocks;  // of the example: one when its B is followed
    };
    const Variant variants[] = {{0, "0", "BLOCKS 2\n"}, {0, "1", "BLOCKS 1\n"}, {0, "4", "BLOCKS 1\n"}, {0, "64", "BLOCKS 1\n"},
                                {4, "", "BLOCKS 2\n"},  {4, "2", "BLOCKS 1\n"}, {8, "8", "BLOCKS 1\n"}};
    for (const Variant& variant : variants) {
        const std::vector<std::string> lines = run_child(argv[0], variant.side_exits, variant.jumps);
        bool same = lines.size() == reference.size() && !lines.empty() && lines.back() == variant.blocks;
        for (size_t i = 0; same && i + 1 < lines.size(); ++i) {
            if (lines[i] != reference[i]) {
                std::printf("exits=%u jumps=%s differs:\n  %s  %s", variant.side_exits, variant.jumps, reference[i].c_str(), lines[i].c_str());
                same = false;
            }
        }
        if (!same) {
            std::printf("FAIL: exits=%u jumps='%s' (%zu lines, last: %s)\n", variant.side_exits, variant.jumps, lines.size(),
                        lines.empty() ? "" : lines.back().c_str());
            for (const auto& line : lines)
                if (line.rfind("FAIL", 0) == 0 || line.rfind("child", 0) == 0) std::fputs(line.c_str(), stdout);
            return 1;
        }
        std::printf("exits=%u jumps=%-2s: %zu results identical, %s", variant.side_exits, variant.jumps[0] ? variant.jumps : "-", lines.size() - 1,
                    lines.back().c_str());
    }
    std::puts("JIT_BLOCK_JUMPS_PASS");
    return 0;
}
