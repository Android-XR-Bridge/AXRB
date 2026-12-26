// SQDMLAL, SQDMLSL, SQRSHL and UQRSHL, and the scalar SQDMULL, SQRSHRN, SQRSHRUN
// and UQRSHRN (UserConfig::all_saturating_instructions), every form of them,
// against a model written from the Arm Architecture Reference Manual: the whole
// register and FPSR.
//
// Three programs:
// - with Dynarmic alone: axrb-jit-saturating-test (jit-saturating). It also
//   checks that without the option every form still goes to the interpreter.
// - JIT_SATURATING_NATIVE, an arm64 library that the HLE runtime runs, as a game
//   would (saturating-instructions).
// - the same for arm64 Linux, a program: the model against a processor.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#ifdef JIT_SATURATING_NATIVE
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#else
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>
#endif

namespace {

using Bytes = std::array<uint64_t, 2>;

struct Input {
    Bytes n, m, d;
};

struct Output {
    Bytes d;
    uint64_t fpsr;
    bool operator==(const Output&) const = default;
};

constexpr uint32_t kQC = 1u << 27;

uint64_t mask_of(unsigned bits) { return bits == 64 ? ~uint64_t(0) : (uint64_t(1) << bits) - 1; }
int64_t extend(uint64_t x, unsigned bits) { return static_cast<int64_t>(x << (64 - bits)) >> (64 - bits); }

uint64_t lane_of(const Bytes& v, unsigned bits, unsigned i) { return (v[i * bits / 64] >> (i * bits % 64)) & mask_of(bits); }
void set_lane(Bytes& v, unsigned bits, unsigned i, uint64_t value) {
    uint64_t& word = v[i * bits / 64];
    const unsigned at = i * bits % 64;
    word = (word & ~(mask_of(bits) << at)) | ((value & mask_of(bits)) << at);
}

// --- the forms --------------------------------------------------------------------

enum class Op { Multiply, MultiplyAdd, MultiplySubtract, ShiftLeft, ShiftRightNarrow };

struct Form {
    std::string name;
    uint32_t word;  // Rn = 0, Rm = 1, Rd = 2
    Op op;
    unsigned bits;  // of an element of Vm, or of the result of a narrowing
    unsigned lanes;
    unsigned first = 0;  // element of Vn: the second half
    int element = -1;    // of Vm, by element
    unsigned shift = 0;
    bool is_signed = true, to_signed = true;
};

const char* letter(unsigned bits) { return bits == 8 ? "b" : bits == 16 ? "h" : bits == 32 ? "s" : "d"; }

std::vector<Form> make_forms() {
    std::vector<Form> forms;
    struct Multiply {
        const char* name;
        Op op;
        uint32_t vector, scalar, element, scalar_element;
    };
    static const Multiply kMultiplies[] = {{"sqdmull", Op::Multiply, 0, 0x5e20d000, 0, 0},
                                           {"sqdmlal", Op::MultiplyAdd, 0x0e209000, 0x5e209000, 0x0f003000, 0x5f003000},
                                           {"sqdmlsl", Op::MultiplySubtract, 0x0e20b000, 0x5e20b000, 0x0f007000, 0x5f007000}};
    constexpr uint32_t kRegisters = 1 << 16 | 2;
    for (const Multiply& m : kMultiplies)
        for (const unsigned bits : {16u, 32u}) {
            const uint32_t size = (bits == 16 ? 1u : 2u) << 22 | kRegisters;
            const std::string of = std::string(" ") + letter(bits);
            const unsigned lanes = 64 / bits;
            forms.push_back({m.name + of, m.scalar | size, m.op, bits, 1});
            if (!m.vector) continue;
            forms.push_back({m.name + of + " vector", m.vector | size, m.op, bits, lanes});
            forms.push_back({m.name + of + " second half", m.vector | size | 1u << 30, m.op, bits, lanes, lanes});
            for (int i = 0; i < static_cast<int>(128 / bits); ++i) {
                const uint32_t index = bits == 16 ? (i >> 2 & 1) << 11 | (i >> 1 & 1) << 21 | (i & 1) << 20 : (i >> 1 & 1) << 11 | (i & 1) << 21;
                const std::string by = of + "[" + std::to_string(i) + "]";
                forms.push_back({m.name + by, m.scalar_element | size | index, m.op, bits, 1, 0, i});
                forms.push_back({m.name + by + " vector", m.element | size | index, m.op, bits, lanes, 0, i});
                forms.push_back({m.name + by + " second half", m.element | size | index | 1u << 30, m.op, bits, lanes, lanes, i});
            }
        }
    for (const bool is_signed : {true, false})
        for (const unsigned size : {0u, 1u, 2u, 3u}) {
            const unsigned bits = 8 << size;
            const uint32_t word = (is_signed ? 0 : 1u << 29) | size << 22 | kRegisters;
            const std::string name = std::string(is_signed ? "sqrshl " : "uqrshl ") + letter(bits);
            forms.push_back({name, 0x5e205c00 | word, Op::ShiftLeft, bits, 1, 0, -1, 0, is_signed});
            if (bits != 64) forms.push_back({name + " 64 bits", 0x0e205c00 | word, Op::ShiftLeft, bits, 64 / bits, 0, -1, 0, is_signed});
            forms.push_back({name + " 128 bits", 0x4e205c00 | word, Op::ShiftLeft, bits, 128 / bits, 0, -1, 0, is_signed});
        }
    for (const unsigned bits : {8u, 16u, 32u})
        for (unsigned shift = 1; shift <= bits; ++shift) {
            const uint32_t immediate = (2 * bits - shift) << 16 | 2;
            const std::string by = std::string(" ") + letter(bits) + " #" + std::to_string(shift);
            forms.push_back({"sqrshrn" + by, 0x5f009c00 | immediate, Op::ShiftRightNarrow, bits, 1, 0, -1, shift, true, true});
            forms.push_back({"sqrshrun" + by, 0x7f008c00 | immediate, Op::ShiftRightNarrow, bits, 1, 0, -1, shift, true, false});
            forms.push_back({"uqrshrn" + by, 0x7f009c00 | immediate, Op::ShiftRightNarrow, bits, 1, 0, -1, shift, false, false});
        }
    return forms;
}

// The sizes that do not exist: a processor raises an undefined instruction.
std::vector<Form> make_undefined() {
    std::vector<Form> forms;
    const auto add = [&](const char* name, uint32_t word) { forms.push_back({name, word | 1 << 16 | 2, Op::Multiply, 8, 1}); };
    for (const uint32_t size : {0u, 3u})
        for (const uint32_t subtract : {0u, 1u}) {
            for (const uint32_t half : {0u, 1u}) {
                add("sqdmlal, sqdmlsl", 0x0e209000 | size << 22 | subtract << 13 | half << 30);
                add("sqdmlal, sqdmlsl by element", 0x0f003000 | size << 22 | subtract << 14 | half << 30);
            }
            add("sqdmlal, sqdmlsl scalar", 0x5e209000 | size << 22 | subtract << 13);
            add("sqdmlal, sqdmlsl scalar by element", 0x5f003000 | size << 22 | subtract << 14);
            add("sqdmull scalar", 0x5e20d000 | size << 22);
        }
    add("sqrshl 1d", 0x0ee05c00);
    add("uqrshl 1d", 0x2ee05c00);
    for (const uint32_t immediate : {0x01u, 0x07u, 0x40u, 0x7fu})  // immh = 0000 and 1xxx
        for (const uint32_t word : {0x5f009c00u, 0x7f008c00u, 0x7f009c00u})
            forms.push_back({"narrowing of immh " + std::to_string(immediate >> 3), word | immediate << 16 | 2, Op::ShiftRightNarrow, 8, 1});
    return forms;
}

// --- the model --------------------------------------------------------------------

// SignedSatQ and UnsignedSatQ, to 32 bits at most
uint64_t saturate(int64_t x, unsigned bits, bool is_signed, uint32_t& fpsr) {
    const int64_t largest = static_cast<int64_t>(is_signed ? mask_of(bits) >> 1 : mask_of(bits));
    const int64_t smallest = is_signed ? -largest - 1 : 0;
    if (x >= smallest && x <= largest) return static_cast<uint64_t>(x) & mask_of(bits);
    fpsr |= kQC;
    return static_cast<uint64_t>(x < smallest ? smallest : largest) & mask_of(bits);
}

uint64_t doubling_multiply(int64_t a, int64_t b, unsigned bits, uint32_t& fpsr) {
    const int64_t product = a * b;  // at most 2^62
    if (product == int64_t(1) << (2 * bits - 2)) {
        fpsr |= kQC;
        return mask_of(2 * bits) >> 1;
    }
    return static_cast<uint64_t>(product * 2);
}

uint64_t accumulate(uint64_t old, uint64_t product, bool subtract, unsigned bits, uint32_t& fpsr) {
    const int64_t a = extend(old, bits), b = extend(product, bits);
    if (bits < 64) return saturate(subtract ? a - b : a + b, bits, true, fpsr);
    const uint64_t sum = subtract ? old - product : old + product;
    const bool overflow = (a < 0) == (subtract ? b >= 0 : b < 0) && (static_cast<int64_t>(sum) < 0) != (a < 0);
    if (!overflow) return sum;
    fpsr |= kQC;
    return a < 0 ? uint64_t(1) << 63 : ~uint64_t(0) >> 1;
}

uint64_t shift_left(uint64_t x, int shift, unsigned bits, bool is_signed, uint32_t& fpsr) {
    if (shift < 0) {  // to the right, rounding
        const unsigned right = static_cast<unsigned>(-shift);
        if (right > bits) return 0;
        if (right == bits) return is_signed ? 0 : x >> (bits - 1);
        const uint64_t shifted = is_signed ? static_cast<uint64_t>(extend(x, bits) >> right) : x >> right;
        return (shifted + (x >> (right - 1) & 1)) & mask_of(bits);
    }
    if (x == 0) return 0;
    const uint64_t shifted = shift < static_cast<int>(bits) ? (x << shift) & mask_of(bits) : 0;
    const bool fits = shift < static_cast<int>(bits) && (is_signed ? extend(shifted, bits) >> shift == extend(x, bits) : shifted >> shift == x);
    if (fits) return shifted;
    fpsr |= kQC;
    if (!is_signed) return mask_of(bits);
    return x >> (bits - 1) ? uint64_t(1) << (bits - 1) : mask_of(bits) >> 1;
}

uint64_t shift_right_narrow(uint64_t x, const Form& form, uint32_t& fpsr) {
    const uint64_t round = x >> (form.shift - 1) & 1;
    if (form.is_signed) return saturate((extend(x, 2 * form.bits) >> form.shift) + static_cast<int64_t>(round), form.bits, form.to_signed, fpsr);
    const uint64_t shifted = (x >> form.shift) + round;
    if (shifted <= mask_of(form.bits)) return shifted;
    fpsr |= kQC;
    return mask_of(form.bits);
}

Output model(const Form& form, const Input& in) {
    Output out{};
    uint32_t fpsr = 0;
    for (unsigned i = 0; i < form.lanes; ++i) {
        if (form.op == Op::ShiftLeft) {
            const int shift = static_cast<int>(extend(lane_of(in.m, form.bits, i), 8));
            set_lane(out.d, form.bits, i, shift_left(lane_of(in.n, form.bits, i), shift, form.bits, form.is_signed, fpsr));
            continue;
        }
        if (form.op == Op::ShiftRightNarrow) {
            set_lane(out.d, form.bits, i, shift_right_narrow(lane_of(in.n, 2 * form.bits, i), form, fpsr));
            continue;
        }
        const int64_t a = extend(lane_of(in.n, form.bits, form.first + i), form.bits);
        const int64_t b = extend(lane_of(in.m, form.bits, form.element >= 0 ? static_cast<unsigned>(form.element) : form.first + i), form.bits);
        uint64_t x = doubling_multiply(a, b, form.bits, fpsr);
        if (form.op != Op::Multiply) x = accumulate(lane_of(in.d, 2 * form.bits, i), x, form.op == Op::MultiplySubtract, 2 * form.bits, fpsr);
        set_lane(out.d, 2 * form.bits, i, x);
    }
    out.fpsr = fpsr;
    return out;
}

// --- running the instruction --------------------------------------------------------

// x0 inputs, x1 outputs, x2 their number.
std::vector<uint32_t> program(const Form& form) {
    return {0xd51b443f,             // loop: msr fpsr, xzr
            0xacc10400,             // ldp q0, q1, [x0], #32
            0x3cc10402,             // ldr q2, [x0], #16
            form.word,
            0x3c810422,             // str q2, [x1], #16
            0xd53b4423,             // mrs x3, fpsr
            0xf8008423,             // str x3, [x1], #8
            0xf1000442,             // subs x2, x2, #1
            0x54ffff01};            // b.ne loop
}

#ifdef JIT_SATURATING_NATIVE

sigjmp_buf refused;
void on_sigill(int) { siglongjmp(refused, 1); }

class Machine {
public:
    Machine() {
        code_ = static_cast<uint32_t*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (code_ == MAP_FAILED) {
            std::printf("JIT_SATURATING_FAIL: no memory for code\n");
            std::exit(1);
        }
        signal(SIGILL, on_sigill);
    }
    // False: the instruction is undefined.
    bool run(const Form& form, const std::vector<Input>& in, std::vector<Output>& out) {
        std::vector<uint32_t> words = program(form);
        words.push_back(0xd65f03c0);  // ret
        std::memcpy(code_, words.data(), words.size() * 4);
        __builtin___clear_cache(reinterpret_cast<char*>(code_), reinterpret_cast<char*>(code_ + words.size()));
        if (sigsetjmp(refused, 1)) return false;
        reinterpret_cast<void (*)(const void*, void*, uint64_t)>(code_)(in.data(), out.data(), in.size());
        return true;
    }

private:
    uint32_t* code_;
};

#else

class Machine final : Dynarmic::A64::UserCallbacks {
public:
    explicit Machine(bool all_instructions) : monitor_(1), jit_(config(all_instructions)) {}

