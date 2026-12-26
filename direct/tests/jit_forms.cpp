// The instructions of UserConfig::inline_slow_forms (AXRB_DIRECT_INLINE_FORMS):
// FRINTA, FCVTAS, FCVTAU, FRECPE, FRSQRTE, UQXTN, UQSHRN, UQRSHRN, UMAXV, UMINV,
// SMAXV and SMINV, every element size, vector and scalar, with the option and
// without it, against a model of them written from the Arm Architecture
// Reference Manual: the result and FPSR of every vector, in every mode FPCR
// has. The inputs are all pairs of special values and random ones.
//
//   axrb-jit-forms-test                  the test, some seconds
//   axrb-jit-forms-test all [NAME] [MODES]
//                                        all 2^32 inputs of the forms of 32-bit
//                                        numbers whose names begin with NAME, in
//                                        the given modes (a hexadecimal number
//                                        with one bit per mode; default 0x8001)
//   axrb-jit-forms-test time             nanoseconds per vector
//
// On arm64 Linux, built with JIT_FORMS_NATIVE (no Dynarmic): the model against
// the processor's own instructions.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#ifdef JIT_FORMS_NATIVE
#include <sys/mman.h>
#else
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>
#endif

namespace {

using Bytes = std::array<uint64_t, 2>;

constexpr uint32_t kIOC = 1, kDZC = 2, kOFC = 4, kUFC = 8, kIXC = 16, kIDC = 128, kQC = 1u << 27;

// What an instruction leaves in the low lanes of a register it only writes half of.
constexpr Bytes kOldValue = {0x0123456789abcdefull, 0xfedcba9876543210ull};

struct Mode {
    unsigned index;  // RMode, FZ and DN: bits 0-1, 2 and 3
    unsigned rounding() const { return index & 3; }
    bool flush() const { return (index & 4) != 0; }
    bool default_nan() const { return (index & 8) != 0; }
    uint32_t fpcr() const { return (rounding() << 22) | (flush() ? 1u << 24 : 0) | (default_nan() ? 1u << 25 : 0); }
};

// --- the model --------------------------------------------------------------------

template <typename T>
struct Format;
template <>
struct Format<uint32_t> {
    static constexpr int kFraction = 23, kBias = 127, kMaxExponent = 255;
};
template <>
struct Format<uint64_t> {
    static constexpr int kFraction = 52, kBias = 1023, kMaxExponent = 2047;
};

template <typename T>
struct Number {
    static constexpr int F = Format<T>::kFraction;
    static constexpr T kSign = T(1) << (sizeof(T) * 8 - 1);
    static constexpr T kInfinity = T(Format<T>::kMaxExponent) << F;
    static constexpr T kQuiet = T(1) << (F - 1);
    static constexpr T kDefaultNaN = kInfinity | kQuiet;