    bool run(const Form& form, const std::vector<Input>& in, std::vector<Output>& out) {
        code_ = program(form);
        code_.push_back(0xd4000001);  // svc #0
        jit_.ClearCache();
        jit_.SetRegister(0, reinterpret_cast<uint64_t>(in.data()));
        jit_.SetRegister(1, reinterpret_cast<uint64_t>(out.data()));
        jit_.SetRegister(2, in.size());
        jit_.SetPC(kCode);
        refused_ = false;
        jit_.Run();
        return !refused_;
    }

private:
    static constexpr uint64_t kCode = 0x10000;

    Dynarmic::A64::UserConfig config(bool all_instructions) {
        Dynarmic::A64::UserConfig config;
        config.callbacks = this;
        config.global_monitor = &monitor_;
        config.fastmem_pointer = 0;
        config.fastmem_address_space_bits = 64;
        config.silently_mirror_fastmem = false;
        config.enable_cycle_counting = false;
        config.define_unpredictable_behaviour = true;
        config.all_saturating_instructions = all_instructions;
        return config;
    }

    [[noreturn]] static void unexpected(const char* what, uint64_t at) {
        std::printf("JIT_SATURATING_FAIL: %s at %llx\n", what, static_cast<unsigned long long>(at));
        std::fflush(stdout);
        std::_Exit(1);
    }
    void refuse() {
        refused_ = true;
        jit_.HaltExecution();
    }