    T bits;
    bool negative() const { return (bits & kSign) != 0; }
    int exponent() const { return static_cast<int>((bits & ~kSign) >> F); }
    T fraction() const { return bits & ((T(1) << F) - 1); }
    bool nan() const { return (bits & ~kSign) > kInfinity; }
    bool infinite() const { return (bits & ~kSign) == kInfinity; }
    bool zero() const { return (bits & ~kSign) == 0; }
};

// FPUnpack: with FPCR.FZ, a denormal number is zero.
template <typename T>
Number<T> unpack(T bits, Mode mode, uint32_t& fpsr) {
    Number<T> n{bits};
    if (mode.flush() && n.exponent() == 0 && n.fraction() != 0) {
        fpsr |= kIDC;
        n.bits &= n.kSign;
    }
    return n;
}

template <typename T>
T process_nan(Number<T> n, Mode mode, uint32_t& fpsr) {
    if (!(n.bits & n.kQuiet)) fpsr |= kIOC;
    return mode.default_nan() ? n.kDefaultNaN : n.bits | n.kQuiet;
}

// The magnitude to the nearest integer, ties away from zero (what truncating
// after adding a half gives), for numbers below 2^64.
template <typename T>
uint64_t rounded_magnitude(Number<T> n, bool& inexact) {
    const int e = n.exponent() - Format<T>::kBias;
    if (n.zero()) return inexact = false, 0;
    if (e < 0) return inexact = true, e == -1 ? 1 : 0;
    const uint64_t whole = (uint64_t(1) << n.F) | n.fraction();
    if (e >= n.F) return inexact = false, whole << (e - n.F);
    const int shift = n.F - e;
    inexact = (whole & ((uint64_t(1) << shift) - 1)) != 0;
    return (whole >> shift) + ((whole >> (shift - 1)) & 1);
}

// FPRoundInt(FPRounding_TIEAWAY, exact = FALSE)
template <typename T>
T frinta(T bits, Mode mode, uint32_t& fpsr) {
    const Number<T> n = unpack(bits, mode, fpsr);
    if (n.nan()) return process_nan(n, mode, fpsr);
    if (n.zero() || n.exponent() - Format<T>::kBias >= n.F) return n.bits;
    bool inexact = false;
    const uint64_t magnitude = rounded_magnitude(n, inexact);
    const T sign = n.bits & n.kSign;
    if (magnitude == 0) return sign;
    int top = 63;
    while (!(magnitude >> top)) --top;
    const uint64_t fraction = (magnitude << (n.F - top)) & ((uint64_t(1) << n.F) - 1);
    return static_cast<T>(sign | (T(top + Format<T>::kBias) << n.F) | static_cast<T>(fraction));
}

// FPToFixed(fbits = 0, FPRounding_TIEAWAY)
template <typename T>
uint64_t to_fixed(T bits, unsigned width, bool is_unsigned, Mode mode, uint32_t& fpsr) {
    const Number<T> n = unpack(bits, mode, fpsr);
    if (n.nan()) {
        fpsr |= kIOC;
        return 0;
    }
    const uint64_t mask = width == 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1;
    const uint64_t largest = is_unsigned ? mask : mask >> 1;
    const uint64_t most_negative = is_unsigned ? 0 : (mask >> 1) + 1;  // its magnitude
    bool inexact = false;
    const bool huge = n.exponent() - Format<T>::kBias >= 64;
    const uint64_t magnitude = huge ? 0 : rounded_magnitude(n, inexact);
    if (huge || magnitude > (n.negative() ? most_negative : largest)) {
        fpsr |= kIOC;
        return n.negative() ? most_negative : largest;
    }
    if (inexact) fpsr |= kIXC;
    return (n.negative() ? 0 - magnitude : magnitude) & mask;
}

// FPRecipEstimate
template <typename T>
T frecpe(T bits, Mode mode, uint32_t& fpsr) {
    constexpr int F = Number<T>::F;
    const Number<T> n = unpack(bits, mode, fpsr);
    const T sign = n.bits & n.kSign;
    if (n.nan()) return process_nan(n, mode, fpsr);
    if (n.infinite()) return sign;
    if (n.zero()) {
        fpsr |= kDZC;
        return sign | n.kInfinity;
    }
    if (n.exponent() == 0 && (n.fraction() >> (F - 2)) == 0) {  // below 2^-128 (2^-1024)
        fpsr |= kOFC | kIXC;
        const bool to_infinity = mode.rounding() == 0 || mode.rounding() == (sign ? 2u : 1u);
        return sign | (to_infinity ? n.kInfinity : n.kInfinity - 1);
    }
    if (mode.flush() && n.exponent() >= Format<T>::kMaxExponent - 2) {  // from 2^126 (2^1022)
        fpsr |= kUFC;
        return sign;
    }
    uint64_t fraction = uint64_t(n.fraction()) << (52 - F);
    int exponent = n.exponent();
    if (exponent == 0) {
        if ((fraction >> 51) == 0) {
            exponent = -1;
            fraction = (fraction << 2) & 0xfffffffffffffull;
        } else {
            fraction = (fraction << 1) & 0xfffffffffffffull;
        }
    }
    const uint32_t scaled = 256 | static_cast<uint32_t>(fraction >> 44);
    const uint32_t estimate = ((1u << 19) / (scaled * 2 + 1) + 1) / 2;
    int result_exponent = Format<T>::kMaxExponent - 2 - exponent;
    fraction = uint64_t(estimate & 0xff) << 44;
    if (result_exponent == 0) {
        fraction = (uint64_t(1) << 51) | (fraction >> 1);
    } else if (result_exponent == -1) {
        fraction = (uint64_t(1) << 50) | (fraction >> 2);
        result_exponent = 0;
    }
    return static_cast<T>(sign | (T(result_exponent) << F) | static_cast<T>(fraction >> (52 - F)));
}

// FPRSqrtEstimate
template <typename T>
T frsqrte(T bits, Mode mode, uint32_t& fpsr) {
    constexpr int F = Number<T>::F;
    const Number<T> n = unpack(bits, mode, fpsr);
    if (n.nan()) return process_nan(n, mode, fpsr);
    if (n.zero()) {
        fpsr |= kDZC;
        return n.bits | n.kInfinity;
    }
    if (n.negative()) {
        fpsr |= kIOC;
        return n.kDefaultNaN;
    }
    if (n.infinite()) return 0;
    uint64_t fraction = uint64_t(n.fraction()) << (52 - F);
    int exponent = n.exponent();
    if (exponent == 0) {
        while ((fraction >> 51) == 0) {
            fraction <<= 1;
            --exponent;
        }
        fraction = (fraction << 1) & 0xfffffffffffffull;
    }
    uint32_t a = (exponent & 1) == 0 ? 256 | static_cast<uint32_t>(fraction >> 44) : 128 | static_cast<uint32_t>(fraction >> 45);
    a = a < 256 ? a * 2 + 1 : (a | 1) * 2;
    uint64_t b = 512;
    while (a * (b + 1) * (b + 1) < (uint64_t(1) << 28)) ++b;
    const uint32_t estimate = static_cast<uint32_t>((b + 1) / 2);
    const int result_exponent = (3 * Format<T>::kBias - 1 - exponent) / 2;
    return static_cast<T>((T(result_exponent) << F) | static_cast<T>((uint64_t(estimate & 0xff) << 44) >> (52 - F)));
}

// --- the forms --------------------------------------------------------------------

enum class Op { Round, ToSigned, ToUnsigned, Recip, RecipSqrt, Narrow, MaxMin };

struct Form {
    std::string name;
    uint32_t word;    // Rn = 0, Rd = 0
    Op op;
    unsigned bits;    // of an input element
    unsigned lanes;   // input elements used
    unsigned width = 0;        // ToSigned, ToUnsigned to a general-purpose register: its bits
    unsigned shift = 0;        // Narrow
    bool rounding = false;     // Narrow
    bool upper = false;        // Narrow: to the upper half
    bool is_signed = false, max = false;  // MaxMin