    std::optional<std::uint32_t> MemoryReadCode(uint64_t vaddr) override {
        const uint64_t i = (vaddr - kCode) / 4;
        return vaddr >= kCode && i < code_.size() ? std::optional<std::uint32_t>(code_[i]) : std::nullopt;
    }
    uint8_t MemoryRead8(uint64_t at) override { unexpected("read", at); }
    uint16_t MemoryRead16(uint64_t at) override { unexpected("read", at); }
    uint32_t MemoryRead32(uint64_t at) override { unexpected("read", at); }
    uint64_t MemoryRead64(uint64_t at) override { unexpected("read", at); }
    Dynarmic::A64::Vector MemoryRead128(uint64_t at) override { unexpected("read", at); }
    void MemoryWrite8(uint64_t at, uint8_t) override { unexpected("write", at); }
    void MemoryWrite16(uint64_t at, uint16_t) override { unexpected("write", at); }
    void MemoryWrite32(uint64_t at, uint32_t) override { unexpected("write", at); }
    void MemoryWrite64(uint64_t at, uint64_t) override { unexpected("write", at); }
    void MemoryWrite128(uint64_t at, Dynarmic::A64::Vector) override { unexpected("write", at); }
    void InterpreterFallback(uint64_t, size_t) override { refuse(); }
    void ExceptionRaised(uint64_t, Dynarmic::A64::Exception) override { refuse(); }
    void CallSVC(std::uint32_t) override { jit_.HaltExecution(); }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
    uint64_t GetCNTPCT() override { return 0; }