    bool general() const { return width != 0; }
    bool floating() const { return op <= Op::RecipSqrt; }
};

std::vector<Form> make_forms() {
    std::vector<Form> forms;
    struct Arrangement {
        const char* name;
        uint32_t q, size;
        unsigned bits, lanes;
    };
    static const Arrangement kFloats[] = {{".4s", 1u << 30, 0, 32, 4}, {".2s", 0, 0, 32, 2}, {".2d", 1u << 30, 1u << 22, 64, 2}};
    struct FloatOp {
        const char* name;
        uint32_t vector;
        Op op;
    };
    static const FloatOp kFloatOps[] = {{"frinta", 0x2e218800, Op::Round},     {"fcvtas", 0x0e21c800, Op::ToSigned},
                                        {"fcvtau", 0x2e21c800, Op::ToUnsigned}, {"frecpe", 0x0ea1d800, Op::Recip},
                                        {"frsqrte", 0x2ea1d800, Op::RecipSqrt}};
    for (const FloatOp& op : kFloatOps) {
        for (const Arrangement& a : kFloats) forms.push_back({std::string(op.name) + a.name, op.vector | a.q | a.size, op.op, a.bits, a.lanes});
        for (const unsigned bits : {32u, 64u}) {
            const uint32_t type = bits == 64 ? 1u << 22 : 0;
            const uint32_t word = op.op == Op::Round ? 0x1e264000 | type : op.vector | 0x50000000 | type;
            forms.push_back({std::string(op.name) + (bits == 64 ? " d" : " s"), word, op.op, bits, 1});
        }
        if (op.op != Op::ToSigned && op.op != Op::ToUnsigned) continue;
        for (const unsigned width : {32u, 64u})
            for (const unsigned bits : {32u, 64u}) {
                const uint32_t word = (op.op == Op::ToSigned ? 0x1e240000 : 0x1e250000) | (width == 64 ? 1u << 31 : 0) | (bits == 64 ? 1u << 22 : 0);
                forms.push_back({std::string(op.name) + (width == 64 ? " x," : " w,") + (bits == 64 ? "d" : "s"), word, op.op, bits, 1, width});
            }
    }
    for (const unsigned to : {8u, 16u, 32u}) {
        const std::string sizes = "." + std::to_string(64 / to) + (to == 8 ? "b" : to == 16 ? "h" : "s");
        const uint32_t size = to == 8 ? 0 : to == 16 ? 1u << 22 : 2u << 22;
        const auto add = [&](const char* name, uint32_t vector, uint32_t scalar, unsigned shift, bool rounding) {
            const std::string by = shift ? " #" + std::to_string(shift) : "";
            forms.push_back({name + sizes + by, vector, Op::Narrow, to * 2, 64 / to, 0, shift, rounding});
            forms.push_back({name + std::string("2") + sizes + by, vector | 1u << 30, Op::Narrow, to * 2, 64 / to, 0, shift, rounding, true});
            // Dynarmic does not translate the scalar UQRSHRN.
            if (!rounding) forms.push_back({name + std::string(" scalar") + sizes + by, scalar, Op::Narrow, to * 2, 1, 0, shift, rounding});
        };
        add("uqxtn", 0x2e214800 | size, 0x7e214800 | size, 0, false);
        for (const unsigned shift : {1u, to / 2 + 1, to}) {
            const uint32_t immediate = (2 * to - shift) << 16;
            add("uqshrn", 0x2f009400 | immediate, 0x7f009400 | immediate, shift, false);
            add("uqrshrn", 0x2f009c00 | immediate, 0x7f009c00 | immediate, shift, true);
        }
    }
    for (const bool is_signed : {false, true})
        for (const bool max : {false, true})
            for (const unsigned bits : {8u, 16u, 32u})
                for (const unsigned q : {0u, 1u}) {
                    if (bits == 32 && !q) continue;
                    const unsigned lanes = (q ? 128 : 64) / bits;
                    const uint32_t word = (is_signed ? 0x0e30a800 : 0x2e30a800) | (max ? 0 : 1u << 16) | (q << 30) |
                                          (bits == 8 ? 0 : bits == 16 ? 1u << 22 : 2u << 22);
                    forms.push_back({std::string(is_signed ? "s" : "u") + (max ? "maxv." : "minv.") + std::to_string(lanes) +
                                         (bits == 8 ? "b" : bits == 16 ? "h" : "s"),
                                     word, Op::MaxMin, bits, lanes, 0, 0, false, false, is_signed, max});
                }
    return forms;
}

uint64_t lane_of(const Bytes& v, unsigned bits, unsigned i) {
    const uint64_t word = v[i * bits / 64];
    return bits == 64 ? word : (word >> (i * bits % 64)) & ((uint64_t(1) << bits) - 1);
}
void set_lane(Bytes& v, unsigned bits, unsigned i, uint64_t value) {
    const uint64_t mask = bits == 64 ? ~uint64_t(0) : (uint64_t(1) << bits) - 1;
    uint64_t& word = v[i * bits / 64];
    const unsigned at = i * bits % 64;
    word = (word & ~(mask << at)) | ((value & mask) << at);
}

template <typename T>
uint64_t model_number(const Form& form, uint64_t in, Mode mode, uint32_t& fpsr) {
    const T x = static_cast<T>(in);
    switch (form.op) {
        case Op::Round: return frinta(x, mode, fpsr);
        case Op::ToSigned: return to_fixed(x, form.general() ? form.width : form.bits, false, mode, fpsr);
        case Op::ToUnsigned: return to_fixed(x, form.general() ? form.width : form.bits, true, mode, fpsr);
        case Op::Recip: return frecpe(x, mode, fpsr);
        default: return frsqrte(x, mode, fpsr);
    }
}

Bytes model(const Form& form, const Bytes& in, Mode mode, uint32_t& fpsr) {
    Bytes out{};
    if (form.floating()) {
        for (unsigned i = 0; i < form.lanes; ++i) {
            const uint64_t x = lane_of(in, form.bits, i);
            const uint64_t y = form.bits == 64 ? model_number<uint64_t>(form, x, mode, fpsr) : model_number<uint32_t>(form, x, mode, fpsr);
            set_lane(out, form.general() ? 64 : form.bits, i, y);
        }
    } else if (form.op == Op::Narrow) {
        const unsigned to = form.bits / 2;
        if (form.upper) out[0] = kOldValue[0];
        for (unsigned i = 0; i < form.lanes; ++i) {
            uint64_t x = lane_of(in, form.bits, i);
            if (form.shift) x = (x >> form.shift) + (form.rounding ? (x >> (form.shift - 1)) & 1 : 0);
            const uint64_t largest = (uint64_t(1) << to) - 1;
            if (x > largest) {
                x = largest;
                fpsr |= kQC;
            }
            set_lane(out, to, i + (form.upper ? 64 / to : 0), x);
        }
    } else {
        const auto extended = [&](uint64_t x) {
            return form.is_signed ? static_cast<int64_t>(x << (64 - form.bits)) >> (64 - form.bits) : static_cast<int64_t>(x);
        };
        int64_t best = extended(lane_of(in, form.bits, 0));
        for (unsigned i = 1; i < form.lanes; ++i) {
            const int64_t x = extended(lane_of(in, form.bits, i));
            best = form.max ? std::max(best, x) : std::min(best, x);
        }
        set_lane(out, form.bits, 0, static_cast<uint64_t>(best));
    }
    return out;
}

// --- running the instruction --------------------------------------------------------

// x0 inputs, x1 results, x2 FPSRs, x3 vectors, x6 the FPCR. FPSR is cleared and
// read for every vector, or (`fast`) once for all.
std::vector<uint32_t> program(const Form& form, bool fast) {
    std::vector<uint32_t> code;
    const uint32_t clear = 0xd51b443f, read = 0xd53b4425, store = 0xb8004445;  // msr fpsr, xzr; mrs x5, fpsr; str w5, [x2], #4
    if (fast) code.push_back(clear);
    const size_t loop = code.size();
    if (!fast) code.push_back(clear);
    code.push_back(0x3cc10400);  // ldr q0, [x0], #16
    if (form.general()) {
        code.push_back(form.word | 4);
        code.push_back(0x9e670081);  // fmov d1, x4
    } else {
        if (form.upper) code.push_back(0x4ea21c41);  // mov v1.16b, v2.16b
        code.push_back(form.word | 1);
    }
    code.push_back(0x3c810421);  // str q1, [x1], #16
    if (!fast) code.insert(code.end(), {read, store});
    code.push_back(0xf1000463);  // subs x3, x3, #1
    code.push_back(0x54000001 | ((static_cast<uint32_t>(loop - code.size()) & 0x7ffff) << 5));  // b.ne loop
    if (fast) code.insert(code.end(), {read, store});
    return code;
}

struct Batch {
    std::vector<Bytes> in, out;
    std::vector<uint32_t> fpsr;
    explicit Batch(size_t vectors) : in(vectors), out(vectors), fpsr(vectors) {}
};

#ifdef JIT_FORMS_NATIVE

class Machine {
public:
    explicit Machine(bool, bool) {
        code_ = static_cast<uint32_t*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    }
    void load(const Form& form, bool fast) {
        std::vector<uint32_t> words = {0xd53b4407, 0xd51b4406, 0x3dc00082};  // mrs x7, fpcr; msr fpcr, x6; ldr q2, [x4]
        for (const uint32_t word : program(form, fast)) words.push_back(word);
        words.insert(words.end(), {0xd51b4407, 0xd65f03c0});  // msr fpcr, x7; ret
        std::memcpy(code_, words.data(), words.size() * 4);
        __builtin___clear_cache(reinterpret_cast<char*>(code_), reinterpret_cast<char*>(code_ + words.size()));
    }
    void run(Batch& batch, Mode mode) {
        reinterpret_cast<void (*)(const void*, void*, void*, uint64_t, const void*, uint64_t, uint64_t)>(code_)(
            batch.in.data(), batch.out.data(), batch.fpsr.data(), batch.in.size(), kOldValue.data(), 0, mode.fpcr());
    }

private:
    uint32_t* code_;
};

#else

class Machine final : Dynarmic::A64::UserCallbacks {
public:
    // The option under test, and the floating-point settings of the HLE runtime.
    Machine(bool inline_forms, bool hle) : monitor_(1), jit_(config(inline_forms, hle)) {}

    void load(const Form& form, bool fast) {
        code_ = program(form, fast);
        code_.push_back(0xd4000001);  // svc #0
        jit_.ClearCache();
    }
    void run(Batch& batch, Mode mode) {
        jit_.SetRegister(0, reinterpret_cast<uint64_t>(batch.in.data()));
        jit_.SetRegister(1, reinterpret_cast<uint64_t>(batch.out.data()));
        jit_.SetRegister(2, reinterpret_cast<uint64_t>(batch.fpsr.data()));
        jit_.SetRegister(3, batch.in.size());
        jit_.SetVector(2, kOldValue);
        jit_.SetFpcr(mode.fpcr());
        jit_.SetPC(kCode);
        jit_.Run();
    }

private:
    static constexpr uint64_t kCode = 0x10000;

    Dynarmic::A64::UserConfig config(bool inline_forms, bool hle) {
        Dynarmic::A64::UserConfig config;
        config.callbacks = this;
        config.global_monitor = &monitor_;
        config.fastmem_pointer = 0;
        config.fastmem_address_space_bits = 64;
        config.silently_mirror_fastmem = false;
        config.enable_cycle_counting = false;
        config.define_unpredictable_behaviour = true;
        config.inline_slow_forms = inline_forms;
        if (hle) {
            config.unsafe_optimizations = true;
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_InaccurateNaN | Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        }
        return config;
    }