    std::vector<uint32_t> code_;
    bool refused_ = false;
    Dynarmic::ExclusiveMonitor monitor_;
    Dynarmic::A64::Jit jit_;
};

#endif

// --- inputs -------------------------------------------------------------------------

struct Rng {
    uint64_t s;
    uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    uint32_t below(uint32_t n) { return static_cast<uint32_t>((next() >> 20) % n); }
};

// The numbers beside the limits, powers of two and their neighbours, or any.
uint64_t number(Rng& rng, unsigned bits) {
    const uint64_t top = uint64_t(1) << (bits - 1);
    const uint64_t near_ = rng.below(5) - uint64_t(2);
    switch (rng.below(6)) {
        case 0: return (top + near_) & mask_of(bits);
        case 1: return near_ & mask_of(bits);
        case 2: return ((uint64_t(1) << rng.below(bits)) + near_) & mask_of(bits);
        case 3: return (0 - (uint64_t(1) << rng.below(bits)) + near_) & mask_of(bits);
        case 4: return (rng.next() & mask_of(bits)) >> rng.below(bits);
        default: return rng.next() & mask_of(bits);
    }
}

std::vector<Input> make_inputs(const Form& form, size_t count) {
    Rng rng{0x9e3779b97f4a7c15ull ^ uint64_t(form.word) << 13};
    std::vector<Input> all;
    const unsigned wide = form.op == Op::ShiftLeft ? form.bits : 2 * form.bits;
    for (size_t i = 0; i < count; ++i) {
        Input in{};
        const unsigned n_bits = form.op == Op::ShiftRightNarrow ? wide : form.bits;
        for (unsigned l = 0; l < 128 / n_bits; ++l) {
            uint64_t x = number(rng, n_bits);
            // Around the largest and the smallest that fit in half the size.
            if (form.op == Op::ShiftRightNarrow && rng.below(2))
                x = ((rng.below(2) ? 0 - (uint64_t(1) << (form.bits - 1)) : (uint64_t(1) << (form.bits - rng.below(2)))) << form.shift) +
                    (uint64_t(rng.below(5)) - 2) * (uint64_t(1) << (form.shift - 1)) + rng.below(3) - 1;
            set_lane(in.n, n_bits, l, x);
        }
        for (unsigned l = 0; l < 128 / form.bits; ++l) {
            uint64_t x = number(rng, form.bits);
            if (form.op == Op::ShiftLeft) {  // only the lowest byte counts
                const int shift = rng.below(4) ? static_cast<int>(rng.below(2 * form.bits + 5)) - static_cast<int>(form.bits) - 2 : static_cast<int>(rng.below(256));
                x = (x & ~uint64_t(0xff)) | (static_cast<uint64_t>(shift) & 0xff);
            }
            set_lane(in.m, form.bits, l, x);
        }
        for (unsigned l = 0; l < 128 / wide; ++l) set_lane(in.d, wide, l, number(rng, wide));
        // The largest product, and both saturations one after the other.
        if (form.op <= Op::MultiplySubtract && rng.below(4) == 0)
            for (unsigned l = 0; l < 128 / form.bits; ++l)
                if (rng.below(2)) {
                    set_lane(in.n, form.bits, l, uint64_t(1) << (form.bits - 1));
                    set_lane(in.m, form.bits, l, uint64_t(1) << (form.bits - 1));
                }
        all.push_back(in);
    }
    if (form.bits == 8 && form.op == Op::ShiftLeft)  // every number with every shift
        for (unsigned both = 0; both < 65536; both += form.lanes) {
            Input in{};
            for (unsigned l = 0; l < form.lanes; ++l) {
                set_lane(in.n, 8, l, (both + l) >> 8);
                set_lane(in.m, 8, l, both + l);
            }
            all.push_back(in);
        }
    return all;
}

int run_test() {
    unsigned failures = 0;
    uint64_t vectors = 0, saturated = 0;
#ifdef JIT_SATURATING_NATIVE
    Machine machine;
#else
    Machine machine(true), without(false);
#endif
    const std::vector<Form> forms = make_forms();
    for (const Form& form : forms) {
        const std::vector<Input> in = make_inputs(form, 4000);
        std::vector<Output> out(in.size());
        if (!machine.run(form, in, out)) {
            std::printf("JIT_SATURATING_FAIL: %s (%08x) is undefined\n", form.name.c_str(), form.word);
            ++failures;
            continue;
        }
        uint64_t different = 0;
        for (size_t i = 0; i < in.size(); ++i) {
            const Output expected = model(form, in[i]);
            saturated += expected.fpsr != 0;
            if (out[i] == expected || different++) continue;
            const auto line = [](const char* name, const Bytes& v) {
                std::printf("  %s %016llx %016llx\n", name, static_cast<unsigned long long>(v[1]), static_cast<unsigned long long>(v[0]));
            };
            std::printf("JIT_SATURATING_FAIL: %s (%08x)\n", form.name.c_str(), form.word);
            line("n", in[i].n), line("m", in[i].m), line("d", in[i].d), line("is      ", out[i].d), line("expected", expected.d);
            std::printf("  fpsr %08llx, expected %08llx\n", static_cast<unsigned long long>(out[i].fpsr), static_cast<unsigned long long>(expected.fpsr));
        }
        vectors += in.size();
        if (different) std::printf("  %llu differ\n", static_cast<unsigned long long>(different)), ++failures;
#ifndef JIT_SATURATING_NATIVE
        if (without.run(form, in, out)) {
            std::printf("JIT_SATURATING_FAIL: %s is translated without the option\n", form.name.c_str());
            ++failures;
        }
#endif
    }
    for (const Form& form : make_undefined()) {
        const std::vector<Input> in(1);
        std::vector<Output> out(1);
        if (!machine.run(form, in, out)) continue;
        std::printf("JIT_SATURATING_FAIL: %s (%08x) is not undefined\n", form.name.c_str(), form.word);
        ++failures;
    }
    std::printf("%s: %zu instructions, %llu vectors, %llu of them saturate, %u failures\n", failures ? "JIT_SATURATING_FAIL" : "JIT_SATURATING_PASS",
                forms.size(), static_cast<unsigned long long>(vectors), static_cast<unsigned long long>(saturated), failures);
    std::fflush(stdout);
    return failures ? 1 : 0;
}

}  // namespace

#ifdef JIT_SATURATING_NATIVE
extern "C" __attribute__((visibility("default"))) int axrb_saturating_instructions_test() { return run_test(); }
#endif

int main() { return run_test(); }