    [[noreturn]] static void unexpected(const char* what, uint64_t at) {
        std::printf("JIT_FORMS_FAIL: %s at %llx\n", what, static_cast<unsigned long long>(at));
        std::fflush(stdout);
        std::_Exit(1);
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
    void InterpreterFallback(uint64_t at, size_t) override { unexpected("interpreter", at); }
    void ExceptionRaised(uint64_t at, Dynarmic::A64::Exception) override { unexpected("exception", at); }
    void CallSVC(std::uint32_t) override { jit_.HaltExecution(); }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
    uint64_t GetCNTPCT() override { return 0; }

    std::vector<uint32_t> code_;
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

template <typename T>
std::vector<uint64_t> special_numbers() {
    using N = Number<T>;
    const T one = T(Format<T>::kBias) << N::F;
    const auto power = [&](int e) { return static_cast<T>(one + (static_cast<T>(e) << N::F)); };
    std::vector<T> values = {0, 1, T(1) << (N::F - 3), (T(1) << (N::F - 2)) - 1, T(1) << (N::F - 2), (T(1) << (N::F - 1)) + 5, (T(1) << N::F) - 1,
                             N::kInfinity - 1, N::kInfinity, N::kInfinity + 1, N::kInfinity + 0x2345, N::kDefaultNaN, N::kDefaultNaN + 0x1234,
                             static_cast<T>(N::kSign - 1)};
    const int bias = Format<T>::kBias;
    for (const int e : {1 - bias, 2 - bias, 3 - bias, -20, -3, -2, -1, 0, 1, 2, 6, 7, 21, 22, 23, 24, 25, 29, 30, 31, 32, 33, 50, 51, 52, 53, 54, 61, 62, 63, 64, 65,
                        bias - 3, bias - 2, bias - 1, bias})
        for (const int off : {-1, 0, 1}) values.push_back(static_cast<T>(power(e) + static_cast<T>(off)));
    for (const int e : {1, 7, 21, 22, 30, 31, 50, 51})  // 2^e + 0.5 and its neighbours
        if (e < N::F)
            for (const int off : {-1, 0, 1}) values.push_back(static_cast<T>(power(e) + (T(1) << (N::F - 1 - e)) + static_cast<T>(off)));
    std::vector<uint64_t> all;
    for (const T v : values) {
        all.push_back(v);
        all.push_back(static_cast<T>(v | N::kSign));
    }
    return all;
}

template <typename T>
uint64_t random_number(Rng& rng, const std::vector<uint64_t>& special) {
    using N = Number<T>;
    const T sign = rng.below(2) ? N::kSign : 0;
    switch (rng.below(8)) {
        case 0: return special[rng.below(static_cast<uint32_t>(special.size()))];
        case 1: return static_cast<T>(rng.next());
        case 2: {  // n + 0.5, or beside it
            const int e = static_cast<int>(rng.below(N::F - 1));
            const T whole = static_cast<T>(rng.next()) & ((T(1) << N::F) - 1) & ~((T(1) << (N::F - e)) - 1);
            return static_cast<T>(sign | ((T(Format<T>::kBias + e) << N::F) + whole + (T(1) << (N::F - 1 - e)) + static_cast<T>(rng.below(3)) - 1));
        }
        default: {  // exponents where something is behind the point, or an integer fits
            const int e = static_cast<int>(rng.below(72)) - 4;
            return static_cast<T>(sign | (T(Format<T>::kBias + e) << N::F) | (static_cast<T>(rng.next()) & ((T(1) << N::F) - 1)));
        }
    }
}

std::vector<Bytes> make_inputs(const Form& form, size_t random_vectors) {
    Rng rng{0x9e3779b97f4a7c15ull ^ (uint64_t(form.word) << 13)};
    std::vector<Bytes> in;
    if (form.floating()) {
        const auto special = form.bits == 64 ? special_numbers<uint64_t>() : special_numbers<uint32_t>();
        const auto random = [&] { return form.bits == 64 ? random_number<uint64_t>(rng, special) : random_number<uint32_t>(rng, special); };
        const unsigned lanes = 128 / form.bits;
        for (size_t i = 0; i < special.size(); ++i)
            for (size_t j = 0; j < special.size(); ++j) {
                if (form.lanes == 1 && j) break;
                Bytes v{};
                // Every pair, beside each other and two lanes apart; what is not used, too.
                const unsigned a = lanes == 4 ? rng.below(4) : rng.below(2);
                const unsigned b = lanes == 4 ? (a + 1 + rng.below(3)) % 4 : a ^ 1;
                const bool plain = rng.below(2) != 0;
                for (unsigned l = 0; l < lanes; ++l) set_lane(v, form.bits, l, plain ? (form.bits == 64 ? 0x4008000000000000ull : 0x40400000ull) : random());
                set_lane(v, form.bits, form.lanes == 1 ? 0 : form.lanes == 2 && lanes == 4 ? a & 1 : a, special[i]);
                if (form.lanes != 1) set_lane(v, form.bits, form.lanes == 2 && lanes == 4 ? (a & 1) ^ 1 : b, special[j]);
                in.push_back(v);
            }
        for (size_t i = 0; i < random_vectors; ++i) {
            Bytes v{};
            for (unsigned l = 0; l < lanes; ++l) set_lane(v, form.bits, l, random());
            in.push_back(v);
        }
    } else {
        const uint64_t largest = form.bits == 64 ? ~uint64_t(0) : (uint64_t(1) << form.bits) - 1;
        for (size_t i = 0; i < random_vectors; ++i) {
            Bytes v{};
            const unsigned kind = rng.below(4);
            for (unsigned l = 0; l < 128 / form.bits; ++l) {
                uint64_t x = rng.next();
                if (form.op == Op::Narrow) {  // around the largest that fits
                    const uint64_t limit = ((uint64_t(1) << (form.bits / 2)) - 1) << form.shift;
                    if (kind == 1) x = limit + rng.below(9) - 4;
                    if (kind == 2) x &= limit;
                    if (kind == 3 && rng.below(8)) x &= limit >> 1;
                } else {
                    if (kind == 1) x = rng.below(2) ? largest >> 1 : (largest >> 1) + 1;
                    if (kind == 2) x = rng.below(3) - 1;
                    if (kind == 3) x = (largest >> 1) + rng.below(5) - 2;
                }
                set_lane(v, form.bits, l, x);
            }
            in.push_back(v);
        }
    }
    return in;
}

// --- comparing ----------------------------------------------------------------------

struct Difference {
    uint64_t count = 0;
    Bytes in{}, got{}, expected{};
    uint32_t got_fpsr = 0, expected_fpsr = 0;
    void add(const Bytes& i, const Bytes& g, const Bytes& e, uint32_t gf, uint32_t ef) {
        if (count++) return;
        in = i, got = g, expected = e, got_fpsr = gf, expected_fpsr = ef;
    }
    void print(const char* what, const Form& form, Mode mode) const {
        std::printf("JIT_FORMS_FAIL: %s, %s, fpcr %08x: %llu differ\n  of %016llx %016llx\n  is %016llx %016llx fpsr %08x\n  expected %016llx %016llx fpsr %08x\n",
                    what, form.name.c_str(), mode.fpcr(), static_cast<unsigned long long>(count), static_cast<unsigned long long>(in[1]),
                    static_cast<unsigned long long>(in[0]), static_cast<unsigned long long>(got[1]), static_cast<unsigned long long>(got[0]), got_fpsr,
                    static_cast<unsigned long long>(expected[1]), static_cast<unsigned long long>(expected[0]), expected_fpsr);
    }
};

#ifdef JIT_FORMS_NATIVE

int run_native() {
    Machine machine(false, false);
    unsigned failures = 0;
    uint64_t vectors = 0;
    for (const Form& form : make_forms()) {
        const auto in = make_inputs(form, 20000);
        Batch batch(in.size());
        batch.in = in;
        machine.load(form, false);
        for (unsigned m = 0; m < 16; ++m) {
            machine.run(batch, Mode{m});
            Difference different;
            for (size_t i = 0; i < in.size(); ++i) {
                uint32_t fpsr = 0;
                const Bytes expected = model(form, in[i], Mode{m}, fpsr);
                if (batch.out[i] != expected || batch.fpsr[i] != fpsr) different.add(in[i], batch.out[i], expected, batch.fpsr[i], fpsr);
            }
            vectors += in.size();
            if (different.count) different.print("the processor and the model", form, Mode{m}), ++failures;
        }
    }
    std::printf("%s: %llu vectors\n", failures ? "JIT_FORMS_FAIL" : "JIT_FORMS_PASS", static_cast<unsigned long long>(vectors));
    return failures ? 1 : 0;
}

#else

bool is_estimate(const Form& form) { return form.op == Op::Recip || form.op == Op::RecipSqrt; }

// Status bits that Dynarmic may set or miss in estimates, with the option and
// without it. The host divides, which may be inexact. An infinity among several
// operands of FRSQRTE is compared as a signaling NaN. The scalar FRSQRTE takes
// the host's estimate for zeroes, flushed denormals and negative numbers, which
// sets none.
uint32_t loose_bits(const Form& form, const Bytes& in) {
    if (form.op == Op::Recip) return kIXC;
    if (form.lanes == 1) return kIXC | kDZC | kIOC | kIDC;
    for (unsigned i = 0; i < form.lanes; ++i)
        if (lane_of(in, form.bits, i) == (form.bits == 64 ? 0x7ff0000000000000ull : 0x7f800000ull)) return kIXC | kIOC;
    return kIXC;
}

// Another difference from the manual with the option and without it: FCVTAU of
// a negative number that rounds to zero is invalid instead of inexact.
bool same_fpsr(const Form& form, const Bytes& in, Mode mode, uint32_t got, uint32_t expected) {
    if (got == expected) return true;
    if (is_estimate(form)) return ((got ^ expected) & ~loose_bits(form, in)) == 0 && !(expected & ~got & kIXC);
    if (form.op != Op::ToUnsigned) return false;
    uint32_t dynarmic = 0;
    for (unsigned i = 0; i < form.lanes; ++i) {
        uint32_t lane = 0;
        const uint64_t x = lane_of(in, form.bits, i);
        if (form.bits == 64) model_number<uint64_t>(form, x, mode, lane);
        else model_number<uint32_t>(form, x, mode, lane);
        if ((lane & kIXC) && (x >> (form.bits - 1))) lane = (lane & ~kIXC) | kIOC;
        dynarmic |= lane;
    }
    return got == dynarmic;
}

int run_test() {
    unsigned failures = 0;
    uint64_t vectors = 0;
    for (const bool hle : {true, false}) {
        Machine with(true, hle), without(false, hle);
        for (const Form& form : make_forms()) {
            const auto in = make_inputs(form, 4000);
            Batch on(in.size()), off(in.size());
            on.in = off.in = in;
            with.load(form, false);
            without.load(form, false);
            for (unsigned m = 0; m < 16; ++m) {
                const Mode mode{m};
                with.run(on, mode);
                without.run(off, mode);
                Difference model_on, model_off, both;
                for (size_t i = 0; i < in.size(); ++i) {
                    uint32_t fpsr = 0;
                    const Bytes expected = model(form, in[i], mode, fpsr);
                    if (on.out[i] != expected || !same_fpsr(form, in[i], mode, on.fpsr[i], fpsr))
                        model_on.add(in[i], on.out[i], expected, on.fpsr[i], fpsr);
                    // Without the option, estimates of two numbers also have the status bits of the lanes above.
                    if (off.out[i] != expected || !(is_estimate(form) || same_fpsr(form, in[i], mode, off.fpsr[i], fpsr)))
                        model_off.add(in[i], off.out[i], expected, off.fpsr[i], fpsr);
                    if (on.out[i] != off.out[i] || (on.fpsr[i] != off.fpsr[i] && !is_estimate(form)))
                        both.add(in[i], on.out[i], off.out[i], on.fpsr[i], off.fpsr[i]);
                }
                vectors += in.size();
                if (model_on.count) model_on.print("with the option and the model", form, mode), ++failures;
                if (model_off.count) model_off.print("without the option and the model", form, mode), ++failures;
                if (both.count) both.print("with and without the option", form, mode), ++failures;
            }
        }
    }
    std::printf("%s: %llu vectors, with the option and without it\n", failures ? "JIT_FORMS_FAIL" : "JIT_FORMS_PASS", static_cast<unsigned long long>(vectors));
    return failures ? 1 : 0;
}

// All inputs of the forms of 32-bit numbers. FPSR: of 1024 vectors together.
int run_all(const std::string& name, unsigned modes) {
    unsigned failures = 0;
    constexpr size_t kVectors = 1024;
    Machine with(true, true);
    for (const Form& form : make_forms()) {
        if (!form.floating() || form.bits != 32 || form.name.compare(0, name.size(), name) != 0) continue;
        const unsigned lanes = form.lanes;
        Batch batch(kVectors);
        with.load(form, true);
        for (unsigned m = 0; m < 16; ++m) {
            if (!(modes >> m & 1)) continue;
            const Mode mode{m};
            Difference different;
            for (uint64_t first = 0; first < (uint64_t(1) << 32); first += kVectors * lanes) {
                for (size_t i = 0; i < kVectors; ++i)
                    for (unsigned l = 0; l < lanes; ++l) set_lane(batch.in[i], 32, l, first + i * lanes + l);
                with.run(batch, mode);
                uint32_t fpsr = 0, loose = 0;
                for (size_t i = 0; i < kVectors; ++i) {
                    uint32_t one = 0;
                    const Bytes expected = model(form, batch.in[i], mode, one);
                    if (form.op == Op::ToUnsigned && (one & kIXC) && first >> 31) one = (one & ~kIXC) | kIOC;
                    fpsr |= one;
                    if (is_estimate(form)) loose |= loose_bits(form, batch.in[i]);
                    if (batch.out[i] != expected) different.add(batch.in[i], batch.out[i], expected, 0, 0);
                }
                if ((batch.fpsr[0] ^ fpsr) & ~loose) different.add(batch.in[0], {}, {}, batch.fpsr[0], fpsr);
            }
            if (different.count) different.print("with the option and the model", form, mode), ++failures;
            else std::printf("%-12s fpcr %08x: all 2^32 inputs\n", form.name.c_str(), mode.fpcr());
            std::fflush(stdout);
        }
    }
    std::printf("%s\n", failures ? "JIT_FORMS_FAIL" : "JIT_FORMS_PASS");
    return failures ? 1 : 0;
}

// Ordinary numbers, and for the estimates also vectors with a zero.
int run_time() {
    Machine with(true, true), without(false, true);
    for (const Form& form : make_forms())
        for (const bool zero : {false, true}) {
            if (zero && !is_estimate(form)) continue;
            Batch batch(1024);
            Rng rng{88172645463325252ull};
            for (Bytes& v : batch.in)
                for (unsigned l = 0; l < 128 / form.bits; ++l) {
                    const double number = static_cast<double>(rng.below(100000) + 1) / 64.0;
                    const float single = static_cast<float>(number);
                    uint64_t x = 0;
                    if (!form.floating()) x = rng.next();
                    else if (zero && l + 1 == form.lanes) x = 0;
                    else if (form.bits == 64) std::memcpy(&x, &number, 8);
                    else std::memcpy(&x, &single, 4);
                    set_lane(v, form.bits, l, x);
                }
            double best[2] = {1e9, 1e9};
            with.load(form, true);
            without.load(form, true);
            for (int round = 0; round < 30; ++round)
                for (const int on : {0, 1}) {
                    const auto start = std::chrono::steady_clock::now();
                    for (int i = 0; i < 4; ++i) (on ? with : without).run(batch, Mode{0});
                    const std::chrono::duration<double, std::nano> took = std::chrono::steady_clock::now() - start;
                    best[on] = std::min(best[on], took.count() / 4 / 1024);
                }
            std::printf("%-22s%s %8.2f -> %6.2f ns per vector\n", form.name.c_str(), zero ? " with a zero" : "            ", best[0], best[1]);
        }
    return 0;
}

#endif

}  // namespace

int main([[maybe_unused]] int argc, [[maybe_unused]] char** argv) {
#ifdef JIT_FORMS_NATIVE
    return run_native();
#else
    const std::string command = argc > 1 ? argv[1] : "";
    if (command == "all") return run_all(argc > 2 ? argv[2] : "", argc > 3 ? static_cast<unsigned>(std::strtoul(argv[3], nullptr, 16)) : 0x8001);
    if (command == "time") return run_time();
    return run_test();
#endif
}
