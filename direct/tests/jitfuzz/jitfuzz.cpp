// Differential test for the ARM64 translator: random A64 programs run on
// Dynarmic configured as AXRB Direct configures it; the final state of each
// (registers, flags, vectors, memory) is printed as one hash per program.
// Built twice, against the pinned upstream Dynarmic and against AXRB's patched
// tree, the two outputs must be identical (direct/tests/jitfuzz/run.py).
//
//   jitfuzz SEED COUNT            one line "index hash" per program
//   jitfuzz SEED COUNT INDEX      that program's code words and final state
//   FUZZ_FASTFP=1                 the unsafe floating-point optimizations
//   FUZZ_LENGTH=n                 instructions per program (default 40)
//   FUZZ_ONLY=int,mem,branch,fp,simd,atomic,lse   instruction classes to use
//                                 (lse: also RCPC accesses and counter reads;
//                                 only when named: flags, lanes, forms, structures)
//   FUZZ_LOOPS=1                  UserConfig::exclusive_loops_as_atomics
//   FUZZ_FEATURES=mask            UserConfig::host_features: the processor's features
//                                 that may be used (hexadecimal, HostFeature's bits)
//   FUZZ_FORMS=1                  UserConfig::inline_slow_forms
//   FUZZ_STRUCTURES=1             UserConfig::whole_structure_accesses
//   FUZZ_STATS=1                  on stderr: instructions the model executed
//                                 and atomic memory callbacks taken
//
//   FUZZ_STORE=file               UserConfig::block_store: blocks that are in the
//                                 file are taken from it instead of translated,
//                                 whatever the command (run.py --store)
//                                 (only one of the same build: it does not say)
//   FUZZ_STORE_WRITE=1            and the file has the others afterwards
//   FUZZ_STORE_CHECK=1            each block taken is translated and compared;
//                                 exit code 5 if one differs
//   FUZZ_STORE_SAMPLE=1           each block taken is given to StoredBlockCheck, as
//                                 it is and with one bit changed; exit code 5 if it
//                                 finds a difference in the first or none in the second
//   jitfuzz stored-damage [SEED] [TIMES]   reads damaged copies of FUZZ_STORE's
//                                 blocks, each at the end of accessible memory
//
// The LSE atomics and RCPC accesses (class lse) are not translated by upstream
// Dynarmic: there, and wherever AXRB's tree leaves one to the interpreter, the
// model in Env::interpret executes them, so the comparison is between that
// model and the translated code.
//
//   jitfuzz lse-stress [THREADS] [ITERATIONS]
//                                 threads that update shared memory with the
//                                 translated LSE atomics; fails if an update is lost
//
// The exclusive accesses (LDXR/STXR and their variants) between guest threads.
// MODE is strict (the global monitor: AXRB Direct's default for the HLE
// runtime), strict-callbacks (the monitor without the inline fast path) or
// unsafe (Unsafe_IgnoreGlobalMonitor: a compare-and-swap against the loaded
// value only). FUZZ_EXCLUSIVE=<mode> selects it for everything else.
// FUZZ_EXCLUSIVE_MIX=1 with strict: the guest threads on odd processors (every
// second one) go through the callbacks, the others stay inline, on one
// monitor; the two have to exclude and notice each other.
//
//   jitfuzz exclusive [MODE]      two guest threads, interleaved in a fixed order:
//                                 one loads exclusively, the other changes the
//                                 value and restores it with exclusive pairs (ABA),
//                                 and the first one's store must fail. Also the
//                                 value an exclusive store compares with, in the
//                                 translated code and in the memory callbacks.
//   jitfuzz exclusive-stress [MODE] [THREADS] [ITERATIONS]
//                                 a lock-free stack popped and pushed with
//                                 exclusive pairs, as allocators do; fails if a
//                                 node is lost or handed out twice
//   jitfuzz exclusive-asm [MODE] [BYTES]
//                                 prints the host code of an exclusive pair (the
//                                 last block of the listing)
//   jitfuzz exclusive-bench [MODE] [THREADS] [ITERATIONS]
//                                 the time of an LDAXR/STLXR increment
//
// Indirect branches that remember their target themselves
// (UserConfig::indirect_branch_site_cache; FUZZ_SITES=1 for the random
// programs, FUZZ_CALLS=1 adds the guest call stack):
//
//   jitfuzz indirect              BR and BLR among changing targets, targets
//                                 whose code is replaced (one invalidated
//                                 range, the whole cache, a cache that fills
//                                 up), a target under two FPCRs, halts in
//                                 loops of indirect branches, single steps,
//                                 and a second thread that compiles; each
//                                 with and without the entries and the guest
//                                 call stack
//   jitfuzz indirect-bench [ITERATIONS]
//                                 the time of an indirect branch or call, the
//                                 same four ways
//   jitfuzz indirect-evict        of `indirect`, only: a code cache that is
//                                 emptied while 1500 nested guest calls are in
//                                 progress (their returns come later), and
//                                 branches, calls and returns to ~0; each with
//                                 and without cycle counting. FUZZ_STATS=1
//                                 prints how often the cache was emptied
//
// Translators that go from one guest thread to the next (direct/src/jit_recycle.h):
//
//   jitfuzz recycle [THREADS] [SEED]
//                                 random threads of random programs, each run
//                                 by a new translator and by one that other
//                                 threads used before, while the programs are
//                                 replaced between and during the threads: the
//                                 state behind every program must be the same

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include "../../src/jit_recycle.h"

#include <windows.h>
#include <intrin.h>

#include <array>
#include <atomic>
#include <thread>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

constexpr uint64_t kArena = 0x200000000ull;
constexpr uint64_t kArenaSize = 0x20000;
constexpr uint64_t kCode = 0x300000000ull;
constexpr uint64_t kCodeSize = 0x10000;
// Not mapped: accesses here fault and take the memory callbacks, which answer
// from the address (so a wrong address shows) and record what was written.
constexpr uint64_t kDevice = 0x400000000ull;
constexpr uint64_t kDeviceSize = 0x10000;

struct Rng {
    uint64_t s;
    uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    uint32_t below(uint32_t n) { return static_cast<uint32_t>((next() >> 20) % n); }
    bool chance(uint32_t percent) { return below(100) < percent; }
    template <size_t N>
    uint32_t pick(const uint32_t (&values)[N]) { return values[below(N)]; }
};

// Values that reach corner cases more often than uniform ones.
uint64_t interesting(Rng& rng) {
    static const uint64_t values[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000ull, 0xffffffffull,
                                      0x100000000ull, 0x7fffffffffffffffull, 0x8000000000000000ull, ~0ull, 0x5555555555555555ull,
                                      0x3ff0000000000000ull, 0x7ff0000000000000ull, 0x7ff8000000000000ull, 0xfff0000000000000ull,
                                      0x7ff0000000000001ull, 0x0010000000000000ull, 0x000fffffffffffffull, 0x3f8000003f800000ull,
                                      0x7f8000007f800000ull, 0x7fc000007fc00000ull, 0x7f8000017fa00000ull, 0x0080000000800000ull,
                                      0x4f0000004f000000ull, 0xcf000000df000000ull, 0x41e0000000000000ull, 0x43e0000000000000ull};
    switch (rng.below(4)) {
        case 0: return values[rng.below(static_cast<uint32_t>(std::size(values)))];
        case 1: return rng.next() & 0xff;
        case 2: {
            // Ordinary floats in both halves.
            const float a = static_cast<float>(static_cast<int>(rng.below(2001)) - 1000) / 8.0f;
            const float b = static_cast<float>(static_cast<int>(rng.below(2001)) - 1000) * 1024.0f;
            uint32_t x, y;
            std::memcpy(&x, &a, 4);
            std::memcpy(&y, &b, 4);
            return (static_cast<uint64_t>(y) << 32) | x;
        }
        default: return rng.next();
    }
}
uint64_t interesting_double(Rng& rng) {
    if (rng.chance(40)) return interesting(rng);
    const double d = (static_cast<double>(static_cast<int>(rng.below(200001)) - 100000)) / 16.0;
    uint64_t bits;
    std::memcpy(&bits, &d, 8);
    return bits;
}

// Floating-point numbers around those that rounding, conversions and estimates
// treat differently.
Dynarmic::A64::Vector interesting_numbers(Rng& rng) {
    static const uint32_t exponents[] = {0, 0, 1, 2, 104, 125, 126, 127, 128, 130, 149, 150, 151, 157, 158, 159, 190, 191, 252, 253, 254, 255, 255};
    static const uint32_t fractions[] = {0, 0, 0, 1, 0x3fffff, 0x400000, 0x400001, 0x7fffff, 0x7ffffe, 0x200000, 0x100000, 0x1fffff};
    Dynarmic::A64::Vector v{};
    const bool single = rng.chance(60);
    const uint32_t ordinary = rng.below(3);  // of the lanes: none, some or most
    for (auto& word : v) {
        word = 0;
        for (uint32_t lane = 0; lane < (single ? 2u : 1u); ++lane) {
            const bool plain = rng.below(3) < ordinary;
            const uint32_t exponent = plain ? 120 + rng.below(32) : rng.pick(exponents);
            const uint64_t random = rng.next();
            const uint32_t fraction = plain ? static_cast<uint32_t>(random) & 0x7fffff : rng.pick(fractions);
            const uint64_t sign = random >> 63;
            if (single) {
                word |= ((sign << 31) | (static_cast<uint64_t>(exponent) << 23) | fraction) << (32 * lane);
            } else {
                static const uint32_t wide[] = {0, 1, 2, 1000, 1021, 1022, 1023, 1024, 1053, 1054, 1055, 1074, 1075, 1085, 1086, 1087, 2044, 2045, 2046, 2047};
                const uint64_t e = plain ? 1000 + exponent - 100 : rng.pick(wide);
                const uint64_t low = plain ? random & 0x1fffffff : fraction & 1 ? (fraction & 2 ? 0x1fffffff : 0) : 0;
                word = (sign << 63) | (e << 52) | (static_cast<uint64_t>(fraction) << 29) | low;
            }
        }
    }
    return v;
}

// --- program generation ---------------------------------------------------------

constexpr uint32_t kIndexReg = 24, kDriftReg = 25, kAddressReg = 26, kBaseReg = 28, kLoopReg = 23, kDeviceReg = 27;

struct Generator {
    Rng& rng;
    uint32_t count;      // instructions before the final svc
    uint32_t classes;    // bit per class
    std::vector<uint32_t> code;
    std::vector<bool> targeted;  // instructions some branch lands on
    bool estimates = false;      // class forms: FRECPE and FRSQRTE, too

    uint32_t dst() { return rng.below(23); }                       // x0..x22
    uint32_t src() { return rng.chance(8) ? 31 : rng.below(31); }  // any register, sometimes zr/sp
    uint32_t src_no31() { return rng.below(31); }
    uint32_t vreg() { return rng.below(32); }
    uint32_t cond() { return rng.below(14); }  // not AL/NV

    uint32_t bitmask_imm(bool sf) {
        static const uint32_t sizes64[] = {2, 4, 8, 16, 32, 64}, sizes32[] = {2, 4, 8, 16, 32};
        const uint32_t e = sf ? rng.pick(sizes64) : rng.pick(sizes32);
        const uint32_t ones = 1 + rng.below(e - 1), rot = rng.below(e);
        const uint32_t n = e == 64 ? 1 : 0;
        const uint32_t imms = (((~(e - 1)) << 1) & 0x3f) | (ones - 1);
        return (n << 22) | (rot << 16) | (imms << 10);
    }

    uint32_t integer() {
        const uint32_t sf = rng.below(2);
        switch (rng.below(22)) {
            case 0:  // ADD/SUB(S) immediate
                return (sf << 31) | (rng.below(4) << 29) | 0x11000000u | (rng.below(2) << 22) | (rng.below(4096) << 10) | (src_no31() << 5) | dst();
            case 1:  // ADD/SUB(S) shifted register
                return (sf << 31) | (rng.below(4) << 29) | 0x0b000000u | (rng.below(3) << 22) | (src() << 16) |
                       (rng.below(sf ? 64 : 32) << 10) | (src() << 5) | dst();
            case 2:  // ADD/SUB(S) extended register
                return (sf << 31) | (rng.below(4) << 29) | 0x0b200000u | (src_no31() << 16) | (rng.below(8) << 13) | (rng.below(5) << 10) |
                       (src_no31() << 5) | dst();
            case 3:
            case 4:  // logical shifted register
                return (sf << 31) | (rng.below(4) << 29) | 0x0a000000u | (rng.below(4) << 22) | (rng.below(2) << 21) | (src() << 16) |
                       (rng.below(sf ? 64 : 32) << 10) | (src() << 5) | dst();
            case 5:  // logical immediate
                return (sf << 31) | (rng.below(4) << 29) | 0x12000000u | bitmask_imm(sf) | (src() << 5) | dst();
            case 6: {  // MOVN/MOVZ/MOVK
                static const uint32_t opc[] = {0, 2, 3};
                return (sf << 31) | (rng.pick(opc) << 29) | 0x12800000u | (rng.below(sf ? 4 : 2) << 21) | (rng.below(65536) << 5) | dst();
            }
            case 7: {  // SBFM/BFM/UBFM
                const uint32_t limit = sf ? 64 : 32;
                return (sf << 31) | (rng.below(3) << 29) | 0x13000000u | (sf << 22) | (rng.below(limit) << 16) | (rng.below(limit) << 10) |
                       (src() << 5) | dst();
            }
            case 8:  // EXTR
                return (sf << 31) | 0x13800000u | (sf << 22) | (src() << 16) | (rng.below(sf ? 64 : 32) << 10) | (src() << 5) | dst();
            case 9:  // LSLV/LSRV/ASRV/RORV
                return (sf << 31) | 0x1ac02000u | (src() << 16) | (rng.below(4) << 10) | (src() << 5) | dst();
            case 10:  // MADD/MSUB
                return (sf << 31) | 0x1b000000u | (src() << 16) | (rng.below(2) << 15) | (src() << 10) | (src() << 5) | dst();
            case 11: {  // SMADDL/SMSUBL/SMULH/UMADDL/UMSUBL/UMULH
                static const uint32_t op31[] = {1, 2, 5, 6};
                const uint32_t op = rng.pick(op31);
                const uint32_t o0 = (op == 2 || op == 6) ? 0 : rng.below(2);
                return 0x9b000000u | (op << 21) | (src() << 16) | (o0 << 15) | (((op == 2 || op == 6) ? 31 : src()) << 10) | (src() << 5) | dst();
            }
            case 12:  // UDIV/SDIV
                return (sf << 31) | 0x1ac00800u | (src() << 16) | (rng.below(2) << 10) | (src() << 5) | dst();
            case 13: {  // RBIT/REV16/REV/CLZ/CLS
                static const uint32_t ops32[] = {0, 1, 2, 4, 5}, ops64[] = {0, 1, 2, 3, 4, 5};
                return (sf << 31) | 0x5ac00000u | ((sf ? rng.pick(ops64) : rng.pick(ops32)) << 10) | (src() << 5) | dst();
            }
            case 14:
            case 15:  // CSEL/CSINC/CSINV/CSNEG
                return (sf << 31) | (rng.below(2) << 30) | 0x1a800000u | (src() << 16) | (cond() << 12) | (rng.below(2) << 10) | (src() << 5) | dst();
            case 16:  // CCMN/CCMP register
                return (sf << 31) | (rng.below(2) << 30) | 0x3a400000u | (src() << 16) | (cond() << 12) | (src() << 5) | rng.below(16);
            case 17:  // CCMN/CCMP immediate
                return (sf << 31) | (rng.below(2) << 30) | 0x3a400800u | (rng.below(32) << 16) | (cond() << 12) | (src() << 5) | rng.below(16);
            case 18:  // ADC/SBC(S)
                return (sf << 31) | (rng.below(4) << 29) | 0x1a000000u | (src() << 16) | (src() << 5) | dst();
            case 19:  // CMP/CMN immediate (SUBS/ADDS to zr)
                return (sf << 31) | (rng.below(2) << 30) | 0x31000000u | (rng.below(4096) << 10) | (src_no31() << 5) | 31;
            case 20:  // CMP register
                return (sf << 31) | 0x6b000000u | (src() << 16) | (src() << 5) | 31;
            default:  // TST immediate
                return (sf << 31) | 0x72000000u | bitmask_imm(sf) | (src() << 5) | 31;
        }
    }

    // Base register and an offset form that stays inside the arena.
    uint32_t memory() {
        const bool vector = rng.chance(25);
        uint32_t size = rng.below(4), opc;
        if (vector) {
            // B/H/S/D with opc 00 (store) or 01 (load); Q is size 00 with opc 10/11.
            if (rng.chance(25)) {
                size = 0;
                opc = 2 + rng.below(2);
            } else {
                opc = rng.below(2);
            }
        } else {
            static const uint32_t opcs8[] = {0, 1, 2, 3}, opcs32[] = {0, 1, 2}, opcs64[] = {0, 1};
            opc = size == 3 ? rng.pick(opcs64) : size == 2 ? rng.pick(opcs32) : rng.pick(opcs8);
        }
        const uint32_t v = vector ? 1u << 26 : 0;
        const bool load = vector ? (opc & 1) : opc != 0;
        const uint32_t rt = vector ? vreg() : (load ? dst() : src());
        const uint32_t base = rng.chance(20) ? 31 : rng.chance(8) ? kDeviceReg : kBaseReg;
        switch (rng.below(10)) {
            case 0:
            case 1:
            case 2:  // unsigned scaled offset
                return (size << 30) | 0x39000000u | v | (opc << 22) | (rng.below(48) << 10) | (base << 5) | rt;
            case 3:
            case 4:  // unscaled offset
                return (size << 30) | 0x38000000u | v | (opc << 22) | ((rng.below(512)) << 12) | (base << 5) | rt;
            case 5: {  // post/pre-indexed on the drifting pointer (or sp, by multiples of 16)
                const bool sp = rng.chance(30);
                const uint32_t imm9 = sp ? ((rng.below(9) - 4) * 16) & 0x1ff : (rng.below(65) - 32) & 0x1ff;
                // A base that is also the transferred register is unpredictable with writeback.
                if (!vector && rt == kDriftReg) return 0xd503201fu;
                return (size << 30) | 0x38000400u | v | (opc << 22) | (imm9 << 12) | (rng.below(2) << 11) | ((sp ? 31 : kDriftReg) << 5) | rt;
            }
            case 6:
            case 7: {  // register offset: the index register holds a small value
                static const uint32_t options[] = {2, 3, 6, 7};
                return (size << 30) | 0x38200800u | v | (opc << 22) | (kIndexReg << 16) | (rng.pick(options) << 13) | (rng.below(2) << 12) |
                       (base << 5) | rt;
            }
            default: {  // LDP/STP (64- or 32-bit, or vectors), signed offset / post / pre
                const uint32_t l = rng.below(2);
                uint32_t rt1 = vector ? vreg() : (l ? dst() : src()), rt2 = vector ? vreg() : (l ? dst() : src());
                if (l && rt1 == rt2) rt2 = (rt1 + 1) % (vector ? 32 : 23);
                const uint32_t popc = vector ? rng.below(3) : (rng.below(2) ? 2 : 0);
                static const uint32_t modes[] = {2, 2, 1, 3};
                const uint32_t mode = rng.pick(modes);
                const bool writeback = mode != 2;
                // Scaled by the access size; small so the drifting pointer stays put.
                const uint32_t imm7 = writeback ? (rng.below(5) - 2) & 0x7f : rng.below(16);
                const uint32_t rn = writeback ? kDriftReg : base;
                if (!vector && writeback && (rt1 == kDriftReg || rt2 == kDriftReg)) return 0xd503201fu;
                return (popc << 30) | 0x28000000u | v | (mode << 23) | (l << 22) | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1;
            }
        }
    }

    // An LSE atomic or an RCPC access: mostly in the arena, sometimes at the
    // unmapped device (the translated instruction faults there and continues
    // in the memory callbacks).
    uint32_t lse() {
        const uint32_t size = rng.below(4);
        const uint32_t base = rng.chance(15) ? 31 : rng.chance(12) ? kDeviceReg : kBaseReg;
        switch (rng.below(8)) {
            case 0:
            case 1: {  // CAS{,A,L,AL}{,B,H}
                const uint32_t rs = rng.chance(8) ? 31 : dst();
                return (size << 30) | 0x08a07c00u | (rng.below(2) << 22) | (rs << 16) | (rng.below(2) << 15) | (base << 5) | src();
            }
            case 2:
            case 3:
            case 4:
            case 5: {  // LDADD/LDCLR/LDEOR/LDSET/LDSMAX/LDSMIN/LDUMAX/LDUMIN, SWP
                const uint32_t op = rng.below(9);
                const uint32_t rt = rng.chance(10) ? 31 : dst();
                return (size << 30) | 0x38200000u | (rng.below(4) << 22) | (src() << 16) | (op << 12) | (base << 5) | rt;
            }
            case 6:  // LDAPR, or a read of the virtual counter
                if (rng.chance(20)) {
                    static const uint32_t counters[] = {0xd53be040u, 0xd53be0a0u, 0xd53be0c0u};  // CNTVCT, CNTPCTSS, CNTVCTSS
                    return rng.pick(counters) | dst();
                }
                return (size << 30) | 0x38bfc000u | (base << 5) | dst();
            default: {  // STLUR, LDAPUR, LDAPURS
                static const uint32_t opcs8[] = {0, 1, 2, 3}, opcs32[] = {0, 1, 2}, opcs64[] = {0, 1};
                const uint32_t opc = size == 3 ? rng.pick(opcs64) : size == 2 ? rng.pick(opcs32) : rng.pick(opcs8);
                return (size << 30) | 0x19000000u | (opc << 22) | (rng.below(512) << 12) | (base << 5) | (opc ? dst() : src());
            }
        }
    }

    // An atomic read-modify-write as compilers write it without LSE, and loops
    // that look like one (UserConfig::exclusive_loops_as_atomics):
    //     L: ldxr t, [base] ; op d, t, operand ; stxr s, d, [base] ; cbnz s, L
    void exclusive_loop(std::vector<uint32_t>& out) {
        const uint32_t size = rng.chance(75) ? 2 + rng.below(2) : rng.below(2), base = rng.chance(85) ? kBaseReg : 31;
        const uint32_t t = dst(), d = rng.chance(60) ? t : dst();
        uint32_t s = rng.chance(10) ? t : dst();
        while (s == d) s = dst();
        const uint32_t sf = (rng.chance(95) ? size == 3 : rng.below(2)) ? 0x80000000u : 0;
        uint32_t n = t, m = src();
        if (rng.chance(10)) std::swap(n, m);
        if (rng.chance(5)) n = src();
        if (rng.chance(5)) m = s;
        uint32_t op;
        switch (rng.below(5)) {
            case 0: op = sf | (rng.below(2) << 30) | 0x11000000u | (rng.below(2) << 22) | (rng.below(4096) << 10) | (t << 5) | d; break;  // ADD SUB
            case 1: {
                static const uint32_t opcs[] = {0x12000000u, 0x32000000u, 0x52000000u, 0x72000000u};
                op = sf | opcs[rng.chance(95) ? rng.below(3) : 3] | bitmask_imm(sf ? 1 : 0) | (t << 5) | d;
                break;
            }
            case 2: op = sf | (rng.below(2) << 30) | 0x0b000000u | (m << 16) | (n << 5) | d; break;                       // ADD SUB
            default: op = sf | (rng.below(rng.chance(95) ? 3 : 4) << 29) | 0x0a000000u | (rng.below(2) << 21) | (m << 16) | (n << 5) | d;  // AND ... EON
        }
        if ((op & 0x1e000000u) == 0x0a000000u && rng.chance(8)) op |= rng.below(3) << 22 | rng.below(32) << 10;           // shifted
        out.push_back((size << 30) | 0x085f7c00u | (rng.below(2) << 15) | (base << 5) | t);
        out.push_back(op);
        out.push_back((size << 30) | 0x08007c00u | (rng.below(2) << 15) | (s << 16) | (base << 5) | d);
        out.push_back((rng.chance(20) ? 0x80000000u : 0) | 0x35ffffa0u | s);
    }

    // An exclusive pair or an acquire/release access at [x28].
    void atomic(std::vector<uint32_t>& out) {
        if ((classes & 0x40) && (!(classes & 0x20) || rng.chance(50))) {
            out.push_back(lse());
            return;
        }
        const uint32_t size = 2 + rng.below(2);
        if (rng.chance(40)) {
            const bool load = rng.chance(50);
            out.push_back((size << 30) | 0x089ffc00u | ((load ? 1u : 0u) << 22) | (kBaseReg << 5) | (load ? dst() : src()));
            return;
        }
        if (rng.chance(60)) {
            exclusive_loop(out);
            return;
        }
        const uint32_t rt = dst();
        uint32_t rs = dst();
        if (rs == rt) rs = (rt + 1) % 23;
        out.push_back((size << 30) | 0x085f7c00u | (kBaseReg << 5) | rt);                                  // ldxr
        out.push_back(0x91000400u | (size == 3 ? 0u : 0u) | (rt << 5) | rt);                               // add xt, xt, #1
        out.push_back((size << 30) | 0x08007c00u | (rs << 16) | (kBaseReg << 5) | rt);                     // stxr ws, xt, [x28]
    }

    uint32_t fp() {
        const uint32_t type = rng.below(2);  // single, double
        switch (rng.below(14)) {
            case 0:
            case 1:
            case 2: {  // FMUL/FDIV/FADD/FSUB/FMAX/FMIN/FMAXNM/FMINNM/FNMUL
                return 0x1e200800u | (type << 22) | (vreg() << 16) | (rng.below(9) << 12) | (vreg() << 5) | vreg();
            }
            case 3: {  // FMOV/FABS/FNEG/FSQRT, FRINT*
                static const uint32_t ops[] = {0, 1, 2, 3, 8, 9, 10, 11, 12, 14, 15};
                return 0x1e204000u | (type << 22) | (rng.pick(ops) << 15) | (vreg() << 5) | vreg();
            }
            case 4:  // FCVT between single and double
                return 0x1e204000u | (type << 22) | ((type ? 4u : 5u) << 15) | (vreg() << 5) | vreg();
            case 5:  // FMADD/FMSUB/FNMADD/FNMSUB
                return 0x1f000000u | (type << 22) | (rng.below(2) << 21) | (vreg() << 16) | (rng.below(2) << 15) | (vreg() << 10) |
                       (vreg() << 5) | vreg();
            case 6: {  // FCMP/FCMPE, with a register or zero
                const uint32_t opc = rng.below(4);
                return 0x1e202000u | (type << 22) | (((opc & 1) ? 0 : vreg()) << 16) | (vreg() << 5) | (opc << 3);
            }
            case 7:  // FCSEL
                return 0x1e200c00u | (type << 22) | (vreg() << 16) | (cond() << 12) | (vreg() << 5) | vreg();
            case 8:  // FCCMP/FCCMPE
                return 0x1e200400u | (type << 22) | (vreg() << 16) | (cond() << 12) | (vreg() << 5) | (rng.below(2) << 4) | rng.below(16);
            case 9: {  // SCVTF/UCVTF
                return (rng.below(2) << 31) | 0x1e220000u | (type << 22) | (rng.below(2) << 16) | (src() << 5) | vreg();
            }
            case 10: {  // FCVT{N,P,M,Z}{S,U}, FCVTA{S,U}
                const uint32_t rmode = rng.below(4);
                const bool away = rmode == 0 && rng.chance(25);
                return (rng.below(2) << 31) | 0x1e200000u | (type << 22) | (rmode << 19) | ((away ? 4u : 0u) << 16) | (rng.below(2) << 16) |
                       (vreg() << 5) | dst();
            }
            case 11: {  // FMOV between general and FP registers
                const uint32_t wide = rng.below(2);
                const uint32_t to_fp = rng.below(2);
                return (wide << 31) | 0x1e260000u | (wide << 22) | (to_fp << 16) | ((to_fp ? src() : vreg()) << 5) | (to_fp ? vreg() : dst());
            }
            case 12:  // FMOV immediate
                return 0x1e201000u | (type << 22) | (rng.below(256) << 13) | vreg();
            default:  // scalar FABD/FACGT-free: plain FADD again with the same register twice
                return 0x1e202800u | (type << 22) | (vreg() << 16) | (vreg() << 5) | vreg();
        }
    }

    uint32_t simd() {
        const uint32_t q = rng.below(2);
        switch (rng.below(16)) {
            case 0:
            case 1: {  // integer three-same
                static const uint32_t ops[][2] = {{0, 0x10}, {1, 0x10}, {0, 0x13}, {1, 0x11}, {0, 0x06}, {1, 0x06}, {0, 0x0c},
                                                  {1, 0x0c}, {0, 0x0d}, {1, 0x0d}, {0, 0x17}, {0, 0x07}, {1, 0x07}, {0, 0x11}};
                const auto& op = ops[rng.below(static_cast<uint32_t>(std::size(ops)))];
                uint32_t size = rng.below(4);
                if (size == 3 && (op[1] == 0x13 || op[1] == 0x0c || op[1] == 0x0d || !q)) size = 2;
                return (q << 30) | (op[0] << 29) | 0x0e200400u | (size << 22) | (vreg() << 16) | (op[1] << 11) | (vreg() << 5) | vreg();
            }
            case 2:  // AND/BIC/ORR/ORN/EOR/BSL/BIT/BIF
                return (q << 30) | (rng.below(2) << 29) | 0x0e201c00u | (rng.below(4) << 22) | (vreg() << 16) | (vreg() << 5) | vreg();
            case 3:
            case 4:
            case 5: {  // floating-point three-same
                static const uint32_t ops[][3] = {{0, 0, 0x1a}, {0, 1, 0x1a}, {1, 0, 0x1b}, {1, 0, 0x1f}, {0, 0, 0x1e}, {0, 1, 0x1e},
                                                  {0, 0, 0x18}, {0, 1, 0x18}, {0, 0, 0x19}, {0, 1, 0x19}, {0, 0, 0x1c}, {1, 0, 0x1c},
                                                  {1, 1, 0x1c}, {1, 1, 0x1a}, {1, 0, 0x1a}, {1, 0, 0x1e}, {1, 1, 0x1e}};
                const auto& op = ops[rng.below(static_cast<uint32_t>(std::size(ops)))];
                const uint32_t sz = q ? rng.below(2) : 0;
                return (q << 30) | (op[0] << 29) | 0x0e200400u | (op[1] << 23) | (sz << 22) | (vreg() << 16) | (op[2] << 11) | (vreg() << 5) | vreg();
            }
            case 6: {  // floating-point two-register
                static const uint32_t ops[][3] = {{0, 1, 0x0f}, {1, 1, 0x0f}, {1, 1, 0x1f}, {0, 0, 0x1d}, {1, 0, 0x1d}, {0, 1, 0x1b},
                                                  {1, 1, 0x1b}, {0, 0, 0x18}, {0, 1, 0x18}, {0, 1, 0x19}, {1, 0, 0x19}, {0, 0, 0x1a}};
                const auto& op = ops[rng.below(static_cast<uint32_t>(std::size(ops)))];
                const uint32_t sz = q ? rng.below(2) : 0;
                return (q << 30) | (op[0] << 29) | 0x0e200800u | (op[1] << 23) | (sz << 22) | (op[2] << 12) | (vreg() << 5) | vreg();
            }
            case 7: {  // INS from general, UMOV, DUP general, DUP element, INS element
                static const uint32_t imm5s[] = {1, 3, 5, 7, 9, 11, 13, 15, 2, 6, 10, 14, 4, 12, 8, 24};
                const uint32_t imm5 = rng.pick(imm5s);
                switch (rng.below(5)) {
                    case 0: return 0x4e001c00u | (imm5 << 16) | (src() << 5) | vreg();
                    case 1: {
                        // UMOV w (8/16/32-bit elements) or x (64-bit).
                        const bool x = (imm5 & 0xf) == 8;
                        return ((x ? 1u : 0u) << 30) | 0x0e003c00u | (imm5 << 16) | (vreg() << 5) | dst();
                    }
                    case 2: return (((imm5 & 0xf) == 8 ? 1u : q) << 30) | 0x0e000c00u | (imm5 << 16) | (src() << 5) | vreg();
                    case 3: return (((imm5 & 0xf) == 8 ? 1u : q) << 30) | 0x0e000400u | (imm5 << 16) | (vreg() << 5) | vreg();
                    default: {
                        // The source index uses the same element size (imm4 holds it above the size bit).
                        const uint32_t low = imm5 & (~imm5 + 1);
                        const uint32_t imm4 = (rng.below(16) & ~(low - 1)) & 0xf;
                        return 0x6e000400u | (imm5 << 16) | (imm4 << 11) | (vreg() << 5) | vreg();
                    }
                }
            }
            case 8: {  // FMUL / FMLA / FMLS by element (single)
                static const uint32_t ops[] = {0x9, 0x1, 0x5};
                const uint32_t index = rng.below(4);
                return (q << 30) | 0x0f800000u | ((index & 1) << 21) | (rng.below(16) << 16) | (rng.pick(ops) << 12) | ((index >> 1) << 11) |
                       (vreg() << 5) | vreg();
            }
            case 9: {  // REV64, NEG, ABS, NOT, CNT
                static const uint32_t ops[][3] = {{0, 0x00, 1}, {1, 0x0b, 1}, {0, 0x0b, 1}, {1, 0x05, 0}, {0, 0x05, 0}};
                const auto& op = ops[rng.below(static_cast<uint32_t>(std::size(ops)))];
                uint32_t size = op[2] ? rng.below(op[1] == 0 ? 3 : (q ? 4 : 3)) : 0;
                return (q << 30) | (op[0] << 29) | 0x0e200800u | (size << 22) | (op[1] << 12) | (vreg() << 5) | vreg();
            }
            case 10: {  // SHL, SSHR, USHR
                const uint32_t esize_log = rng.below(q ? 4 : 3);  // 8,16,32,64
                const uint32_t esize = 8u << esize_log;
                const bool left = rng.chance(34);
                const uint32_t shift = left ? rng.below(esize) : 1 + rng.below(esize);
                const uint32_t immhb = left ? (esize + shift) : (2 * esize - shift);
                return (q << 30) | ((left ? 0 : rng.below(2)) << 29) | 0x0f000400u | (immhb << 16) | ((left ? 0x0au : 0x00u) << 11) | (vreg() << 5) | vreg();
            }
            case 11: {  // UZP1/TRN1/ZIP1/UZP2/TRN2/ZIP2
                static const uint32_t ops[] = {1, 2, 3, 5, 6, 7};
                return (q << 30) | 0x0e000800u | (rng.below(q ? 4 : 3) << 22) | (vreg() << 16) | (rng.pick(ops) << 12) | (vreg() << 5) | vreg();
            }
            case 12:  // EXT
                return (q << 30) | 0x2e000000u | (vreg() << 16) | (rng.below(q ? 16 : 8) << 11) | (vreg() << 5) | vreg();
            case 13: {  // scalar pairwise FADDP, FMAXP, FMINP
                static const uint32_t ops[][2] = {{0, 0x0d}, {0, 0x0f}, {1, 0x0f}};
                const auto& op = ops[rng.below(3)];
                return 0x7e300800u | (op[0] << 23) | (rng.below(2) << 22) | (op[1] << 12) | (vreg() << 5) | vreg();
            }
            case 14: {  // XTN, UXTL/SXTL (shift 0)
                if (rng.chance(50)) return 0x0e212800u | (rng.below(3) << 22) | (vreg() << 5) | vreg();
                static const uint32_t immh[] = {1, 2, 4};
                return (rng.below(2) << 29) | 0x0f00a400u | (rng.pick(immh) << 19) | (vreg() << 5) | vreg();
            }
            default: {  // ADDV / UMAXV-free: MOVI of bytes
                return (q << 30) | 0x0f00e400u | (rng.below(8) << 16) | (rng.below(32) << 5) | vreg();
            }
        }
    }

    // A forward branch from `at` (the svc at `count` is the furthest target).
    uint32_t branch(uint32_t at, std::vector<uint32_t>& extra) {
        const uint32_t distance = 1 + rng.below(std::min<uint32_t>(count - at, 8));
        switch (rng.below(9)) {
            case 0:
            case 1:
            case 2: targeted[at + distance] = true; return 0x54000000u | (distance << 5) | cond();
            case 3:
            case 4: targeted[at + distance] = true; return (rng.below(2) << 31) | 0x34000000u | (rng.below(2) << 24) | (distance << 5) | src_no31();
            case 5:
            case 6: {
                const uint32_t bit = rng.below(64);
                targeted[at + distance] = true;
                return ((bit >> 5) << 31) | 0x36000000u | (rng.below(2) << 24) | ((bit & 31) << 19) | (distance << 5) | src_no31();
            }
            case 7: targeted[at + distance] = true; return (rng.below(2) << 31) | 0x14000000u | distance;  // B / BL
            default:
                // An indirect branch: adr x17, target ; br x17 (or blr / ret x17).
                // Nothing may land on the branch itself: x17 could then hold its own address.
                if (at + 2 > count || targeted[at + 1]) {
                    targeted[at + distance] = true;
                    return 0x14000000u | distance;
                }
                {
                    const uint32_t d = std::max<uint32_t>(distance, 2);
                    const uint32_t target = std::min(at + d, count) - at;
                    targeted[at + target] = true;
                    extra.push_back(0xd61f0220u | (rng.below(3) << 21));  // br/blr/ret x17
                    return 0x10000011u | (target << 5);
                }
        }
    }

    // A call of a small function placed inline:
    //     bl F ; b END ; F: ... ; ret ; END:
    // or with blr, with a nested call, or returning to END by another register
    // (a return that matches no call). Appends to `out`, which starts at `at`.
    void call_pattern(std::vector<uint32_t>& out, int depth) {
        std::vector<uint32_t> body;
        const uint32_t length = 1 + rng.below(5);
        bool nested = false;
        for (uint32_t i = 0; i < length; ++i) {
            if (depth < 2 && rng.chance(20)) {
                // A function that calls keeps its return address on the stack.
                if (!nested) body.insert(body.begin(), 0xf81f0ffeu);  // str x30, [sp, #-16]!
                nested = true;
                call_pattern(body, depth + 1);
                continue;
            }
            const uint32_t roll = rng.below(10);
            body.push_back(roll < 6 ? integer() : roll < 8 ? memory() : fp());
        }
        if (nested) body.push_back(0xf84107feu);  // ldr x30, [sp], #16
        const bool mismatch = rng.chance(15);
        if (mismatch) {
            body.push_back(0x10000051u);  // adr x17, .+8 (END)
            body.push_back(0xd65f0220u);  // ret x17
        } else {
            body.push_back(0xd65f03c0u);  // ret
        }
        const uint32_t n = static_cast<uint32_t>(body.size());
        if (rng.chance(25)) {
            out.push_back(0x10000070u);        // adr x16, .+12 (F)
            out.push_back(0xd63f0200u);        // blr x16
        } else {
            out.push_back(0x94000002u);        // bl .+8 (F)
        }
        out.push_back(0x14000000u | (n + 1));  // b END
        out.insert(out.end(), body.begin(), body.end());
    }

    // What compilers make of comparisons (class flags, only when asked for):
    // the flags are set, read by a branch or by selects, or not at all, and
    // soon set again on every path. That is what UserConfig::omit_dead_flags
    // looks for; the other classes rarely make it.
    uint32_t flag_setter() {
        const uint32_t sf = rng.below(2);
        switch (rng.below(10)) {
            case 0:  // ADDS/SUBS immediate, often a comparison
                return (sf << 31) | (rng.below(2) << 30) | 0x31000000u | (rng.below(2) << 22) | (rng.below(rng.chance(50) ? 3 : 4096) << 10) |
                       (src_no31() << 5) | (rng.chance(60) ? 31 : dst());
            case 1:
            case 2:  // ADDS/SUBS shifted register
                return (sf << 31) | (rng.below(2) << 30) | 0x2b000000u | (rng.below(3) << 22) | (src() << 16) |
                       ((rng.chance(60) ? 0 : rng.below(sf ? 64 : 32)) << 10) | (src() << 5) | (rng.chance(60) ? 31 : dst());
            case 3:  // ADDS/SUBS extended register
                return (sf << 31) | (rng.below(2) << 30) | 0x2b200000u | (src_no31() << 16) | (rng.below(8) << 13) | (rng.below(5) << 10) |
                       (src_no31() << 5) | (rng.chance(60) ? 31 : dst());
            case 4:  // ANDS/BICS
                return (sf << 31) | 0x6a000000u | (rng.below(4) << 22) | (rng.below(2) << 21) | (src() << 16) |
                       (rng.below(sf ? 64 : 32) << 10) | (src() << 5) | (rng.chance(60) ? 31 : dst());
            case 5:  // ANDS immediate
                return (sf << 31) | 0x72000000u | bitmask_imm(sf) | (src() << 5) | (rng.chance(60) ? 31 : dst());
            case 6:  // ADCS/SBCS
                return (sf << 31) | (rng.below(2) << 30) | 0x3a000000u | (src() << 16) | (src() << 5) | dst();
            default: {  // FCMP/FCMPE, now and then with itself
                const uint32_t opc = rng.below(4), n = vreg();
                return 0x1e202000u | (rng.below(2) << 22) | (((opc & 1) ? 0 : rng.chance(15) ? n : vreg()) << 16) | (n << 5) | (opc << 3);
            }
        }
    }
    uint32_t flag_neutral() {
        switch (rng.below(6)) {
            case 0: return memory();
            case 1: return 0xaa0003e0u | (src() << 16) | dst();                                                     // MOV
            case 2: return 0x8b000000u | (rng.below(2) << 30) | (src() << 16) | (rng.below(64) << 10) | (src() << 5) | dst();  // ADD/SUB
            case 3: return 0x1e204000u | (rng.below(2) << 22) | (vreg() << 5) | vreg();                             // FMOV
            case 4: return 0x1e602800u | (vreg() << 16) | (vreg() << 5) | vreg();                                   // FADD
            default: return 0xd2800000u | (rng.below(4) << 5) | dst();                                              // MOVZ, often 0
        }
    }
    std::vector<uint32_t> flag_pattern() {
        std::vector<uint32_t> words{flag_setter()};
        const auto neutrals = [&](uint32_t most) {
            for (uint32_t i = rng.below(most + 1); i > 0; --i) words.push_back(flag_neutral());
        };
        const auto select = [&] {
            return (rng.below(2) << 31) | (rng.below(2) << 30) | 0x1a800000u | (src() << 16) | (cond() << 12) | (rng.below(2) << 10) | (src() << 5) | dst();
        };
        if (rng.chance(15)) {  // ADDS/SUBS, then ANDS with all ones: the same value, other flags
            const uint32_t sf = rng.below(2) << 31, r = 1 + rng.below(7), ones = 8 + rng.below(8);
            words.back() = 0x92800000u | ones;  // MOVN
            words.push_back(sf | (rng.below(2) << 30) | 0x2b000000u | (src() << 16) | (src() << 5) | r);
            words.push_back((rng.chance(80) ? sf : rng.below(2) << 31) | 0x6a000000u | (ones << 16) | (r << 5) | (rng.chance(50) ? 31 : dst()));
        }
        if (rng.chance(30)) neutrals(2);
        if (rng.chance(12))  // CCMP/CCMN immediate
            words.push_back((rng.below(2) << 31) | (rng.below(2) << 30) | 0x3a400800u | (rng.below(32) << 16) | (cond() << 12) | (src() << 5) | rng.below(16));
        if (rng.chance(45))
            for (uint32_t i = 1 + rng.below(3); i > 0; --i) words.push_back(select());
        if (rng.chance(65)) {
            const size_t branch = words.size();
            const uint32_t condition = cond();
            words.push_back(0);
            neutrals(2);
            if (rng.chance(85)) words.push_back(rng.chance(15) ? select() : flag_setter());
            words[branch] = 0x54000000u | (static_cast<uint32_t>(words.size() - branch) << 5) | condition;
        }
        neutrals(2);
        if (rng.chance(90)) words.push_back(flag_setter());
        return words;
    }

    // Scalar and vector code on a handful of registers, as compilers write it:
    // copies whose source is used again, lanes that are taken out, put back and
    // overwritten, scalars loaded, computed and stored (class lanes).
    uint32_t lanes() {
        const auto v = [&] { return rng.below(5); };
        const uint32_t d = v(), n = v(), m = v(), a = v(), q = rng.below(2) << 30;
        const uint32_t sz = rng.below(3) == 0 ? 1 : 0;       // S or D
        const uint32_t vq = sz ? 1u << 30 : q;                // vectors of D are 128 bits
        const uint32_t type = sz << 22, dn = (n << 5) | d, dnm = (m << 16) | dn;
        const uint32_t base = (rng.chance(6) ? kDeviceReg : kBaseReg) << 5;
        const uint32_t index = rng.below(sz ? 2 : 4), other = rng.below(sz ? 2 : 4);
        const uint32_t imm5 = sz ? (index << 4) | 8 : (index << 3) | 4;
        const uint32_t by_element = type | (sz ? index << 11 : ((index & 1) << 21) | ((index >> 1) << 11)) | dnm;
        // Ordinary numbers to start with and now and then, or all results would
        // soon be infinite or NaN: FMOV vector, immediate.
        if (code.size() < 5 || rng.chance(40))
            return (sz ? 0x6f00f400u : 0x0f00f400u | q) | (rng.below(8) << 16) | (rng.below(32) << 5) | (code.size() < 5 ? static_cast<uint32_t>(code.size()) : d);
        switch (rng.below(28)) {
            case 0:
            case 1:
            case 2: return 0x1e200800u | type | (rng.below(4) << 12) | dnm;                            // FMUL FDIV FADD FSUB
            case 3: return 0x1e204000u | type | (rng.below(4) << 15) | dn;                             // FMOV FABS FNEG FSQRT
            case 4: return sz ? 0x1e624000u | dn : 0x1e22c000u | dn;                                   // FCVT
            case 5:
            case 6: return 0x1f000000u | type | (rng.below(2) << 21) | (rng.below(2) << 15) | (a << 10) | dnm;  // FMADD...
            case 7:
            case 8:
            case 9: {  // LDR STR
                const uint32_t load = rng.below(2) << 22;
                if (rng.chance(25)) return 0x3d800000u | load | (rng.below(48) << 10) | base | d;
                return (sz ? 0xfd000000u : 0xbd000000u) | load | (rng.below(48) << 10) | base | d;
            }
            case 10: return (sz << 30) | 0x2d000000u | (rng.below(2) << 22) | (rng.below(16) << 15) | (((d + 1) % 5) << 10) | base | d;  // LDP STP
            case 11:
            case 12: return 0x0ea01c00u | (rng.chance(80) ? 1u << 30 : 0) | (n << 16) | dn;            // MOV
            case 13:
            case 14: {
                static const uint32_t ops[] = {0x0e20d400, 0x0ea0d400, 0x2e20dc00, 0x0e20cc00, 0x0e20cc00, 0x0ea0cc00, 0x2e20fc00, 0x2e20d400};
                return rng.pick(ops) | vq | type | dnm;                                                // FADD FSUB FMUL FMLA FMLS FDIV FADDP
            }
            case 15: {
                static const uint32_t ops[] = {0x0f809000, 0x0f801000, 0x0f805000};
                return rng.pick(ops) | (rng.chance(40) ? 0x50000000u : vq) | by_element;               // FMUL FMLA FMLS by element
            }
            case 16: return 0x6e000400u | (imm5 << 16) | (other << (sz ? 14 : 13)) | dn;                // INS element
            case 17: return (rng.chance(50) ? 0x5e000400u : 0x0e000400u | vq) | (imm5 << 16) | dn;     // DUP element
            case 26: {  // FRECPE FRSQRTE, scalar and vector
                static const uint32_t ops[] = {0x5ea1d800, 0x0ea1d800, 0x7ea1d800, 0x2ea1d800};
                const uint32_t op = rng.pick(ops);
                return op | (op & 0x50000000u ? 0 : vq) | type | dn;
            }
            case 27: {  // FRECPS FRSQRTS
                static const uint32_t ops[] = {0x5e20fc00, 0x0e20fc00, 0x5ea0fc00, 0x0ea0fc00};
                const uint32_t op = rng.pick(ops);
                return op | (op & 0x50000000u ? 0 : vq) | type | dnm;
            }
            case 18:
                switch (rng.below(3)) {
                    case 0: return 0x4e001c00u | (imm5 << 16) | (src() << 5) | d;                      // INS general
                    case 1: return 0x0e003c00u | (sz << 30) | (imm5 << 16) | (n << 5) | dst();         // UMOV
                    default: return 0x0e000c00u | vq | (imm5 << 16) | (src() << 5) | d;                // DUP general
                }
            case 19: return (sz ? 0x9e670000u : 0x1e270000u) | (src() << 5) | d;                       // FMOV from general
            case 20: return (sz ? 0x9e660000u : 0x1e260000u) | (n << 5) | dst();                       // FMOV to general
            case 21: return (sz ? 0x0d008400u | (index << 30) : 0x0d008000u | ((index >> 1) << 30) | ((index & 1) << 12)) |
                            (rng.below(2) << 22) | base | d;                                           // LD1 ST1 lane
            case 22: return (rng.chance(50) ? 0x0e003800u : 0x0e007800u) | vq | ((sz ? 3 : rng.below(3)) << 22) | dnm;  // ZIP
            case 23: {
                static const uint32_t ops[] = {0x0e208400, 0x2e208400, 0x0e201c00, 0x0ea01c00, 0x2e201c00, 0x0e209c00, 0x2e208c00, 0x0e203400};
                const uint32_t op = rng.pick(ops);                                                     // ADD SUB AND ORR EOR MUL CMEQ CMGT
                if ((op & 0xfc00) == 0x1c00) return op | q | dnm;
                return op | q | (rng.below(3) << 22) | dnm;
            }
            case 24: return (rng.chance(50) ? 0x0f005400u : 0x2f000400u) | vq | ((sz ? 64 + rng.below(64) : 32 + rng.below(32)) << 16) | dn;  // SHL USHR
            default:
                return rng.chance(50) ? 0x1e202000u | type | (m << 16) | (n << 5)                      // FCMP
                                      : 0x1e200c00u | type | (rng.below(14) << 12) | dnm;              // FCSEL
        }
    }

    // The instructions of UserConfig::inline_slow_forms on a few registers, and
    // some that make floating-point numbers of their results again.
    uint32_t forms() {
        const uint32_t d = rng.below(6), n = rng.below(6), m = rng.below(6);
        const uint32_t dn = (n << 5) | d;
        const uint32_t size = rng.below(2) << 22;                          // S or D
        const uint32_t vector = size ? 1u << 30 : rng.below(2) << 30;      // .2d, .2s or .4s
        const uint32_t scalar = 0x50000000u;
        switch (rng.below(12)) {
            case 0:
            case 1:  // FRINTA
                return (rng.chance(75) ? 0x2e218800u | vector : 0x1e264000u) | size | dn;
            case 2:
            case 3:
            case 4: {  // FCVTAS, FCVTAU
                const uint32_t u = rng.below(2);
                if (rng.chance(40)) return 0x1e240000u | (u << 16) | (rng.below(2) << 31) | size | (n << 5) | dst();
                return 0x0e21c800u | (u << 29) | (rng.chance(75) ? vector : scalar) | size | dn;
            }
            case 5:
            case 6:  // FRECPE, FRSQRTE
                if (estimates) return 0x0ea1d800u | (rng.below(2) << 29) | (rng.chance(85) ? vector : scalar) | size | dn;
                [[fallthrough]];
            case 7: {  // UQXTN, UQSHRN, UQRSHRN (and their "2")
                const uint32_t to = 8u << rng.below(3);
                const uint32_t form = rng.chance(75) ? rng.below(2) << 30 : scalar;
                if (rng.chance(40)) return 0x2e214800u | form | ((to / 16) << 22) | dn;
                return 0x2f009400u | (rng.below(2) << 11) | form | ((2 * to - 1 - rng.below(to)) << 16) | dn;
            }
            case 8: {  // UMAXV, UMINV, SMAXV, SMINV
                const uint32_t bits = rng.below(3);
                return 0x0e30a800u | (rng.below(2) << 29) | (rng.below(2) << 16) | (bits << 22) | (bits == 2 ? 1u << 30 : rng.below(2) << 30) | dn;
            }
            case 9: return 0x0e21d800u | (rng.below(2) << 29) | vector | size | dn;                // SCVTF, UCVTF
            case 10: return 0x6e000000u | (m << 16) | ((4 * rng.below(4)) << 11) | dn;             // EXT
            default: return (rng.chance(50) ? 0x4e803800u : 0x4ec03800u) | (rng.below(2) << 14) | (m << 16) | dn;  // ZIP1, ZIP2
        }
    }
    // LD1 to LD4 and ST1 to ST4 (multiple structures), at any address: after an
    // ADD, or on the drifting pointer with write-back.
    void structures() {
        static const uint32_t opcodes[] = {0, 0, 0, 4, 4, 8, 8, 8, 2, 6, 7, 10};  // 4, 3 and 2 registers interleaved; LD1/ST1
        const uint32_t opcode = rng.pick(opcodes), size = rng.below(4);
        const uint32_t q = size == 3 && opcode != 2 && opcode != 6 && opcode != 7 && opcode != 10 ? 1 : rng.below(2);
        const uint32_t word = 0x0c000000u | (q << 30) | (rng.below(2) << 22) | (opcode << 12) | (size << 10) | vreg();
        if (rng.chance(30)) {  // on x25, by the size of the access or by x24
            code.push_back(word | 0x00800000u | ((rng.chance(70) ? 31 : kIndexReg) << 16) | (kDriftReg << 5));
            return;
        }
        const uint32_t base = rng.chance(12) ? 31 : rng.chance(15) ? kDeviceReg : kBaseReg;
        if (rng.chance(80)) {
            code.push_back(0x91000000u | (rng.below(320) << 10) | (base << 5) | kAddressReg);  // add x26, base, #n
            code.push_back(word | (kAddressReg << 5));
        } else {
            code.push_back(word | (base << 5));
        }
    }

    void generate() {
        code.clear();
        estimates = (classes & 0x200) && rng.chance(50);
        targeted.assign(count + 16, false);
        const bool loop = rng.chance(35) && count > 12;
        const uint32_t loop_start = loop ? 1 + rng.below(count / 3) : 0;
        const uint32_t loop_end = loop ? loop_start + 4 + rng.below(count - loop_start - 6) : 0;
        if (loop) code.push_back(0xd2800000u | ((2 + rng.below(3)) << 5) | kLoopReg);  // mov x23, #n
        if (loop) targeted[loop_start] = true;
        while (code.size() < count) {
            const uint32_t at = static_cast<uint32_t>(code.size());
            if (loop && at == loop_end) {
                // subs x23, x23, #1 ; b.ne loop_start
                code.push_back(0xf1000400u | (kLoopReg << 5) | kLoopReg);
                const int32_t back = static_cast<int32_t>(loop_start) - static_cast<int32_t>(code.size());
                code.push_back(0x54000001u | ((static_cast<uint32_t>(back) & 0x7ffff) << 5));
                continue;
            }
            if ((classes & 0x80) && rng.chance(70)) {
                const auto words = flag_pattern();
                if (at + words.size() < count && (!loop || at > loop_end + 1 || at + words.size() < loop_end)) {
                    targeted[at + words.size()] = true;
                    for (size_t i = 1; i < words.size(); ++i) targeted[at + i] = true;
                    code.insert(code.end(), words.begin(), words.end());
                    continue;
                }
            }
            if ((classes & 0x100) && (at < 5 || rng.chance(90))) {
                if (rng.chance(12) && at + 5 < count && (!loop || at > loop_end + 1 || at + 5 < loop_end)) {
                    // A sum in a register of its own (MOV and FMLA, by vector or by
                    // element), its addend read again, a factor perhaps not.
                    const uint32_t d = rng.below(5), addend = (d + 1 + rng.below(4)) % 5, n = (d + 1 + rng.below(4)) % 5, m = (d + 1 + rng.below(4)) % 5;
                    code.push_back(0x4ea01c00u | (addend << 16) | (addend << 5) | d);
                    code.push_back((rng.chance(50) ? 0x4e20cc00u : 0x4f801000u | (rng.below(2) << 21) | (rng.below(2) << 11)) | (m << 16) | (n << 5) | d);
                    const uint32_t factor = rng.chance(50) ? n : m;
                    if (factor != addend) {
                        code.push_back(0x4e20d400u | (addend << 16) | (d << 5) | addend);  // FADD
                        code.push_back(0x4f00f400u | (rng.below(8) << 16) | (rng.below(32) << 5) | factor);
                    }
                    continue;
                }
                code.push_back(lanes());
                continue;
            }
            if ((classes & 0x200) && rng.chance(75)) {
                code.push_back(forms());
                continue;
            }
            if ((classes & 0x400) && rng.chance(60) && !(loop && at + 2 >= loop_end && at <= loop_end + 1)) {
                structures();
                continue;
            }
            uint32_t kind;
            do {
                const uint32_t roll = rng.below(100);
                kind = roll < 40 ? 0 : roll < 60 ? 1 : roll < 70 ? 2 : roll < 82 ? 3 : roll < 96 ? 4 : 5;
            } while (!(classes & (kind == 5 ? 0x60u : 1u << kind)));
            // Nothing may be skipped into or out of the loop's closing pair.
            const bool near_loop_end = loop && at < loop_end && at + 9 >= loop_end;
            switch (kind) {
                case 0: code.push_back(integer()); break;
                case 1: code.push_back(memory()); break;
                case 2: {
                    if (near_loop_end || at + 2 >= count) {
                        code.push_back(integer());
                        break;
                    }
                    // Calls: where the whole pattern fits before the loop's end or after it.
                    if (rng.chance(35) && at + 40 < count && (!loop || at > loop_end + 1 || at + 40 < loop_end) && !targeted[at + 1]) {
                        std::vector<uint32_t> words;
                        call_pattern(words, 0);
                        // No earlier branch may land inside: a return without its call
                        // goes back to an older call's return address, possibly for ever.
                        bool entered = false;
                        for (size_t i = 1; i < words.size(); ++i) entered |= targeted[at + i];
                        if (words.size() <= 36 && !entered) {
                            for (size_t i = 0; i < words.size(); ++i) targeted[at + i] = true;
                            targeted[at + words.size()] = true;
                            code.insert(code.end(), words.begin(), words.end());
                            break;
                        }
                    }
                    std::vector<uint32_t> extra;
                    const uint32_t word = branch(at, extra);
                    code.push_back(word);
                    for (uint32_t e : extra) code.push_back(e);
                    break;
                }
                case 3: code.push_back(fp()); break;
                case 4: code.push_back(simd()); break;
                default:
                    if (near_loop_end || at + 4 >= count) code.push_back(integer());
                    else atomic(code);
                    break;
            }
        }
        code.resize(count);
        if (loop && loop_end + 1 < count) {
            // Restore the closing pair if the resize or a multi-word item displaced it.
            code[loop_end] = 0xf1000400u | (kLoopReg << 5) | kLoopReg;
            const int32_t back = static_cast<int32_t>(loop_start) - static_cast<int32_t>(loop_end + 1);
            code[loop_end + 1] = 0x54000001u | ((static_cast<uint32_t>(back) & 0x7ffff) << 5);
        }
        code.push_back(0xd4000001u);  // svc #0
        code.push_back(0xd4200000u);  // brk #0
    }
};

// --- execution -------------------------------------------------------------------

class Env final : public Dynarmic::A64::UserCallbacks {
public:
    Dynarmic::A64::Jit* jit = nullptr;
    bool faulted = false;
    uint32_t exception = 0;
    uint64_t device = 0;  // a hash of the writes to the unmapped range
    uint64_t interpreted = 0, atomic_callbacks = 0;  // FUZZ_STATS
    // Exclusive stores to the unmapped range: whether the expected value they
    // were given is the value a load from there returns.
    uint64_t device_exclusive_matched = 0, device_exclusive_mismatched = 0;

    static bool in_device(uint64_t vaddr, size_t size) { return vaddr >= kDevice && vaddr + size <= kDevice + kDeviceSize; }
    static uint64_t mix(uint64_t x) {
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccdull;
        x ^= x >> 33;
        return x;
    }

    std::optional<uint32_t> MemoryReadCode(uint64_t vaddr) override {
        // (Without a sum that wraps: ~0 is no code either.)
        if (vaddr < kCode || vaddr - kCode > kCodeSize - 4) return std::nullopt;
        return *reinterpret_cast<uint32_t*>(vaddr);
    }
    template <class T>
    T read(uint64_t vaddr) {
        vaddr &= 0x00ffffffffffffffull;
        T value{};
        if (in_device(vaddr, sizeof(T))) {
            const uint64_t words[2] = {mix(vaddr), mix(vaddr + 8)};
            std::memcpy(&value, words, sizeof(T));
            return value;
        }
        if (vaddr < kArena || vaddr + sizeof(T) > kArena + kArenaSize) {
            fault();
            return value;
        }
        std::memcpy(&value, reinterpret_cast<void*>(vaddr), sizeof(T));
        return value;
    }
    template <class T>
    void write(uint64_t vaddr, const T& value) {
        vaddr &= 0x00ffffffffffffffull;
        if (in_device(vaddr, sizeof(T))) {
            uint64_t words[2] = {};
            std::memcpy(words, &value, sizeof(T));
            device = mix(device ^ vaddr) ^ mix(words[0] + sizeof(T)) ^ mix(words[1] + 1);
            return;
        }
        if (vaddr < kArena || vaddr + sizeof(T) > kArena + kArenaSize) {
            fault();
            return;
        }
        std::memcpy(reinterpret_cast<void*>(vaddr), &value, sizeof(T));
    }
    void fault() {
        faulted = true;
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined2);
    }
    uint8_t MemoryRead8(uint64_t a) override { return read<uint8_t>(a); }
    uint16_t MemoryRead16(uint64_t a) override { return read<uint16_t>(a); }
    uint32_t MemoryRead32(uint64_t a) override { return read<uint32_t>(a); }
    uint64_t MemoryRead64(uint64_t a) override { return read<uint64_t>(a); }
    Dynarmic::A64::Vector MemoryRead128(uint64_t a) override { return read<Dynarmic::A64::Vector>(a); }
    void MemoryWrite8(uint64_t a, uint8_t v) override { write(a, v); }
    void MemoryWrite16(uint64_t a, uint16_t v) override { write(a, v); }
    void MemoryWrite32(uint64_t a, uint32_t v) override { write(a, v); }
    void MemoryWrite64(uint64_t a, uint64_t v) override { write(a, v); }
    void MemoryWrite128(uint64_t a, Dynarmic::A64::Vector v) override { write(a, v); }
    template <class T>
    bool exclusive(uint64_t vaddr, T value, T expected) {
        vaddr &= 0x00ffffffffffffffull;
        if (in_device(vaddr, sizeof(T))) {
            const T current = read<T>(vaddr);
            if (std::memcmp(&current, &expected, sizeof(T)) != 0) {
                ++device_exclusive_mismatched;
                return false;
            }
            ++device_exclusive_matched;
            write(vaddr, value);
            return true;
        }
        if (vaddr < kArena || vaddr + sizeof(T) > kArena + kArenaSize) {
            fault();
            return false;
        }
        T current;
        std::memcpy(&current, reinterpret_cast<void*>(vaddr), sizeof(T));
        if (std::memcmp(&current, &expected, sizeof(T)) != 0) return false;
        std::memcpy(reinterpret_cast<void*>(vaddr), &value, sizeof(T));
        return true;
    }
    bool MemoryWriteExclusive8(uint64_t a, uint8_t v, uint8_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive16(uint64_t a, uint16_t v, uint16_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive32(uint64_t a, uint32_t v, uint32_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive64(uint64_t a, uint64_t v, uint64_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive128(uint64_t a, Dynarmic::A64::Vector v, Dynarmic::A64::Vector e) override { return exclusive(a, v, e); }

    // --- the LSE atomics and RCPC accesses, as a model -------------------------
    static uint64_t mask(unsigned bytes) { return bytes == 8 ? ~0ull : (1ull << (bytes * 8)) - 1; }
    static int64_t sign(uint64_t v, unsigned bytes) { return static_cast<int64_t>(v << (64 - bytes * 8)) >> (64 - bytes * 8); }
    uint64_t load(uint64_t vaddr, unsigned bytes) {
        switch (bytes) {
            case 1: return read<uint8_t>(vaddr);
            case 2: return read<uint16_t>(vaddr);
            case 4: return read<uint32_t>(vaddr);
            default: return read<uint64_t>(vaddr);
        }
    }
    void store(uint64_t vaddr, unsigned bytes, uint64_t value) {
        switch (bytes) {
            case 1: write(vaddr, static_cast<uint8_t>(value)); break;
            case 2: write(vaddr, static_cast<uint16_t>(value)); break;
            case 4: write(vaddr, static_cast<uint32_t>(value)); break;
            default: write(vaddr, value); break;
        }
    }
    uint64_t compare_swap(uint64_t vaddr, uint64_t expected, uint64_t desired, unsigned bytes) {
        const uint64_t old = load(vaddr, bytes);
        if (faulted) return 0;
        if (old == (expected & mask(bytes))) store(vaddr, bytes, desired & mask(bytes));
        return old;
    }
    // `op`: 0 swap, 1 add, 2 clear, 3 eor, 4 set, 5 smax, 6 smin, 7 umax, 8 umin.
    uint64_t fetch_op(uint64_t vaddr, uint64_t operand, unsigned op, unsigned bytes) {
        operand &= mask(bytes);
        const uint64_t old = load(vaddr, bytes);
        if (faulted) return 0;
        uint64_t value = operand;
        switch (op) {
            case 0: break;
            case 1: value = old + operand; break;
            case 2: value = old & ~operand; break;
            case 3: value = old ^ operand; break;
            case 4: value = old | operand; break;
            case 5: value = sign(old, bytes) > sign(operand, bytes) ? old : operand; break;
            case 6: value = sign(old, bytes) < sign(operand, bytes) ? old : operand; break;
            case 7: value = old > operand ? old : operand; break;
            default: value = old < operand ? old : operand; break;
        }
        store(vaddr, bytes, value & mask(bytes));
        return old;
    }
#ifdef JITFUZZ_HAS_LSE
    uint64_t MemoryAtomicCompareSwap8(uint64_t a, uint64_t e, uint64_t d) override { return ++atomic_callbacks, compare_swap(a, e, d, 1); }
    uint64_t MemoryAtomicCompareSwap16(uint64_t a, uint64_t e, uint64_t d) override { return ++atomic_callbacks, compare_swap(a, e, d, 2); }
    uint64_t MemoryAtomicCompareSwap32(uint64_t a, uint64_t e, uint64_t d) override { return ++atomic_callbacks, compare_swap(a, e, d, 4); }
    uint64_t MemoryAtomicCompareSwap64(uint64_t a, uint64_t e, uint64_t d) override { return ++atomic_callbacks, compare_swap(a, e, d, 8); }
    uint64_t MemoryAtomicFetchOp(uint64_t a, uint64_t operand, uint32_t kind) override {
        ++atomic_callbacks;
        return fetch_op(a, operand, kind & 15, 1u << ((kind >> 4) & 3));
    }
#endif
    // Executes the instruction at `pc` if it is one of them (the pc is not changed).
    bool interpret(uint64_t pc) {
        if (pc < kCode || pc + 4 > kCode + kCodeSize) return false;
        const uint32_t insn = *reinterpret_cast<uint32_t*>(pc);
        ++interpreted;
        const auto x = [this](uint32_t r) { return r == 31 ? 0 : jit->GetRegister(r); };
        const auto xsp = [this](uint32_t r) { return r == 31 ? jit->GetSP() : jit->GetRegister(r); };
        const auto set = [this](uint32_t r, uint64_t v) {
            if (r != 31) jit->SetRegister(r, v);
        };
        const unsigned bytes = 1u << (insn >> 30);
        const uint32_t rs = (insn >> 16) & 31, rn = (insn >> 5) & 31, rt = insn & 31;
        if ((insn & ~31u) == 0xd53be040u || (insn & ~31u) == 0xd53be0a0u || (insn & ~31u) == 0xd53be0c0u) {  // MRS of a counter
            set(rt, GetCNTPCT());
            return true;
        }
        if ((insn & 0x3fa07c00u) == 0x08a07c00u) {  // CAS
            set(rs, compare_swap(xsp(rn), x(rs), x(rt), bytes));
            return true;
        }
        if ((insn & 0x3f200c00u) == 0x38200000u) {  // LD<op>, SWP, LDAPR
            const uint32_t selector = (insn >> 12) & 15;
            if (selector <= 8) {
                set(rt, fetch_op(xsp(rn), x(rs), selector == 8 ? 0 : selector + 1, bytes));
                return true;
            }
            if (selector == 12 && rs == 31 && ((insn >> 22) & 3) == 2) {
                set(rt, load(xsp(rn), bytes));
                return true;
            }
            return false;
        }
        if ((insn & 0x3f200c00u) == 0x19000000u) {  // STLUR, LDAPUR, LDAPURS
            const uint32_t opc = (insn >> 22) & 3;
            if ((opc == 2 && bytes == 8) || (opc == 3 && bytes >= 4)) return false;
            const uint64_t address = xsp(rn) + static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(insn << 11) >> 23));
            if (opc == 0) {
                store(address, bytes, x(rt) & mask(bytes));
            } else {
                uint64_t value = load(address, bytes);
                if (opc == 2) value = static_cast<uint64_t>(sign(value, bytes));
                else if (opc == 3) value = static_cast<uint32_t>(sign(value, bytes));
                set(rt, value);
            }
            return true;
        }
        return false;
    }

    void InterpreterFallback(uint64_t pc, size_t count) override {
        for (size_t i = 0; i < count; ++i, pc += 4) {
            if (!interpret(pc)) {
                exception = 0x1000;
                jit->SetPC(pc);
                jit->HaltExecution(Dynarmic::HaltReason::UserDefined3);
                return;
            }
        }
        jit->SetPC(pc);
    }
    void CallSVC(uint32_t) override { jit->HaltExecution(Dynarmic::HaltReason::UserDefined1); }
    void ExceptionRaised(uint64_t pc, Dynarmic::A64::Exception kind) override {
        // The translator set the pc behind the instruction already.
        if (kind == Dynarmic::A64::Exception::UnallocatedEncoding && interpret(pc)) return;
        exception = 0x2000 + static_cast<uint32_t>(kind);
        jit->SetPC(pc);
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined3);
    }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return ~0ull >> 2; }
#ifdef JITFUZZ_HAS_SITE_DISPATCH
    uint64_t cache_clears = 0;  // the code cache filled up and was emptied
    void CodeCacheCleared() override { ++cache_clears; }
    uint64_t compiled = 0;
    void BlockCompiled(uint64_t, uint32_t, uint64_t) override { ++compiled; }
#endif
    uint64_t GetCNTPCT() override { return 0x1234; }
#ifdef JITFUZZ_HAS_BLOCK_STORE
    void BlockLoaded(uint64_t, uint32_t, uint64_t) override;
#endif
};

#ifdef JITFUZZ_HAS_BLOCK_STORE
// UserConfig::block_store for all translators of the process, in one file:
// the blocks of each program (scope), the latest for a location.
class Store {
public:
    static Store* get() {
        static Store* const store = [] {
            const char* path = std::getenv("FUZZ_STORE");
            return path && *path ? new Store(path) : nullptr;
        }();
        return store;
    }
    std::atomic<uint64_t> scope{0}, loaded{0};

    void attach(Dynarmic::A64::UserConfig& config) {
        const uint64_t key = Dynarmic::A64::Jit::BlockStoreKey(config);
        if (!key) return;
        // Translators of different settings are in one process here.
        std::lock_guard<std::mutex> held(lock_);
        auto& view = views_[key];
        if (!view) view = std::make_unique<View>(*this, key);
        config.block_store = view.get();
        const char* check = std::getenv("FUZZ_STORE_CHECK");
        config.check_stored_blocks = check && check[0] == '1';
    }
    // Damaged blocks are read, as they would be before they are placed. Nothing
    // outside of a block may be (a fault ends the process); most damage in the
    // parts that say what is where must be noticed.
    int damage(uint64_t seed, uint64_t times) {
        constexpr size_t kRoom = 1u << 20;
        auto* const room = static_cast<uint8_t*>(VirtualAlloc(nullptr, kRoom + 65536, MEM_RESERVE, PAGE_NOACCESS));
        if (!room || !VirtualAlloc(room, kRoom, MEM_COMMIT, PAGE_READWRITE)) return 3;
        uint64_t state = seed * 0x9e3779b97f4a7c15ull + 1, tried = 0, noticed = 0;
        const auto random = [&] {
            state ^= state << 13, state ^= state >> 7, state ^= state << 17;
            return state * 0x2545F4914F6CDD1Dull >> 16;
        };
        const auto flawed = [&](const uint8_t* block, size_t bytes) {
            return Dynarmic::A64::Jit::FlawInStoredBlock({block, bytes}, program_size_, [](uint64_t, bool) { return false; },
                                                         [](uint64_t, const uint32_t*, size_t) { return true; }) != nullptr;
        };
        for (uint64_t time = 0; time < times; ++time) {
            for (const auto& [key, block] : blocks_) {
                size_t bytes = block.size() * 8;
                if (!bytes || bytes > kRoom) continue;
                const size_t kind = random() % 8;
                if (kind == 7) bytes = random() % (block.size() + 1) * 8;
                uint8_t* const copy = room + kRoom - bytes;
                std::memcpy(copy, block.data(), bytes);
                if (!time && kind != 7 && flawed(copy, bytes)) {
                    std::printf("an undamaged block has a flaw\n");
                    return 5;
                }
                // Half of the damage where the sizes are.
                for (size_t i = 0; bytes && kind != 7 && i <= kind; ++i) {
                    const size_t at = random() % (random() & 1 ? std::min<size_t>(bytes, 64) : bytes);
                    copy[at] = kind & 1 ? static_cast<uint8_t>(random()) : static_cast<uint8_t>(copy[at] ^ 1u << (random() & 7));
                }
                ++tried;
                noticed += flawed(copy, bytes);
            }
        }
        std::printf("stored-damage: %llu damaged blocks read, %llu refused\n", static_cast<unsigned long long>(tried), static_cast<unsigned long long>(noticed));
        return tried ? 0 : 1;
    }
    // The blocks the last program took: StoredBlockCheck finds them unchanged, and
    // finds one bit that is not as it was, unless the block would not be used.
    void sample(const Dynarmic::A64::UserConfig& config) {
        std::vector<uint64_t> locations;
        {
            std::lock_guard<std::mutex> held(lock_);
            locations.swap(found_);
        }
        const uint64_t key = Dynarmic::A64::Jit::BlockStoreKey(config);
        if (!check_) check_ = std::make_unique<Dynarmic::A64::StoredBlockCheck>(config);
        for (const uint64_t location : locations) {
            const auto stored = find(key, location, false);
            std::vector<uint64_t> block(stored.size() / 8);
            std::memcpy(block.data(), stored.data(), stored.size());
            const std::span<const uint8_t> copy{reinterpret_cast<const uint8_t*>(block.data()), stored.size()};
            if (const char* what = check_->Differs(location, copy)) return differs(location, what);
            random_ ^= random_ << 13, random_ ^= random_ >> 7, random_ ^= random_ << 17;
            const uint64_t bit = random_ % (block.size() * 64);
            block[bit / 64] ^= 1ull << bit % 64;
            const bool noticed = check_->Differs(location, copy) != nullptr;
            const bool used = !Dynarmic::A64::Jit::FlawInStoredBlock(copy, program_size_, [](uint64_t, bool) { return false; },
                                                                     [&](uint64_t first, const uint32_t* words, size_t count) { return code_is(first, words, count); });
            if (used && !noticed) return differs(location, "a changed bit was not found");
            ++sampled_;
            sampled_used_ += used;
        }
    }
    // Writes the file; the exit code of the process.
    int finish(int code) {
        std::lock_guard<std::mutex> held(lock_);
        std::string refusals;
        for (const auto& [reason, count] : refused_) refusals += "; " + std::to_string(count) + " " + reason;
        std::fprintf(stderr, "store: %llu blocks taken, %zu in it, %llu new, %llu not storable%s; program at %p\n", static_cast<unsigned long long>(loaded.load()),
                     blocks_.size(), static_cast<unsigned long long>(added_), static_cast<unsigned long long>(refusals_), refusals.c_str(),
                     static_cast<const void*>(program_));
        if (sampled_)
            std::fprintf(stderr, "store: %llu blocks translated again; a changed bit in each was found, %llu of them could have run\n",
                         static_cast<unsigned long long>(sampled_), static_cast<unsigned long long>(sampled_used_));
        if (const char* write = std::getenv("FUZZ_STORE_WRITE"); write && write[0] == '1') {
            std::FILE* file = std::fopen(path_.c_str(), "wb");
            if (!file) return 3;
            for (const auto& [key, block] : blocks_) {
                const uint64_t head[4] = {std::get<0>(key), std::get<1>(key), std::get<2>(key), block.size()};
                std::fwrite(head, sizeof head, 1, file);
                std::fwrite(block.data(), 8, block.size(), file);
            }
            std::fclose(file);
        }
        return flaw_ ? 5 : code;
    }

private:
    using Block = std::vector<uint64_t>;
    explicit Store(const char* path) : path_(path) {
        program_ = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(program_);
        program_size_ = reinterpret_cast<const IMAGE_NT_HEADERS64*>(program_ + dos->e_lfanew)->OptionalHeader.SizeOfImage;
        if (std::FILE* file = std::fopen(path, "rb")) {
            uint64_t head[4];
            while (std::fread(head, sizeof head, 1, file) == 1) {
                Block block(head[3]);
                if (std::fread(block.data(), 8, block.size(), file) != block.size()) break;
                blocks_[{head[0], head[1], head[2]}] = std::move(block);
            }
            std::fclose(file);
        }
    }
    // One setting's.
    struct View final : Dynarmic::A64::BlockStore {
        View(Store& store, uint64_t key) : store(store), key(key) {
            program = store.program_;
            program_size = store.program_size_;
        }
        std::span<const uint8_t> Find(uint64_t location) override { return store.find(key, location); }
        bool CodeIs(uint64_t first, const uint32_t* words, size_t count) override { return store.code_is(first, words, count); }
        bool Wants(uint64_t) override { return true; }
        bool MayStore(uint64_t first, size_t count) override { return in_code(first, count); }
        void Add(uint64_t location, std::span<const uint8_t> block, const void* buffer, size_t size) override { store.add(key, location, block, buffer, size); }
        void Refused(const char* reason) override { store.refuse(reason); }
        void Differs(uint64_t location, const char* what) override { store.differs(location, what); }
        Store& store;
        uint64_t key;
    };
    std::span<const uint8_t> find(uint64_t key, uint64_t location, bool taken = true) {
        std::lock_guard<std::mutex> held(lock_);
        const auto at = blocks_.find({key, scope.load(), location});
        if (at == blocks_.end()) return {};
        static const bool sampling = std::getenv("FUZZ_STORE_SAMPLE") != nullptr;
        if (taken && sampling) found_.push_back(location);
        thread_local Block copy;  // another thread may replace it
        copy = at->second;
        return {reinterpret_cast<const uint8_t*>(copy.data()), copy.size() * 8};
    }
    static bool code_is(uint64_t first, const uint32_t* words, size_t count) {
        return in_code(first, count) && std::memcmp(reinterpret_cast<const void*>(first), words, count * 4) == 0;
    }
    static bool in_code(uint64_t first, size_t count) { return first >= kCode && first - kCode <= kCodeSize - count * 4; }
    void add(uint64_t key, uint64_t location, std::span<const uint8_t> block, const void* buffer, size_t buffer_size) {
        const char* flaw = Dynarmic::A64::Jit::FlawInStoredBlock(
            block, program_size_,
            [&](uint64_t value, bool is_64_bit) {
                if (value - reinterpret_cast<uint64_t>(program_) < program_size_ || value - reinterpret_cast<uint64_t>(buffer) < buffer_size) return true;
                if (!is_64_bit || value >= 0x7fff'ffff'0000ull || (value >= kArena && value < kDevice + kDeviceSize)) return false;
                MEMORY_BASIC_INFORMATION info;
                return VirtualQuery(reinterpret_cast<const void*>(value), &info, sizeof info) && info.State != MEM_FREE;
            },
            [&](uint64_t first, const uint32_t* words, size_t count) { return code_is(first, words, count); });
        if (flaw) {
            // Neither happens by itself: an address nobody noted, or notes that are not the code's.
            std::fprintf(stderr, "store: block %llx has a flaw: %s\n", static_cast<unsigned long long>(location), flaw);
            flaw_ = true;
            return;
        }
        std::lock_guard<std::mutex> held(lock_);
        Block copy(block.size() / 8);
        std::memcpy(copy.data(), block.data(), block.size());
        blocks_[{key, scope.load(), location}] = std::move(copy);
        ++added_;
    }
    void refuse(const char* reason) {
        std::lock_guard<std::mutex> held(lock_);
        ++refused_[reason];
        ++refusals_;
    }
    void differs(uint64_t location, const char* what) {
        std::printf("store: block %llx of program %llu differs: %s\n", static_cast<unsigned long long>(location),
                    static_cast<unsigned long long>(scope.load()), what);
        std::fflush(stdout);
        std::_Exit(5);
    }

    const uint8_t* program_ = nullptr;
    size_t program_size_ = 0;
    std::string path_;
    std::mutex lock_;
    std::map<uint64_t, std::unique_ptr<View>> views_;
    std::map<std::tuple<uint64_t, uint64_t, uint64_t>, Block> blocks_;  // setting, scope, location
    std::map<std::string, uint64_t> refused_;
    uint64_t added_ = 0, refusals_ = 0;
    std::vector<uint64_t> found_;  // by the program that runs, for sample()
    std::unique_ptr<Dynarmic::A64::StoredBlockCheck> check_;
    uint64_t random_ = 0x9e3779b97f4a7c15ull, sampled_ = 0, sampled_used_ = 0;
    std::atomic<bool> flaw_{false};
};
void Env::BlockLoaded(uint64_t, uint32_t, uint64_t) { Store::get()->loaded.fetch_add(1, std::memory_order_relaxed); }

void attach_store(Dynarmic::A64::UserConfig& config) {
    if (Store* store = Store::get()) store->attach(config);
}
int finish_store(int code) { return Store::get() ? Store::get()->finish(code) : code; }
void store_scope(uint64_t scope) {
    if (Store* store = Store::get()) store->scope = scope;
}
void sample_store(const Dynarmic::A64::UserConfig& config) {
    static const bool wanted = std::getenv("FUZZ_STORE_SAMPLE") != nullptr;
    if (Store* store = Store::get(); store && wanted) store->sample(config);
}
#else
void attach_store(Dynarmic::A64::UserConfig&) {}
int finish_store(int code) { return code; }
void store_scope(uint64_t) {}
void sample_store(const Dynarmic::A64::UserConfig&) {}
#endif

struct State {
    std::array<uint64_t, 31> x;
    uint64_t sp, pc;
    uint32_t pstate, fpcr;
    std::array<Dynarmic::A64::Vector, 32> v;
    uint32_t flags;  // exception / fault
    uint32_t fpsr;   // class forms
};

uint64_t fnv(uint64_t h, const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

// How exclusive stores are decided (see AXRB_DIRECT_STRICT_EXCLUSIVE in cpu.cpp).
enum class ExclusiveMode {
    Strict,           // the global monitor, in the translated code
    StrictCallbacks,  // the global monitor, every exclusive access through the callbacks
    Unsafe,           // Unsafe_IgnoreGlobalMonitor: only the loaded value is compared
};
const char* name_of(ExclusiveMode mode) {
    return mode == ExclusiveMode::Strict ? "strict" : mode == ExclusiveMode::StrictCallbacks ? "strict-callbacks" : "unsafe";
}
std::optional<ExclusiveMode> parse_exclusive_mode(const char* text) {
    if (!text) return std::nullopt;
    if (!std::strcmp(text, "strict")) return ExclusiveMode::Strict;
    if (!std::strcmp(text, "strict-callbacks")) return ExclusiveMode::StrictCallbacks;
    if (!std::strcmp(text, "unsafe")) return ExclusiveMode::Unsafe;
    return std::nullopt;
}
// FUZZ_EXCLUSIVE, or the HLE runtime's default.
ExclusiveMode default_exclusive_mode() {
    const char* text = std::getenv("FUZZ_EXCLUSIVE");
    if (!text || !*text) return ExclusiveMode::Strict;
    if (const auto mode = parse_exclusive_mode(text)) return *mode;
    std::fprintf(stderr, "FUZZ_EXCLUSIVE: strict, strict-callbacks or unsafe\n");
    std::exit(2);
}

// The translator's configuration, as AXRB Direct sets it; FUZZ_* select the modes.
Dynarmic::A64::UserConfig make_config(Env& env, Dynarmic::ExclusiveMonitor& monitor, size_t processor,
                                      ExclusiveMode exclusive = default_exclusive_mode()) {
    Dynarmic::A64::UserConfig config;
    config.callbacks = &env;
    config.processor_id = processor;
    config.global_monitor = &monitor;
    config.fastmem_pointer = 0;
    config.fastmem_address_space_bits = 64;
    config.silently_mirror_fastmem = false;
    config.recompile_on_fastmem_failure = true;
    config.fastmem_exclusive_access = exclusive != ExclusiveMode::StrictCallbacks;
    config.recompile_on_exclusive_fastmem_failure = true;
    static uint64_t tpidr = 0x1122334455667788ull, tpidrro = 0;
    config.tpidr_el0 = &tpidr;
    config.tpidrro_el0 = &tpidrro;
    config.cntfrq_el0 = 19200000;
    config.ctr_el0 = 0x8444c004;
    config.dczid_el0 = 0x14;
    config.hook_data_cache_operations = true;
    config.hook_hint_instructions = false;
    config.enable_cycle_counting = false;
    config.wall_clock_cntpct = false;
    config.define_unpredictable_behaviour = true;
    config.unsafe_optimizations = true;
    if (exclusive == ExclusiveMode::Unsafe) config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
    if (const char* fast = std::getenv("FUZZ_FASTFP"); fast && fast[0] == '1')
        config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_InaccurateNaN | Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
#ifdef JITFUZZ_HAS_TBI_OPTION
    if (const char* tbi = std::getenv("FUZZ_TBI"); tbi && tbi[0] == '0') config.top_byte_ignore = false;
#endif
#ifdef JITFUZZ_HAS_DEAD_FLAGS
    if (const char* flags = std::getenv("FUZZ_FLAGS"); flags && flags[0] == '1') config.omit_dead_flags = true;
#endif
#ifdef JITFUZZ_HAS_ATOMIC_LOOPS
    if (const char* loops = std::getenv("FUZZ_LOOPS"); loops && loops[0] == '1') config.exclusive_loops_as_atomics = true;
#endif
#ifdef JITFUZZ_HAS_FALLBACKS_ON_DEMAND
    if (const char* fallbacks = std::getenv("FUZZ_FALLBACKS"); fallbacks && fallbacks[0] == '1') config.memory_fallbacks_on_demand = true;
#endif
#ifdef JITFUZZ_HAS_INLINE_FORMS
    if (const char* forms = std::getenv("FUZZ_FORMS"); forms && forms[0] == '1') config.inline_slow_forms = true;
#endif
#ifdef JITFUZZ_HAS_STRUCTURES
    if (const char* structures = std::getenv("FUZZ_STRUCTURES"); structures && structures[0] == '1') config.whole_structure_accesses = true;
#endif
#ifdef JITFUZZ_HAS_CALL_STACK
    if (const char* calls = std::getenv("FUZZ_CALLS"); calls && calls[0] == '1') config.guest_call_stack = true;
#endif
#ifdef JITFUZZ_HAS_SIDE_EXITS
    if (const char* exits = std::getenv("FUZZ_EXITS")) config.block_side_exits = static_cast<unsigned>(std::atoi(exits));
    if (const char* limit = std::getenv("FUZZ_BLOCK")) config.block_instruction_limit = static_cast<unsigned>(std::atoi(limit));
#endif
#ifdef JITFUZZ_HAS_SITE_DISPATCH
    if (const char* sites = std::getenv("FUZZ_SITES"); sites && sites[0] == '1') config.indirect_branch_site_cache = true;
#endif
#ifdef JITFUZZ_HAS_COMPACT_TABLES
    if (const char* tables = std::getenv("FUZZ_TABLES"); tables && tables[0] != '0') {
        config.compact_tables = true;
        config.check_compact_tables = tables[0] == 'c';  // FUZZ_TABLES=check
    }
#endif
#ifdef JITFUZZ_HAS_HOST_FEATURES
    if (const char* features = std::getenv("FUZZ_FEATURES")) config.host_features = std::strtoull(features, nullptr, 16);
#endif
    if (const char* none = std::getenv("FUZZ_NOOPT"); none && none[0] == '1') config.optimizations = Dynarmic::no_optimizations;
    return config;
}

// The configuration complete, with FUZZ_STORE's store.
Dynarmic::A64::UserConfig with_store(Dynarmic::A64::UserConfig config) {
    attach_store(config);
    return config;
}

// Threads, each with its own translator, update the same memory with the LSE
// atomics; every update must arrive.
int lse_stress(unsigned threads, uint64_t iterations) {
#ifndef JITFUZZ_HAS_LSE
    (void)threads;
    (void)iterations;
    std::printf("lse-stress: this Dynarmic does not translate the LSE atomics\n");
    return 0;
#else
    const auto b_ne = [](int32_t words) { return 0x54000001u | ((static_cast<uint32_t>(words) & 0x7ffff) << 5); };
    // x0 shared block, x1 iterations left, x2 1, x7 +8, x10 +16 (lock), x12 +24, x14 +32, x15 the thread's bit,
    // x16 +40, x17 +48, x20 +56, x21 +64, x22 +72.
    const uint32_t program[] = {
        0xf8e00000u | (2 << 16) | (0 << 5) | 3,    //  0 ldaddal x2, x3, [x0]        counter A
        0xf9400000u | (7 << 5) | 4,                //  1 ldr x4, [x7]
        0xaa0003e0u | (4 << 16) | 5,               //  2 mov x5, x4
        0x91000400u | (4 << 5) | 6,                //  3 add x6, x4, #1
        0xc8e0fc00u | (5 << 16) | (7 << 5) | 6,    //  4 casal x5, x6, [x7]          counter B
        0xeb00001fu | (4 << 16) | (5 << 5),        //  5 cmp x5, x4
        0xaa0003e0u | (5 << 16) | 4,               //  6 mov x4, x5
        b_ne(2 - 7),                               //  7 b.ne 2
        0x52800020u | 8,                           //  8 mov w8, #1
        0xb8e08000u | (8 << 16) | (10 << 5) | 9,   //  9 swpal w8, w9, [x10]         a spin lock
        0x35000000u | ((static_cast<uint32_t>(8 - 10) & 0x7ffff) << 5) | 9,  // 10 cbnz w9, 8
        0xf9400000u | (12 << 5) | 11,              // 11 ldr x11, [x12]
        0x91000400u | (11 << 5) | 11,              // 12 add x11, x11, #1            counter C, under the lock
        0xf9000000u | (12 << 5) | 11,              // 13 str x11, [x12]
        0x889ffc00u | (10 << 5) | 31,              // 14 stlr wzr, [x10]
        0x38e03000u | (15 << 16) | (14 << 5) | 18, // 15 ldsetalb w15, w18, [x14]    the thread's bit, set
        0x38e01000u | (15 << 16) | (14 << 5) | 18, // 16 ldclralb w15, w18, [x14]    and cleared
        0xf8e06000u | (1 << 16) | (16 << 5) | 19,  // 17 ldumaxal x1, x19, [x16]
        0x4b0003e0u | (1 << 16) | 13,              // 18 neg w13, w1
        0xb8e05000u | (13 << 16) | (17 << 5) | 19, // 19 ldsminal w13, w19, [x17]
        0xf8e02000u | (15 << 16) | (20 << 5) | 19, // 20 ldeoral x15, x19, [x20]     toggled twice
        0xf8e02000u | (15 << 16) | (20 << 5) | 19, // 21 ldeoral x15, x19, [x20]
        // The same counter by a loop that FUZZ_LOOPS=1 makes one atomic, by one that it leaves, and by LSE.
        0xc85f7c00u | (21 << 5) | 23,              // 22 ldxr x23, [x21]
        0x91000400u | (23 << 5) | 23,              // 23 add x23, x23, #1
        0xc8007c00u | (24 << 16) | (21 << 5) | 23, // 24 stxr w24, x23, [x21]
        0x35ffffa0u | 24,                          // 25 cbnz w24, 22
        0xc85f7c00u | (21 << 5) | 23,              // 26 ldxr x23, [x21]
        0xd503201fu,                               // 27 nop
        0x91000400u | (23 << 5) | 23,              // 28 add x23, x23, #1
        0xc8007c00u | (24 << 16) | (21 << 5) | 23, // 29 stxr w24, x23, [x21]
        0x35ffff80u | 24,                          // 30 cbnz w24, 26
        0xf8200000u | (2 << 16) | (21 << 5) | 3,   // 31 ldadd x2, x3, [x21]
        0x085f7c00u | (22 << 5) | 25,              // 32 ldxrb w25, [x22]            the thread's bit, set
        0x2a000000u | (15 << 16) | (25 << 5) | 25, // 33 orr w25, w25, w15
        0x08007c00u | (24 << 16) | (22 << 5) | 25, // 34 stxrb w24, w25, [x22]
        0x35ffffa0u | 24,                          // 35 cbnz w24, 32
        0x085f7c00u | (22 << 5) | 25,              // 36 ldxrb w25, [x22]            and cleared
        0x0a200000u | (15 << 16) | (25 << 5) | 25, // 37 bic w25, w25, w15
        0x08007c00u | (24 << 16) | (22 << 5) | 25, // 38 stxrb w24, w25, [x22]
        0x35ffffa0u | 24,                          // 39 cbnz w24, 36
        0xf1000400u | (1 << 5) | 1,                // 40 subs x1, x1, #1
        b_ne(0 - 41),                              // 41 b.ne 0
        0xd4000001u,                               // 42 svc #0
        0xd4200000u,                               // 43 brk #0
    };
    std::memcpy(reinterpret_cast<void*>(kCode), program, sizeof program);
    auto* shared = reinterpret_cast<uint64_t*>(kArena + 0x1000);
    std::memset(shared, 0, 128);

    Dynarmic::ExclusiveMonitor monitor(threads);
    std::atomic<unsigned> failures{0};
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            Env env;
            Dynarmic::A64::Jit jit(with_store(make_config(env, monitor, t)));
            env.jit = &jit;
            const uint64_t base = reinterpret_cast<uint64_t>(shared);
            jit.SetRegister(0, base);
            jit.SetRegister(1, iterations);
            jit.SetRegister(2, 1);
            jit.SetRegister(7, base + 8);
            jit.SetRegister(10, base + 16);
            jit.SetRegister(12, base + 24);
            jit.SetRegister(14, base + 32);
            jit.SetRegister(15, 1ull << (t & 7));
            jit.SetRegister(16, base + 40);
            jit.SetRegister(17, base + 48);
            jit.SetRegister(20, base + 56);
            jit.SetRegister(21, base + 64);
            jit.SetRegister(22, base + 72);
            jit.SetSP(kArena + 0x18000 - 0x1000 * t);
            jit.SetPC(kCode);
            jit.Run();
            if (env.faulted || env.exception || jit.GetPC() != kCode + (std::size(program) - 1) * 4 || jit.GetRegister(1) != 0) {
                std::printf("lse-stress: thread %u stopped at +%llx (fault %d, exception %x)\n", t,
                            static_cast<unsigned long long>(jit.GetPC() - kCode), env.faulted ? 1 : 0, env.exception);
                ++failures;
            }
        });
    }
    for (auto& worker : workers) worker.join();

    const uint64_t total = iterations * threads;
    const struct {
        const char* name;
        uint64_t value, expected;
    } checks[] = {
        {"ldadd counter", shared[0], total},
        {"cas counter", shared[1], total},
        {"swp lock", shared[2] & 0xffffffffull, 0},
        {"counter under the swp lock", shared[3], total},
        {"ldset/ldclr bits", shared[4] & 0xff, 0},
        {"ldumax", shared[5], iterations},
        {"ldsmin", shared[6] & 0xffffffffull, static_cast<uint32_t>(0 - iterations)},
        {"ldeor", shared[7], 0},
        {"ldxr/stxr and ldadd counter", shared[8], 3 * total},
        {"ldxrb/stxrb bits", shared[9] & 0xff, 0},
    };
    for (const auto& check : checks) {
        const bool ok = check.value == check.expected;
        if (!ok) ++failures;
        std::printf("lse-stress: %-28s %016llx %s\n", check.name, static_cast<unsigned long long>(check.value), ok ? "ok" : "WRONG");
    }
    std::printf("lse-stress: %u threads, %llu iterations: %s\n", threads, static_cast<unsigned long long>(iterations),
                failures ? "FAILED" : "passed");
    return failures ? 1 : 0;
#endif
}

// --- exclusive accesses between guest threads -----------------------------------

// As cpu.cpp's kProcessors: a strict exclusive store looks at every slot.
// FUZZ_MONITOR=<n> changes the count (what that look costs).
const size_t kMonitorProcessors = [] {
    const char* v = std::getenv("FUZZ_MONITOR");
    return v && std::atoi(v) >= 512 / 8 ? static_cast<size_t>(std::atoi(v)) : size_t{512};
}();

namespace a64 {
constexpr uint32_t log2_of(unsigned bytes) { return bytes == 1 ? 0u : bytes == 2 ? 1u : bytes == 4 ? 2u : 3u; }
constexpr uint32_t offset19(int32_t words) { return (static_cast<uint32_t>(words) & 0x7ffff) << 5; }
// LDAXR{B,H,} rt, [rn]; 16 bytes: LDAXP rt, rt2, [rn].
constexpr uint32_t load_exclusive(unsigned bytes, uint32_t rt, uint32_t rt2, uint32_t rn) {
    return bytes == 16 ? 0xc87f8000u | (rt2 << 10) | (rn << 5) | rt : (log2_of(bytes) << 30) | 0x085ffc00u | (rn << 5) | rt;
}
// STLXR{B,H,} ws, rt, [rn]; 16 bytes: STLXP ws, rt, rt2, [rn].
constexpr uint32_t store_exclusive(unsigned bytes, uint32_t rs, uint32_t rt, uint32_t rt2, uint32_t rn) {
    return bytes == 16 ? 0xc8208000u | (rs << 16) | (rt2 << 10) | (rn << 5) | rt
                       : (log2_of(bytes) << 30) | 0x0800fc00u | (rs << 16) | (rn << 5) | rt;
}
// STR{B,H,} rt, [rn]; 16 bytes: STP rt, rt2, [rn].
constexpr uint32_t store(unsigned bytes, uint32_t rt, uint32_t rt2, uint32_t rn) {
    return bytes == 16 ? 0xa9000000u | (rt2 << 10) | (rn << 5) | rt : (log2_of(bytes) << 30) | 0x39000000u | (rn << 5) | rt;
}
constexpr uint32_t ldr_x(uint32_t rt, uint32_t rn, uint32_t offset) { return 0xf9400000u | ((offset / 8) << 10) | (rn << 5) | rt; }
constexpr uint32_t str_x(uint32_t rt, uint32_t rn, uint32_t offset) { return 0xf9000000u | ((offset / 8) << 10) | (rn << 5) | rt; }
constexpr uint32_t ldr_w(uint32_t rt, uint32_t rn, uint32_t offset) { return 0xb9400000u | ((offset / 4) << 10) | (rn << 5) | rt; }
constexpr uint32_t str_w(uint32_t rt, uint32_t rn, uint32_t offset) { return 0xb9000000u | ((offset / 4) << 10) | (rn << 5) | rt; }
constexpr uint32_t movz_w(uint32_t rd, uint32_t imm) { return 0x52800000u | (imm << 5) | rd; }
constexpr uint32_t mov_x(uint32_t rd, uint32_t rm) { return 0xaa0003e0u | (rm << 16) | rd; }
constexpr uint32_t add_x(uint32_t rd, uint32_t rn, uint32_t imm) { return 0x91000000u | (imm << 10) | (rn << 5) | rd; }
constexpr uint32_t subs_x(uint32_t rd, uint32_t rn, uint32_t imm) { return 0xf1000000u | (imm << 10) | (rn << 5) | rd; }
constexpr uint32_t cbz_w(uint32_t rt, int32_t words) { return 0x34000000u | offset19(words) | rt; }
constexpr uint32_t cbnz_w(uint32_t rt, int32_t words) { return 0x35000000u | offset19(words) | rt; }
constexpr uint32_t cbz_x(uint32_t rt, int32_t words) { return 0xb4000000u | offset19(words) | rt; }
constexpr uint32_t b_ne(int32_t words) { return 0x54000001u | offset19(words); }
constexpr uint32_t svc = 0xd4000001u, brk = 0xd4200000u;
constexpr uint32_t zr = 31;
}  // namespace a64

// A test that does not end is a guest thread that waits for ever (for a store
// that never succeeds, or for a monitor lock nobody releases).
void start_watchdog(unsigned seconds, const char* what) {
    std::thread([seconds, what] {
        Sleep(seconds * 1000);
        std::printf("%s: not finished after %u s, a guest thread hangs: FAILED\n", what, seconds);
        std::fflush(stdout);
        std::_Exit(4);
    }).detach();
}

struct GuestResult {
    std::array<uint64_t, 31> x{};
    bool completed = false;  // ran to its svc, without a fault or an exception
    uint64_t device = 0, device_matched = 0, device_mismatched = 0;
    double seconds = 0;
};

// One guest thread: its own translator on the shared monitor, the code at `code`
// until the svc at instruction `svc_index`. Waits for `gate` before it runs.
GuestResult run_guest(Dynarmic::ExclusiveMonitor& monitor, ExclusiveMode mode, size_t processor, uint64_t code, size_t svc_index,
                      const std::array<uint64_t, 31>& x, const std::atomic<bool>* gate = nullptr) {
    Env env;
    static const bool mix = [] { const char* v = std::getenv("FUZZ_EXCLUSIVE_MIX"); return v && v[0] == '1'; }();
    if (mix && mode == ExclusiveMode::Strict && (processor & 1)) mode = ExclusiveMode::StrictCallbacks;
    Dynarmic::A64::Jit jit(with_store(make_config(env, monitor, processor, mode)));
    env.jit = &jit;
    jit.SetRegisters(x);
    jit.SetSP(kArena + 0x18000 - 0x100 * (processor % 64));
    jit.SetPC(code);
    while (gate && !gate->load()) _mm_pause();
    LARGE_INTEGER begin, end, frequency;
    QueryPerformanceCounter(&begin);
    jit.Run();
    QueryPerformanceCounter(&end);
    QueryPerformanceFrequency(&frequency);
    GuestResult result;
    result.x = jit.GetRegisters();
    result.completed = !env.faulted && !env.exception && jit.GetPC() == code + 4 * (svc_index + 1);
    result.device = env.device;
    result.device_matched = env.device_exclusive_matched;
    result.device_mismatched = env.device_exclusive_mismatched;
    result.seconds = static_cast<double>(end.QuadPart - begin.QuadPart) / static_cast<double>(frequency.QuadPart);
    return result;
}

void write_code(uint64_t at, const std::vector<uint32_t>& words) { std::memcpy(reinterpret_cast<void*>(at), words.data(), words.size() * 4); }

using Pair = std::array<uint64_t, 2>;
Pair merged(Pair into, const Pair& from, unsigned bytes) {
    std::memcpy(into.data(), from.data(), bytes);
    return into;
}

// Thread A loads exclusively, lets thread B run to its end, then stores
// exclusively: the order is fixed by two flags the threads wait for, so every
// run interleaves the same way. What B does in between:
//   alone        nothing: the store succeeds, with the value loaded several blocks before
//   changed      a plain store of another value: the store fails (the value differs)
//   aba          two exclusive pairs, another value and then the first one again:
//                the store must fail although the value is the one loaded
//   plain-aba    the same with plain stores: an ARM processor fails this store
//                too; no mode of the translator notices (reported, not judged)
// Then, on one thread: exclusive pairs at an address without memory, which
// leave the translated code for the callbacks (the value those are told to
// expect), a store without a load, and a pair in memory again (which would
// wait for ever if the monitor's lock were still held).
int exclusive_test(ExclusiveMode mode) {
    start_watchdog(120, "exclusive");
    Dynarmic::ExclusiveMonitor monitor(kMonitorProcessors);
    const uint64_t code_a = kCode, code_b = kCode + 0x1000;
    auto* cell = reinterpret_cast<uint64_t*>(kArena + 0x2000);
    auto* flags = reinterpret_cast<uint32_t*>(kArena + 0x2100);
    const Pair initial{0x8877665544332211ull, 0x0123456789abcdefull}, other{0x1112131415161718ull, 0x2122232425262728ull},
        fresh{0xffeeddccbbaa9988ull, 0xa5a5a5a55a5a5a5aull};
    enum Kind { Alone, Changed, Aba, PlainAba };
    static const struct {
        Kind kind;
        const char* name;
    } kinds[] = {{Alone, "alone"}, {Changed, "changed"}, {Aba, "aba"}, {PlainAba, "plain-aba"}};
    const auto hex = [](const Pair& p, unsigned bytes) {
        char text[40];
        if (bytes == 16) std::snprintf(text, sizeof text, "%016llx:%016llx", static_cast<unsigned long long>(p[1]), static_cast<unsigned long long>(p[0]));
        else std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(p[0]));
        return std::string(text);
    };
    unsigned failures = 0, unnoticed = 0;

    for (const unsigned bytes : {1u, 2u, 4u, 8u, 16u}) {
        for (const auto& [kind, name] : kinds) {
            const std::vector<uint32_t> a = {
                a64::load_exclusive(bytes, 0, 1, 9),         //  0 ldaxr x0, [x9]
                a64::movz_w(21, 1),                          //  1
                a64::str_w(21, 20, 0),                       //  2 flags[0] = 1: B runs
                a64::ldr_w(22, 20, 4),                       //  3
                a64::cbz_w(22, -1),                          //  4 until flags[1]: B is done
                a64::store_exclusive(bytes, 11, 10, 14, 9),  //  5 stlxr w11, x10, [x9]
                a64::ldr_x(5, 9, 0),                         //  6 the memory behind that store
                a64::ldr_x(6, 9, 8),                         //  7
                a64::load_exclusive(bytes, 3, 4, 9),         //  8 again, undisturbed
                a64::store_exclusive(bytes, 12, 10, 14, 9),  //  9 stlxr w12, x10, [x9]
                a64::svc,                                    // 10
                a64::brk,
            };
            std::vector<uint32_t> b = {a64::ldr_w(22, 20, 0), a64::cbz_w(22, -1)};
            const auto exclusive_write = [&](uint32_t lo, uint32_t hi) {
                b.push_back(a64::load_exclusive(bytes, 0, 1, 9));
                b.push_back(a64::store_exclusive(bytes, 3, lo, hi, 9));
                b.push_back(a64::cbnz_w(3, -2));
            };
            if (kind == Changed) b.push_back(a64::store(bytes, 12, 15, 9));
            if (kind == Aba) exclusive_write(12, 15), exclusive_write(13, 16);
            if (kind == PlainAba) b.push_back(a64::store(bytes, 12, 15, 9)), b.push_back(a64::store(bytes, 13, 16, 9));
            b.push_back(a64::movz_w(21, 1));
            b.push_back(a64::str_w(21, 20, 4));
            const size_t b_svc = b.size();
            b.push_back(a64::svc);
            b.push_back(a64::brk);
            write_code(code_a, a);
            write_code(code_b, b);
            cell[0] = initial[0];
            cell[1] = initial[1];
            flags[0] = flags[1] = 0;

            std::array<uint64_t, 31> xa{}, xb{};
            xa[9] = xb[9] = reinterpret_cast<uint64_t>(cell);
            xa[20] = xb[20] = reinterpret_cast<uint64_t>(flags);
            xa[10] = fresh[0], xa[14] = fresh[1];
            xb[12] = other[0], xb[15] = other[1], xb[13] = initial[0], xb[16] = initial[1];
            GuestResult ra, rb;
            // Far apart in the monitor: the store's look at the other slots reaches both.
            std::thread ta([&] { ra = run_guest(monitor, mode, 5, code_a, 10, xa); });
            std::thread tb([&] { rb = run_guest(monitor, mode, kMonitorProcessors * 5 / 8, code_b, b_svc, xb); });
            ta.join();
            tb.join();

            const Pair loaded{ra.x[0], bytes == 16 ? ra.x[1] : 0}, after{ra.x[5], ra.x[6]}, last{cell[0], cell[1]};
            const uint64_t first = ra.x[11], second = ra.x[12];
            // The memory when A stored, and what each outcome of the store leaves there.
            const Pair before = kind == Changed ? merged(initial, other, bytes) : initial;
            const bool consistent = ra.completed && rb.completed && loaded == merged({}, initial, bytes) && first <= 1 &&
                                    after == (first == 0 ? merged(before, fresh, bytes) : before) && second == 0 &&
                                    last == merged(before, fresh, bytes);
            const uint64_t required = kind == Alone ? 0 : 1;
            const char* verdict = "ok";
            if (!consistent) {
                verdict = "WRONG (registers or memory)";
                ++failures;
            } else if (kind == PlainAba) {
                verdict = first == 1 ? "ok" : "not noticed (an ARM processor fails this store)";
                unnoticed += first != 1;
            } else if (first != required) {
                verdict = kind == Aba ? "WRONG: the store succeeded over a changed and restored value (ABA)"
                                      : kind == Alone ? "WRONG: the store failed with nothing in between" : "WRONG: the store overwrote another value";
                ++failures;
            }
            std::printf("exclusive %-16s %-9s %2u bytes: first store %s, memory %s, second store %s: %s\n", name_of(mode), name, bytes,
                        first == 0 ? "succeeded" : first == 1 ? "failed" : "?", hex(after, bytes).c_str(),
                        second == 0 ? "succeeded" : "failed", verdict);
            if (!consistent)
                std::printf("    completed %d/%d, loaded %s, status %llx/%llx, memory after %s, at the end %s\n", ra.completed ? 1 : 0,
                            rb.completed ? 1 : 0, hex(loaded, 16).c_str(), static_cast<unsigned long long>(first),
                            static_cast<unsigned long long>(second), hex(after, 16).c_str(), hex(last, 16).c_str());
        }
    }

    // The callbacks. The loop runs the pairs as first translated (the access
    // faults in the translated code) and as translated again without it.
    constexpr uint64_t rounds = 3;
    for (const unsigned bytes : {1u, 2u, 4u, 8u, 16u}) {
        const std::vector<uint32_t> program = {
            a64::load_exclusive(bytes, 0, 1, 27),         //  0 no memory at x27
            a64::store_exclusive(bytes, 11, 10, 14, 27),  //  1
            a64::load_exclusive(bytes, 3, 4, 27),         //  2
            a64::store_exclusive(bytes, 12, 10, 14, 27),  //  3
            a64::store_exclusive(bytes, 13, 10, 14, 27),  //  4 without a load: fails
            a64::load_exclusive(bytes, 7, 8, 19),         //  5 memory at x19
            a64::store_exclusive(bytes, 15, 10, 14, 19),  //  6
            a64::store_exclusive(bytes, 16, 10, 14, 19),  //  7 without a load: fails
            a64::subs_x(23, 23, 1),                       //  8
            a64::b_ne(-9),                                //  9
            a64::svc,                                     // 10
            a64::brk,
        };
        write_code(code_a, program);
        cell[0] = initial[0];
        cell[1] = initial[1];
        const uint64_t device = kDevice + 0x8000;
        std::array<uint64_t, 31> x{};
        x[27] = device;
        x[19] = reinterpret_cast<uint64_t>(cell);
        x[10] = fresh[0], x[14] = fresh[1];
        x[23] = rounds;
        const GuestResult r = run_guest(monitor, mode, 7, code_a, 10, x);
        const Pair device_value = merged({}, {Env::mix(device), Env::mix(device + 8)}, bytes);
        // The last round loads what the round before stored.
        const Pair stored = merged(initial, fresh, bytes);
        const bool ok = r.completed && Pair{r.x[0], bytes == 16 ? r.x[1] : 0} == device_value &&
                        Pair{r.x[3], bytes == 16 ? r.x[4] : 0} == device_value && r.x[11] == 0 && r.x[12] == 0 && r.x[13] == 1 &&
                        r.device_matched == 2 * rounds && r.device_mismatched == 0 && r.device != 0 &&
                        Pair{r.x[7], bytes == 16 ? r.x[8] : 0} == merged({}, stored, bytes) && r.x[15] == 0 && r.x[16] == 1 &&
                        Pair{cell[0], cell[1]} == stored;
        if (!ok) ++failures;
        std::printf("exclusive %-16s callbacks %2u bytes: %llu stores given the loaded value, %llu another; without a load %s; in memory %s: %s\n",
                    name_of(mode), bytes, static_cast<unsigned long long>(r.device_matched),
                    static_cast<unsigned long long>(r.device_mismatched), r.x[13] == 1 && r.x[16] == 1 ? "failed" : "SUCCEEDED",
                    r.x[15] == 0 ? "succeeded" : "failed", ok ? "ok" : "WRONG");
        if (!ok)
            std::printf("    completed %d, status %llx %llx %llx %llx %llx, loaded %016llx, memory %016llx\n", r.completed ? 1 : 0,
                        static_cast<unsigned long long>(r.x[11]), static_cast<unsigned long long>(r.x[12]),
                        static_cast<unsigned long long>(r.x[13]), static_cast<unsigned long long>(r.x[15]),
                        static_cast<unsigned long long>(r.x[16]), static_cast<unsigned long long>(r.x[0]),
                        static_cast<unsigned long long>(cell[0]));
    }
    if (unnoticed) std::printf("exclusive %s: %u changes by plain stores not noticed (in no mode; see the comment)\n", name_of(mode), unnoticed);
    std::printf("exclusive %s: %s\n", name_of(mode), failures ? "FAILED" : "passed");
    return failures ? 1 : 0;
}

// A lock-free stack as allocators keep their free lists: a pop loads the head
// exclusively, reads that node's link and stores it as the new head. That is
// only right if the store fails whenever the head was written in between, even
// back to the same node (whose link is another by then). Each thread pops two
// nodes, marks them as its own and pushes them back.
int exclusive_stress(ExclusiveMode mode, unsigned threads, uint64_t iterations) {
    start_watchdog(300, "exclusive-stress");
    constexpr uint64_t kNodes = 64;
    const std::vector<uint32_t> program = {
        a64::load_exclusive(8, 0, 0, 9),         //  0 pop: ldaxr x0, [x9]
        a64::cbz_x(0, -1),                       //  1
        a64::ldr_x(10, 0, 0),                    //  2      ldr x10, [x0]
        a64::store_exclusive(8, 11, 10, 0, 9),   //  3      stlxr w11, x10, [x9]
        a64::cbnz_w(11, -4),                     //  4
        a64::mov_x(2, 0),                        //  5
        a64::ldr_x(4, 2, 8),                     //  6 the node's owner: nobody
        a64::cbz_x(4, 2),                        //  7
        a64::add_x(15, 15, 1),                   //  8 or an error
        a64::str_x(16, 2, 8),                    //  9
        a64::load_exclusive(8, 0, 0, 9),         // 10 pop
        a64::cbz_x(0, -1),                       // 11
        a64::ldr_x(10, 0, 0),                    // 12
        a64::store_exclusive(8, 11, 10, 0, 9),   // 13
        a64::cbnz_w(11, -4),                     // 14
        a64::mov_x(3, 0),                        // 15
        a64::ldr_x(4, 3, 8),                     // 16
        a64::cbz_x(4, 2),                        // 17
        a64::add_x(15, 15, 1),                   // 18
        a64::str_x(16, 3, 8),                    // 19
        a64::str_x(a64::zr, 2, 8),               // 20 push the first
        a64::load_exclusive(8, 5, 0, 9),         // 21
        a64::str_x(5, 2, 0),                     // 22
        a64::store_exclusive(8, 11, 2, 0, 9),    // 23
        a64::cbnz_w(11, -3),                     // 24
        a64::str_x(a64::zr, 3, 8),               // 25 push the second
        a64::load_exclusive(8, 5, 0, 9),         // 26
        a64::str_x(5, 3, 0),                     // 27
        a64::store_exclusive(8, 11, 3, 0, 9),    // 28
        a64::cbnz_w(11, -3),                     // 29
        a64::subs_x(1, 1, 1),                    // 30
        a64::b_ne(-31),                          // 31
        a64::svc,                                // 32
        a64::brk,
    };
    write_code(kCode, program);
    auto* head = reinterpret_cast<uint64_t*>(kArena + 0x3000);
    auto* nodes = reinterpret_cast<uint64_t*>(kArena + 0x4000);  // link, owner
    for (uint64_t i = 0; i < kNodes; ++i) {
        nodes[2 * i] = i + 1 < kNodes ? reinterpret_cast<uint64_t>(&nodes[2 * (i + 1)]) : 0;
        nodes[2 * i + 1] = 0;
    }
    *head = reinterpret_cast<uint64_t>(nodes);

    Dynarmic::ExclusiveMonitor monitor(kMonitorProcessors);
    std::atomic<bool> gate{false};
    std::vector<GuestResult> results(threads);
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            std::array<uint64_t, 31> x{};
            x[9] = reinterpret_cast<uint64_t>(head);
            x[1] = iterations;
            x[16] = t + 1;
            results[t] = run_guest(monitor, mode, (2 + 31 * t) % kMonitorProcessors, kCode, 32, x, &gate);
        });
    }
    gate = true;
    for (auto& worker : workers) worker.join();

    uint64_t twice = 0, incomplete = 0, reached = 0, owned = 0;
    for (const GuestResult& r : results) {
        twice += r.x[15];
        incomplete += r.completed ? 0 : 1;
    }
    std::vector<bool> seen(kNodes, false);
    bool intact = true;
    for (uint64_t p = *head; p; p = *reinterpret_cast<uint64_t*>(p)) {
        const uint64_t index = (p - reinterpret_cast<uint64_t>(nodes)) / 16;
        if (p < reinterpret_cast<uint64_t>(nodes) || index >= kNodes || seen[index]) {
            intact = false;  // a link out of the nodes, or a cycle
            break;
        }
        seen[index] = true;
        ++reached;
    }
    for (uint64_t i = 0; i < kNodes; ++i) owned += nodes[2 * i + 1] ? 1 : 0;
    const bool ok = !twice && !incomplete && intact && reached == kNodes && !owned;
    std::printf("exclusive-stress %s: %u threads, %llu iterations: %llu of %llu nodes in the stack%s, %llu handed out twice, %llu still owned: %s\n",
                name_of(mode), threads, static_cast<unsigned long long>(iterations), static_cast<unsigned long long>(reached),
                static_cast<unsigned long long>(kNodes), intact ? "" : " (links broken)", static_cast<unsigned long long>(twice),
                static_cast<unsigned long long>(owned), ok ? "passed" : "FAILED");
    return ok ? 0 : 1;
}

// The time of an exclusive increment, each thread on its own counter (what
// the monitor itself costs) and all on one (with stores that fail).
int exclusive_bench(ExclusiveMode mode, unsigned threads, uint64_t iterations) {
    start_watchdog(600, "exclusive-bench");
    const std::vector<uint32_t> program = {
        a64::load_exclusive(8, 0, 0, 9),        // 0 ldaxr x0, [x9]
        a64::add_x(0, 0, 1),                    // 1
        a64::store_exclusive(8, 11, 0, 0, 9),   // 2 stlxr w11, x0, [x9]
        a64::cbnz_w(11, -3),                    // 3
        a64::subs_x(1, 1, 1),                   // 4
        a64::b_ne(-5),                          // 5
        a64::svc,                               // 6
        a64::brk,
    };
    write_code(kCode, program);
    unsigned failures = 0;
    for (const bool shared : {false, true}) {
        auto* counters = reinterpret_cast<uint64_t*>(kArena + 0x6000);
        std::memset(counters, 0, 0x100 * (threads + 1));
        Dynarmic::ExclusiveMonitor monitor(kMonitorProcessors);
        std::atomic<bool> gate{false};
        std::vector<GuestResult> results(threads);
        std::vector<std::thread> workers;
        for (unsigned t = 0; t < threads; ++t) {
            workers.emplace_back([&, t] {
                std::array<uint64_t, 31> x{};
                x[9] = reinterpret_cast<uint64_t>(counters) + (shared ? 0 : 0x100 * t);
                x[1] = iterations;
                results[t] = run_guest(monitor, mode, (2 + 31 * t) % kMonitorProcessors, kCode, 6, x, &gate);
            });
        }
        Sleep(200);  // every translator built
        gate = true;
        for (auto& worker : workers) worker.join();
        double seconds = 0;
        uint64_t total = 0;
        bool completed = true;
        for (unsigned t = 0; t < threads; ++t) {
            seconds += results[t].seconds;
            completed &= results[t].completed;
            total += counters[32 * (shared ? 0 : t)] * (shared && t ? 0 : 1);
        }
        const bool ok = completed && total == iterations * threads;
        if (!ok) ++failures;
        std::printf("exclusive-bench %-16s %u threads, %s: %7.1f ns per increment%s\n", name_of(mode), threads,
                    shared ? "one counter   " : "a counter each", seconds * 1e9 / static_cast<double>(iterations * threads),
                    ok ? "" : " (increments LOST)");
    }
    return failures ? 1 : 0;
}

}  // namespace

// The host code of one exclusive pair (the increment of exclusive-bench), for
// reading: everything the translator has emitted, the pair's block last.
int exclusive_asm(ExclusiveMode mode, unsigned bytes) {
    const std::vector<uint32_t> program = {
        a64::load_exclusive(bytes, 0, 1, 9),        // 0 ldaxr x0, [x9]
        a64::add_x(0, 0, 1),                        // 1
        a64::store_exclusive(bytes, 11, 0, 1, 9),   // 2 stlxr w11, x0, [x9]
        a64::svc,                                   // 3
        a64::brk,
    };
    write_code(kCode, program);
    Dynarmic::ExclusiveMonitor monitor(kMonitorProcessors);
    Env env;
    Dynarmic::A64::Jit jit(with_store(make_config(env, monitor, 2, mode)));
    env.jit = &jit;
    std::array<uint64_t, 31> x{};
    x[9] = kArena + 0x6000;
    x[1] = 1;
    jit.SetRegisters(x);
    jit.SetSP(kArena + 0x18000);
    jit.SetPC(kCode);
    jit.Run();
    for (const std::string& line : jit.Disassemble()) std::printf("%s\n", line.c_str());
    return 0;
}

// --- indirect branches that remember their target ---------------------------------
// (UserConfig::indirect_branch_site_cache; AXRB_DIRECT_SITE_DISPATCH in cpu.cpp)

#ifdef JITFUZZ_HAS_SITE_DISPATCH
namespace {

namespace a64 {
constexpr uint32_t adr(uint32_t rd, int32_t words) { return 0x10000000u | offset19(words) | rd; }
constexpr uint32_t br(uint32_t rn) { return 0xd61f0000u | (rn << 5); }
constexpr uint32_t blr(uint32_t rn) { return 0xd63f0000u | (rn << 5); }
constexpr uint32_t ret = 0xd65f03c0u;
constexpr uint32_t b(int32_t words) { return 0x14000000u | (static_cast<uint32_t>(words) & 0x3ffffffu); }
constexpr uint32_t bl(int32_t words) { return 0x94000000u | (static_cast<uint32_t>(words) & 0x3ffffffu); }
constexpr uint32_t ldr_x_index(uint32_t rt, uint32_t rn, uint32_t rm) { return 0xf8607800u | (rm << 16) | (rn << 5) | rt; }  // [rn, rm, lsl #3]
constexpr uint32_t madd_x(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra) { return 0x9b000000u | (rm << 16) | (ra << 10) | (rn << 5) | rd; }
constexpr uint32_t ubfx_x(uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width) {
    return 0xd3400000u | (lsb << 16) | ((lsb + width - 1) << 10) | (rn << 5) | rd;
}
constexpr uint32_t and_low_bits_x(uint32_t rd, uint32_t rn, uint32_t bits) { return 0x92400000u | ((bits - 1) << 10) | (rn << 5) | rd; }
constexpr uint32_t movz_x(uint32_t rd, uint32_t imm) { return 0xd2800000u | (imm << 5) | rd; }
constexpr uint32_t msr_fpcr(uint32_t rt) { return 0xd51b4400u | rt; }
constexpr uint32_t frinti_d(uint32_t rd, uint32_t rn) { return 0x1e67c000u | (rn << 5) | rd; }
constexpr uint32_t fadd_d(uint32_t rd, uint32_t rn, uint32_t rm) { return 0x1e602800u | (rm << 16) | (rn << 5) | rd; }
constexpr uint32_t eor_x(uint32_t rd, uint32_t rn, uint32_t rm) { return 0xca000000u | (rm << 16) | (rn << 5) | rd; }
}  // namespace a64

struct SiteMode {
    bool sites, calls;
};
constexpr SiteMode kSiteModes[] = {{false, false}, {true, false}, {false, true}, {true, true}};
const char* name_of(SiteMode mode) {
    return mode.sites ? (mode.calls ? "sites+calls" : "sites") : (mode.calls ? "table+calls" : "table");
}

// One guest thread with its translator.
struct SiteGuest {
    Env env;
    Dynarmic::ExclusiveMonitor monitor{1};
    Dynarmic::A64::Jit jit;

    // `counted`: with cycle counting (which the guest call stack is not used with).
    static Dynarmic::A64::UserConfig config(Env& env, Dynarmic::ExclusiveMonitor& monitor, SiteMode mode, size_t cache, bool counted) {
        auto config = make_config(env, monitor, 0);
        config.indirect_branch_site_cache = mode.sites;
        config.guest_call_stack = mode.calls;
        config.enable_cycle_counting = counted;
        if (cache) config.code_cache_size = cache;
        return with_store(config);
    }
    explicit SiteGuest(SiteMode mode, size_t cache = 0, bool counted = false) : jit(config(env, monitor, mode, cache, counted)) {
        env.jit = &jit;
        reset();
    }
    void reset() {
        jit.SetRegisters({});
        jit.SetSP(kArena + 0x18000);
        jit.SetFpcr(0);
        jit.SetFpsr(0);
        jit.SetPstate(0);
    }
    // From `pc` to an svc: false after a fault or an exception.
    bool run(uint64_t pc = kCode) {
        env.faulted = false;
        env.exception = 0;
        jit.SetPC(pc);
        jit.Run();
        return !env.faulted && !env.exception;
    }
    uint64_t x(size_t r) const { return jit.GetRegister(r); }
    void x(size_t r, uint64_t v) { jit.SetRegister(r, v); }
};

constexpr uint64_t kLcgMul = 6364136223846793005ull, kLcgAdd = 1442695040888963407ull;
constexpr uint64_t kTable = kArena + 0x4000;

// A loop of `iterations` (x1) indirect branches or calls among `targets` (a
// power of two) small functions, by a table at kTable: in turn, or at random.
// Every target adds one to x0, and to its own counter in memory when
// `counted`. The svc is instruction 6.
void write_dispatch_program(bool call, unsigned targets, bool random, bool counted) {
    unsigned log2 = 0;
    while ((1u << log2) < targets) ++log2;
    std::vector<uint32_t> program = {
        random ? a64::madd_x(5, 5, 6, 7) : 0xd503201fu,                                            // 0 the next random number (or nop)
        log2 == 0 ? a64::movz_x(10, 0) : random ? a64::ubfx_x(10, 5, 64 - log2, log2) : a64::and_low_bits_x(10, 1, log2),  // 1
        a64::ldr_x_index(16, 9, 10),                                                               // 2
        call ? a64::blr(16) : a64::br(16),                                                         // 3
        a64::subs_x(1, 1, 1),                                                                      // 4
        a64::b_ne(-5),                                                                             // 5
        a64::svc,                                                                                  // 6
        a64::brk,                                                                                  // 7
    };
    auto* table = reinterpret_cast<uint64_t*>(kTable);
    for (unsigned t = 0; t < targets; ++t) {
        table[t] = kCode + 4 * program.size();
        table[targets + t] = 0;  // the counters
        if (counted) {
            program.push_back(a64::ldr_x(11, 12, 8 * t));
            program.push_back(a64::add_x(11, 11, 1));
            program.push_back(a64::str_x(11, 12, 8 * t));
        }
        program.push_back(a64::add_x(0, 0, 1));
        program.push_back(call ? a64::ret : a64::b(4 - static_cast<int32_t>(program.size())));
    }
    write_code(kCode, program);
}
void set_dispatch_registers(SiteGuest& guest, unsigned targets, uint64_t iterations) {
    guest.reset();
    guest.x(1, iterations);
    guest.x(5, 0x243f6a8885a308d3ull);
    guest.x(6, kLcgMul);
    guest.x(7, kLcgAdd);
    guest.x(9, kTable);
    guest.x(12, kTable + 8 * targets);
}

unsigned g_site_failures = 0;
void site_check(SiteMode mode, const char* what, uint64_t got, uint64_t expected) {
    if (got == expected) return;
    ++g_site_failures;
    std::printf("indirect %-11s %s: %llx, expected %llx: FAILED\n", name_of(mode), what, static_cast<unsigned long long>(got),
                static_cast<unsigned long long>(expected));
}

// Branches and calls among several targets: every one must arrive at the target
// the table names, however the branch's remembered target changes.
void site_test_dispatch(SiteMode mode) {
    for (const bool call : {false, true}) {
        for (const unsigned targets : {1u, 2u, 4u, 16u}) {
            for (const bool random : {false, true}) {
                const uint64_t iterations = 20000;
                write_dispatch_program(call, targets, random, true);
                SiteGuest guest(mode);
                set_dispatch_registers(guest, targets, iterations);
                const bool completed = guest.run() && guest.jit.GetPC() == kCode + 7 * 4;
                std::vector<uint64_t> expected(targets);
                uint64_t state = 0x243f6a8885a308d3ull;
                unsigned log2 = 0;
                while ((1u << log2) < targets) ++log2;
                for (uint64_t left = iterations; left; --left) {
                    state = state * kLcgMul + kLcgAdd;
                    ++expected[log2 == 0 ? 0 : random ? state >> (64 - log2) : left & (targets - 1)];
                }
                char what[96];
                std::snprintf(what, sizeof what, "%s among %u targets (%s)", call ? "blr" : "br", targets, random ? "random" : "in turn");
                site_check(mode, what, completed ? 1 : 0, 1);
                site_check(mode, what, guest.x(0), iterations);
                for (unsigned t = 0; t < targets; ++t) site_check(mode, what, reinterpret_cast<uint64_t*>(kTable)[targets + t], expected[t]);
                if (call) site_check(mode, what, guest.x(30), kCode + 4 * 4);
            }
        }
    }
}

// The code a branch went to is changed, and only that code invalidated (or
// everything): the branch must reach the new translation.
void site_test_invalidation(SiteMode mode) {
    for (const bool call : {false, true}) {
        for (const bool everything : {false, true}) {
            const std::vector<uint32_t> program = call ? std::vector<uint32_t>{
                a64::adr(16, 8),       // 0
                a64::blr(16),          // 1
                a64::subs_x(1, 1, 1),  // 2
                a64::b_ne(-3),         // 3
                a64::svc,              // 4
                a64::brk, a64::brk, a64::brk,
                a64::add_x(0, 0, 1),   // 8
                a64::ret,              // 9
            } : std::vector<uint32_t>{
                a64::adr(17, 8),       // 0
                a64::br(17),           // 1
                a64::brk, a64::brk, a64::brk, a64::brk, a64::brk, a64::brk,
                a64::add_x(0, 0, 1),   // 8
                a64::subs_x(1, 1, 1),  // 9
                a64::b_ne(-10),        // 10
                a64::svc,              // 11
                a64::brk,
            };
            write_code(kCode, program);
            SiteGuest guest(mode);
            char what[96];
            std::snprintf(what, sizeof what, "%s after %s", call ? "blr" : "br", everything ? "ClearCache" : "InvalidateCacheRange of the target");
            for (uint32_t round = 1; round <= 6; ++round) {
                *reinterpret_cast<uint32_t*>(kCode + 8 * 4) = a64::add_x(0, 0, round);
                if (round > 1) {
                    if (everything) guest.jit.ClearCache();
                    else guest.jit.InvalidateCacheRange(kCode + 8 * 4, 4);
                }
                guest.reset();
                guest.x(1, 50);
                site_check(mode, what, guest.run() ? 1 : 0, 1);
                site_check(mode, what, guest.x(0), 50ull * round);
            }
        }
    }
}

// One branch (the end of the block that sets the FPCR) to one address with two
// FPCRs in turn: the translations of that address differ in their rounding.
void site_test_fpcr(SiteMode mode) {
    const std::vector<uint32_t> program = {
        a64::msr_fpcr(a64::zr),  // 0
        a64::msr_fpcr(1),        // 1 from FPCR 0 to x1: to nearest, or towards plus infinity
        a64::frinti_d(2, 1),     // 2 2.5 becomes 2 or 3
        a64::fadd_d(3, 3, 2),    // 3
        a64::eor_x(1, 1, 2),     // 4
        a64::subs_x(0, 0, 1),    // 5
        a64::b_ne(-6),           // 6
        a64::svc,                // 7
        a64::brk,
    };
    write_code(kCode, program);
    SiteGuest guest(mode);
    const double value = 2.5;
    uint64_t bits;
    std::memcpy(&bits, &value, 8);
    guest.jit.SetVector(1, {bits, 0});
    guest.jit.SetVector(3, {0, 0});
    guest.x(0, 1000);
    guest.x(2, 1u << 22);
    site_check(mode, "msr fpcr", guest.run() ? 1 : 0, 1);
    const double expected = 500 * 2.0 + 500 * 3.0;
    uint64_t expected_bits;
    std::memcpy(&expected_bits, &expected, 8);
    site_check(mode, "one address with two FPCRs in turn", guest.jit.GetVector(3)[0], expected_bits);
}

// Loops of nothing but indirect branches, or indirect calls, must stop at a halt.
void site_test_halt(SiteMode mode) {
    for (const bool call : {false, true}) {
        const std::vector<uint32_t> program = call ? std::vector<uint32_t>{
            a64::adr(16, 0),  // 0 calls itself, for ever
            a64::blr(16),     // 1
            a64::brk,
        } : std::vector<uint32_t>{
            a64::adr(17, 2),   // 0
            a64::br(17),       // 1
            a64::adr(17, -2),  // 2
            a64::br(17),       // 3
            a64::brk,
        };
        write_code(kCode, program);
        SiteGuest guest(mode);
        for (int round = 0; round < 3; ++round) {
            std::thread kick([&guest] {
                Sleep(40);
                guest.jit.HaltExecution(Dynarmic::HaltReason::UserDefined4);
            });
            guest.run();
            kick.join();
            const uint64_t pc = guest.jit.GetPC();
            site_check(mode, call ? "halt in a loop of blr: the pc" : "halt in a loop of br: the pc", pc >= kCode && pc < kCode + 4 * 4 ? 1 : 0, 1);
        }
    }
}

// Single steps over indirect branches, on a translator that also ran them.
void site_test_step(SiteMode mode) {
    for (const bool call : {false, true}) {
        write_dispatch_program(call, 4, true, true);
        SiteGuest guest(mode);
        std::array<uint64_t, 31> reference{};
        for (int pass = 0; pass < 3; ++pass) {
            set_dispatch_registers(guest, 4, 200);
            std::memset(reinterpret_cast<void*>(kTable + 8 * 4), 0, 8 * 4);
            if (pass == 1) {
                guest.env.faulted = false;
                guest.env.exception = 0;
                guest.jit.SetPC(kCode);
                for (int steps = 0; steps < 100000 && guest.jit.GetPC() != kCode + 7 * 4; ++steps) guest.jit.Step();
                site_check(mode, "single steps: the end", guest.jit.GetPC(), kCode + 7 * 4);
            } else {
                site_check(mode, "single steps: a run", guest.run() ? 1 : 0, 1);
            }
            if (pass == 0) reference = guest.jit.GetRegisters();
            for (size_t r = 0; r < 31; ++r)
                site_check(mode, pass == 1 ? (call ? "single steps over blr: a register" : "single steps over br: a register") : "the run after the steps: a register",
                           guest.jit.GetRegisters()[r], reference[r]);
        }
    }
}

// A chain of `stubs` blocks that each end in an indirect branch to the next
// (three instructions each), `x1` times; x0 counts the stubs.
constexpr uint32_t kChainStubs = 4000;
void write_chain_program() {
    std::vector<uint32_t> program;
    for (uint32_t i = 0; i < kChainStubs; ++i) {
        program.push_back(a64::add_x(0, 0, 1));
        program.push_back(a64::adr(17, 2));
        program.push_back(a64::br(17));
    }
    program.push_back(a64::subs_x(1, 1, 1));
    program.push_back(a64::b_ne(-static_cast<int32_t>(program.size())));
    program.push_back(a64::svc);
    program.push_back(a64::brk);
    write_code(kCode, program);
}

// Another thread compiles the chain's blocks while it runs and is invalidated
// again and again, as the warm-up of a game does; and more branches are
// compiled than there are entries to remember targets in.
void site_test_warm(SiteMode mode) {
    write_chain_program();
    SiteGuest guest(mode);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> compiled{0};
    std::thread warm([&] {
        while (!stop) {
            for (uint32_t i = kChainStubs; i-- > 0 && !stop;) {
                if (guest.jit.Precompile(kCode + 12ull * i, 0, 4 << 20) == Dynarmic::A64::Jit::PrecompileResult::Compiled) ++compiled;
            }
        }
    });
    for (int round = 0; round < 40; ++round) {
        guest.reset();
        guest.x(1, 3);
        site_check(mode, "a chain compiled by two threads", guest.run() ? 1 : 0, 1);
        site_check(mode, "a chain compiled by two threads: stubs run", guest.x(0), 3ull * kChainStubs);
        if (round & 1) guest.jit.InvalidateCacheRange(kCode + 12ull * (round * 97 % kChainStubs), 12 * 600);
        else guest.jit.InvalidateCacheRange(kCode, kCodeSize);
    }
    stop = true;
    warm.join();
    if (std::getenv("FUZZ_STATS")) std::printf("indirect %-11s warm thread compiled %llu blocks\n", name_of(mode), static_cast<unsigned long long>(compiled.load()));
}

// A code cache that fills up while the chain runs under every FPCR the
// translations differ in: it is emptied in the middle of a run.
void site_test_cache_full(SiteMode mode) {
    write_chain_program();
    SiteGuest guest(mode, 8 << 20);
    for (uint32_t combination = 0; combination < 64; ++combination) {
        // FZ16, the rounding mode, FZ, DN, AHP: bits 19 and 22 to 26.
        const uint32_t fpcr = ((combination & 1) << 19) | ((combination >> 1) << 22);
        guest.reset();
        guest.jit.SetFpcr(fpcr);
        guest.x(1, 2);
        site_check(mode, "a full code cache", guest.run() ? 1 : 0, 1);
        site_check(mode, "a full code cache: stubs run", guest.x(0), 2ull * kChainStubs);
    }
    site_check(mode, "a full code cache: it was emptied", guest.env.cache_clears ? 1 : 0, 1);
}

// A code cache that is emptied while guest calls are in progress, their host
// return addresses on the guest call stack: `functions` functions, each of
// which calls the next (with bl, or with blr) and goes on behind the call, so
// the calls are compiled on the way in and the returns on the way out, in a
// cache with room for a fraction of them. Every return must arrive behind its
// call: x0 is a hash of the order everything ran in. Halts from another
// thread leave and enter the run loop in the middle of the calls as well.
constexpr uint32_t kEvictFunctions = 1500, kEvictWords = 9, kEvictMain = 5;
void write_eviction_program() {
    std::vector<uint32_t> program = {
        a64::bl(kEvictMain),   // 0
        a64::subs_x(1, 1, 1),  // 1
        a64::b_ne(-2),         // 2
        a64::svc,              // 3
        a64::brk,              // 4
    };
    for (uint32_t i = 0; i < kEvictFunctions; ++i) {
        const bool last = i + 1 == kEvictFunctions, indirect = i % 3 == 1;
        program.push_back(0xf81f0ffeu);                                               // 0 str x30, [sp, #-16]!
        program.push_back(a64::madd_x(0, 0, 6, 7));                                   // 1
        program.push_back(a64::add_x(0, 0, i & 0xfff));                               // 2
        program.push_back(last || !indirect ? 0xd503201fu : a64::adr(16, 6));         // 3
        program.push_back(last ? 0xd503201fu : indirect ? a64::blr(16) : a64::bl(5));  // 4
        program.push_back(a64::madd_x(0, 0, 6, 7));                                   // 5
        program.push_back(a64::add_x(0, 0, (i * 7 + 3) & 0xfff));                     // 6
        program.push_back(0xf84107feu);                                               // 7 ldr x30, [sp], #16
        program.push_back(a64::ret);                                                  // 8
    }
    write_code(kCode, program);
}
uint64_t eviction_expected(uint64_t rounds) {
    uint64_t x0 = 0;
    for (uint64_t round = 0; round < rounds; ++round) {
        for (uint32_t i = 0; i < kEvictFunctions; ++i) x0 = x0 * kLcgMul + kLcgAdd + (i & 0xfff);
        for (uint32_t i = kEvictFunctions; i-- > 0;) x0 = x0 * kLcgMul + kLcgAdd + ((i * 7 + 3) & 0xfff);
    }
    return x0;
}
// The cache is emptied when less than 1 MiB of it is free: with `room` bytes
// more than that behind what a translator without code uses (constants and
// its own routines). No room: every block that is compiled empties it.
// FUZZ_EVICT_CACHE=<bytes> sets the cache's size instead.
size_t eviction_cache_size(SiteMode mode, bool counted, size_t room) {
    if (const char* text = std::getenv("FUZZ_EVICT_CACHE")) return static_cast<size_t>(std::strtoull(text, nullptr, 0));
#if defined(JITFUZZ_HAS_FALLBACKS_ON_DEMAND) && !defined(__aarch64__)
    // And 4 MiB, 2 in each half, for the routines that blocks make.
    if (const char* fallbacks = std::getenv("FUZZ_FALLBACKS"); fallbacks && fallbacks[0] == '1') room += 4u << 20;
#endif
    return SiteGuest(mode, 0, counted).jit.CodeCacheUsed() + (1u << 20) + room;
}
void site_test_eviction(SiteMode mode, bool counted, size_t room) {
    constexpr uint64_t rounds = 3;
    for (const bool halts : {false, true}) {
        write_eviction_program();
        SiteGuest guest(mode, eviction_cache_size(mode, counted, room), counted);
        guest.x(1, rounds);
        guest.x(6, kLcgMul);
        guest.x(7, kLcgAdd);
        guest.jit.SetPC(kCode);
        std::atomic<bool> stop{false};
        std::thread kick([&] {
            while (halts && !stop) {
                Sleep(1);
                guest.jit.HaltExecution(Dynarmic::HaltReason::UserDefined4);
                // Statistics read it from other threads, whatever this one is doing.
                for (int i = 0; i < 20000 && !stop; ++i)
                    if (guest.jit.CodeCacheUsed() > (size_t{1} << 40)) std::abort();
            }
        });
        uint64_t runs = 0;
        for (;; ++runs) {
            const Dynarmic::HaltReason reason = guest.jit.Run();
            if (Dynarmic::Has(reason, Dynarmic::HaltReason::UserDefined1) || guest.env.faulted || guest.env.exception || runs > 1000000) break;
        }
        stop = true;
        kick.join();
        char what[128];
        std::snprintf(what, sizeof what, "a cache (room for %zu KiB) emptied under %u guest calls%s%s", room >> 10, kEvictFunctions, counted ? ", counted" : "",
                      halts ? ", with halts" : "");
        if (std::getenv("FUZZ_STATS"))
            std::printf("indirect %-11s %s: emptied %llu times, %llu runs\n", name_of(mode), what, static_cast<unsigned long long>(guest.env.cache_clears),
                        static_cast<unsigned long long>(runs + 1));
        site_check(mode, what, guest.env.faulted || guest.env.exception ? 1 : 0, 0);
        site_check(mode, what, guest.jit.GetPC(), kCode + 4 * 4);
        site_check(mode, what, guest.x(0), eviction_expected(rounds));
        site_check(mode, what, guest.jit.GetSP(), kArena + 0x18000);
        site_check(mode, what, guest.x(30), kCode + 4);
        // Several times on the way in and on the way out of every round.
        site_check(mode, "a cache emptied under guest calls: how often", guest.env.cache_clears >= 4 * rounds ? 1 : 0, 1);
    }
}

// Branches, calls and returns to ~0, which is no code: the guest call stack's
// bottom entry has that address. Each ends in the exception at ~0, and the
// translator runs code again afterwards.
void site_test_all_ones(SiteMode mode, bool counted) {
    const std::vector<uint32_t> program = {
        a64::br(17),          // 0
        a64::blr(17),         // 1
        a64::ret,             // 2 (x30)
        a64::bl(2),           // 3 a return to ~0 inside a call
        a64::brk,             // 4
        0xaa1103feu,          // 5 mov x30, x17
        a64::ret,             // 6
        a64::add_x(0, 0, 1),  // 7 ordinary code
        a64::svc,             // 8
        a64::brk,
    };
    write_code(kCode, program);
    SiteGuest guest(mode, 0, counted);
    const uint32_t no_code = 0x2000 + static_cast<uint32_t>(Dynarmic::A64::Exception::NoExecuteFault);
    for (int round = 0; round < 3; ++round) {
        for (const uint64_t start : {0, 1, 2, 3}) {
            char what[96];
            std::snprintf(what, sizeof what, "%s to ~0%s", start == 0 ? "br" : start == 1 ? "blr" : start == 2 ? "ret" : "ret in a call", counted ? ", counted" : "");
            guest.reset();
            guest.x(17, ~0ull);
            guest.x(30, ~0ull);
            site_check(mode, what, guest.run(kCode + 4 * start) ? 1 : 0, 0);
            site_check(mode, what, guest.env.exception, no_code);
            site_check(mode, what, guest.jit.GetPC(), ~0ull);
            guest.reset();
            site_check(mode, "code after a branch to ~0", guest.run(kCode + 4 * 7) ? 1 : 0, 1);
            site_check(mode, "code after a branch to ~0", guest.x(0), 1);
        }
    }
}

// Targets that are no code, and an address with a tag: as without the entries.
std::vector<uint64_t> site_test_addresses(SiteMode mode) {
    std::vector<uint64_t> seen;
    const std::vector<uint32_t> program = {
        a64::br(17),           // 0
        a64::brk,
        a64::add_x(0, 0, 1),   // 2
        a64::subs_x(1, 1, 1),  // 3
        a64::b_ne(-4),         // 4
        a64::svc,              // 5
        a64::brk,
    };
    write_code(kCode, program);
    SiteGuest guest(mode);
    for (const uint64_t target : {kCode + 8, uint64_t{0}, uint64_t{0x123456789000}, (kCode + 8) | (0x5aull << 56), kCode + 8, uint64_t{0}, ~uint64_t{0}, kCode + 8}) {
        guest.reset();
        guest.x(1, 10);
        guest.x(17, target);
        const bool completed = guest.run();
        seen.push_back(completed ? 1 : 0);
        seen.push_back(guest.env.exception);
        seen.push_back(guest.jit.GetPC());
        seen.push_back(guest.x(0));
    }
    return seen;
}

// The host code of a loop with one indirect call (or branch), for reading.
int indirect_asm(SiteMode mode, bool call) {
    write_dispatch_program(call, 1, false, false);
    SiteGuest guest(mode);
    set_dispatch_registers(guest, 1, 4);
    guest.run();
    for (const std::string& line : guest.jit.Disassemble()) std::printf("%s\n", line.c_str());
    return 0;
}

// `only_eviction`: the tests of a cache emptied under guest calls and of
// branches to ~0 alone (jitfuzz indirect-evict).
int indirect_test(bool only_eviction) {
    start_watchdog(600, "indirect");
    std::vector<uint64_t> addresses;
    for (const SiteMode mode : kSiteModes) {
        const unsigned before = g_site_failures;
        const auto progress = [mode](const char* test) {
            if (std::getenv("FUZZ_STATS")) std::printf("indirect %-11s %s\n", name_of(mode), test);
            std::fflush(stdout);
        };
        for (const bool counted : {false, true}) {
            progress(counted ? "cache emptied under guest calls, counted" : "cache emptied under guest calls");
            for (const size_t room : {size_t{0}, size_t{16} << 10, size_t{96} << 10}) site_test_eviction(mode, counted, room);
            progress(counted ? "branches to ~0, counted" : "branches to ~0");
            site_test_all_ones(mode, counted);
        }
        if (only_eviction) {
            std::printf("indirect-evict %-11s %s\n", name_of(mode), g_site_failures == before ? "passed" : "FAILED");
            continue;
        }
        progress("dispatch");
        site_test_dispatch(mode);
        progress("invalidation");
        site_test_invalidation(mode);
        progress("fpcr");
        site_test_fpcr(mode);
        progress("halt");
        site_test_halt(mode);
        progress("single steps");
        site_test_step(mode);
        progress("two compiling threads");
        site_test_warm(mode);
        progress("full code cache");
        site_test_cache_full(mode);
        progress("addresses");
        const auto seen = site_test_addresses(mode);
        if (addresses.empty()) addresses = seen;
        for (size_t i = 0; i < seen.size(); ++i) site_check(mode, "targets that are no code, and a tagged one", seen[i], addresses[i]);
        std::printf("indirect %-11s %s\n", name_of(mode), g_site_failures == before ? "passed" : "FAILED");
    }
    std::printf("indirect: %s\n", g_site_failures ? "FAILED" : "passed");
    return g_site_failures ? 1 : 0;
}

// The time of an indirect branch, for each way of finding its target.
int indirect_bench(uint64_t iterations) {
    start_watchdog(900, "indirect-bench");
    struct Case {
        const char* name;
        int kind;  // 0: the dispatch program with br, 1: with blr, 2: a chain of 8 stubs, 3: a call through a stub (an import)
        unsigned targets;
        bool random;
    };
    static const Case cases[] = {
        {"br, one target", 0, 1, false},
        {"br, 8 stubs in a row (each)", 2, 1, false},
        {"bl to a stub that br's (an import)", 3, 1, false},
        {"blr, one target", 1, 1, false},
        {"blr, 2 targets in turn", 1, 2, false},
        {"blr, 4 targets in turn", 1, 4, false},
        {"blr, 4 targets at random", 1, 4, true},
        {"blr, 16 targets at random", 1, 16, true},
        {"br, 8 targets at random (a switch)", 0, 8, true},
        {"br, 64 targets at random", 0, 64, true},
    };
    std::printf("%-38s", "ns per loop iteration");
    for (const SiteMode mode : kSiteModes) std::printf(" %12s", name_of(mode));
    std::printf("\n");
    // One core, and the four ways in turn: other work on the machine then
    // disturbs them alike. The best of the passes counts.
    SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << (GetCurrentProcessorNumber() & 63));
    unsigned failures = 0;
    for (const Case& c : cases) {
        std::printf("%-38s", c.name);
        {
            uint64_t per_iteration = 1, divide = 1;
            if (c.kind == 2) {
                std::vector<uint32_t> program;
                for (int i = 0; i < 8; ++i) {
                    program.push_back(a64::add_x(0, 0, 1));
                    program.push_back(a64::adr(17, 2));
                    program.push_back(a64::br(17));
                }
                program.push_back(a64::subs_x(1, 1, 1));
                program.push_back(a64::b_ne(-static_cast<int32_t>(program.size())));
                program.push_back(a64::svc);
                program.push_back(a64::brk);
                write_code(kCode, program);
                per_iteration = divide = 8;
            } else if (c.kind == 3) {
                reinterpret_cast<uint64_t*>(kTable)[0] = kCode + 6 * 4;
                write_code(kCode, {
                    a64::bl(4),            // 0
                    a64::subs_x(1, 1, 1),  // 1
                    a64::b_ne(-2),         // 2
                    a64::svc,              // 3
                    a64::ldr_x(17, 9, 0),  // 4 the stub
                    a64::br(17),           // 5
                    a64::add_x(0, 0, 1),   // 6 the function
                    a64::ret,              // 7
                });
            } else {
                write_dispatch_program(c.kind == 1, c.targets, c.random, false);
            }
            std::vector<std::unique_ptr<SiteGuest>> guests;
            for (const SiteMode mode : kSiteModes) guests.push_back(std::make_unique<SiteGuest>(mode));
            double best[4] = {1e30, 1e30, 1e30, 1e30};
            bool ok[4] = {true, true, true, true};
            for (int pass = 0; pass < 10; ++pass) {
                for (size_t m = 0; m < 4; ++m) {
                    SiteGuest& guest = *guests[m];
                    const uint64_t n = pass == 0 ? 2000 : iterations / divide / 8;
                    set_dispatch_registers(guest, c.targets, n);
                    LARGE_INTEGER begin, end, frequency;
                    QueryPerformanceCounter(&begin);
                    ok[m] &= guest.run();
                    QueryPerformanceCounter(&end);
                    QueryPerformanceFrequency(&frequency);
                    ok[m] &= guest.x(0) == n * per_iteration;
                    if (pass) best[m] = std::min(best[m], static_cast<double>(end.QuadPart - begin.QuadPart) / static_cast<double>(frequency.QuadPart) * 1e9 /
                                                              static_cast<double>(n * divide));
                }
            }
            for (size_t m = 0; m < 4; ++m) {
                if (!ok[m]) ++failures;
                std::printf(ok[m] ? " %12.2f" : " %11.2f!", best[m]);
            }
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    return failures ? 1 : 0;
}

}  // namespace
#endif  // JITFUZZ_HAS_SITE_DISPATCH

// --- flags that are not stored (UserConfig::omit_dead_flags) ----------------------
// jitfuzz flags-code: a block that leaves its flags out relies on code behind
// it, which can change, and which thousands of blocks can have in common.

#if defined(JITFUZZ_HAS_DEAD_FLAGS) && defined(JITFUZZ_HAS_SITE_DISPATCH)
namespace {

constexpr uint32_t kCmpX1X2 = 0xeb02003fu, kCmpX3X3 = 0xeb03007fu, kCsetX0Eq = 0x9a9f17e0u, kNop = 0xd503201fu;

struct FlagsGuest {
    Env env;
    Dynarmic::ExclusiveMonitor monitor{1};
    Dynarmic::A64::Jit jit;
    static Dynarmic::A64::UserConfig config(Env& env, Dynarmic::ExclusiveMonitor& monitor) {
        auto config = make_config(env, monitor, 0);
        config.omit_dead_flags = true;
        return with_store(config);
    }
    FlagsGuest() : jit(config(env, monitor)) { env.jit = &jit; }
    // From kCode to an svc, with the flags N and V set before.
    bool run(uint64_t x1, uint64_t x2) {
        jit.SetRegisters({});
        jit.SetRegister(1, x1);
        jit.SetRegister(2, x2);
        jit.SetPstate(0x90000000);
        env.faulted = false;
        env.exception = 0;
        jit.SetPC(kCode);
        jit.Run();
        return !env.faulted && !env.exception;
    }
};

int flags_code_test() {
    int failures = 0;
    const auto check = [&](const char* what, uint64_t got, uint64_t expected) {
        if (got == expected) return;
        ++failures;
        std::printf("flags-code: %s: %llu, expected %llu\n", what, static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected));
    };

    // cmp x1, x2; b target; target (on another page, `behind` nops first):
    // cmp x3, x3. The first comparison is dead until the second one becomes a
    // cset, after which it is not. One word is invalidated, or a range that
    // takes in all of the code's pages, or everything.
    constexpr uint32_t target = 0x1800;  // words
    for (const uint32_t behind : {0u, 1u, 9u}) {
        for (const int how : {0, 1, 2}) {
            FlagsGuest guest;
            write_code(kCode, {kCmpX1X2, 0x14000000u | (target - 1)});
            std::vector<uint32_t> words(behind, kNop);
            words.insert(words.end(), {kCmpX3X3, kCsetX0Eq, a64::svc, a64::brk});
            write_code(kCode + 4 * target, words);
            const uint64_t changed = kCode + 4 * (target + behind);
            check("completed", guest.run(1, 2), 1);
            check("both comparisons", guest.jit.GetRegister(0), 1);
            for (const bool dead : {false, true, false}) {
                write_code(changed, {dead ? kCmpX3X3 : kNop});
                if (how == 0) guest.jit.InvalidateCacheRange(changed, 4);
                if (how == 1) guest.jit.InvalidateCacheRange(kCode + 4096, kCodeSize - 4096);
                if (how == 2) guest.jit.ClearCache();
                for (const uint64_t x2 : {2, 1, 3}) {
                    check("completed after the change", guest.run(1, x2), 1);
                    check("the flags after the change", guest.jit.GetRegister(0), dead || x2 == 1);
                }
            }
        }
    }

    // cmp x1, x2; b.eq common; again and again: translating must not get
    // slower with the number of blocks that rely on the common code.
    constexpr uint32_t blocks = 8000, part = blocks / 4;
    std::vector<uint32_t> program;
    for (uint32_t i = 0; i < blocks; ++i) {
        program.push_back(kCmpX1X2);
        program.push_back(0x54000000u | a64::offset19(static_cast<int32_t>(2 * blocks + 1 - program.size())));
    }
    program.insert(program.end(), {a64::svc, kNop, kNop, kNop, kNop, kNop, kCmpX3X3, kCsetX0Eq, a64::svc, a64::brk});
    // Four parts, each with an svc behind it, translated one after another.
    double first = 0, last = 0;
    FlagsGuest guest;
    for (uint32_t p = 0; p < 4; ++p) {
        std::vector<uint32_t> now = program;
        write_code(kCode, now);
        const uint64_t end = kCode + 8ull * part * (p + 1);
        if (p < 3) write_code(end, {a64::svc});
        const auto start = std::chrono::steady_clock::now();
        guest.jit.SetRegisters({});
        guest.jit.SetRegister(2, 1);
        guest.env.faulted = false;
        guest.env.exception = 0;
        guest.jit.SetPC(kCode + 8ull * part * p);
        guest.jit.Run();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        (p ? last : first) = ms;
        check("many blocks", guest.env.faulted || guest.env.exception ? 1 : 0, 0);
        if (p < 3) guest.jit.InvalidateCacheRange(end, 4);
    }
    std::printf("flags-code: %u blocks with a common exit: the first %u in %.0f ms, the last in %.0f ms\n", blocks, part, first, last);
    if (last > 4 * first + 50) {
        ++failures;
        std::printf("flags-code: translation slows down with the number of blocks\n");
    }
    std::printf("flags-code: %s\n", failures ? "FAILED" : "passed");
    return failures ? 1 : 0;
}

#ifdef JITFUZZ_HAS_FALLBACKS_ON_DEMAND
// A new thread that goes on with an ended thread's translator, against the same
// thread with a translator of its own. What the runtime does around the
// translator (GuestCpu in cpu.cpp: ranges queued with a halt, applied when Run
// returned with it) is done here as well.
constexpr uint64_t kRecycleSlot = 0x1000;  // of a program: what a change drops is counted in pages
constexpr uint32_t kRecyclePrograms = 14, kRecycleKept = 3;

struct RecycleGuest {
    Env env;
    size_t processor;
    std::unique_ptr<Dynarmic::A64::Jit> jit;
    std::vector<std::pair<uint64_t, uint64_t>> queued;

    RecycleGuest(Dynarmic::ExclusiveMonitor& monitor, size_t processor) : processor(processor) {
        Dynarmic::A64::UserConfig config = make_config(env, monitor, processor);
        config.omit_dead_flags = config.exclusive_loops_as_atomics = config.guest_call_stack = true;
        config.memory_fallbacks_on_demand = true;
        config.code_cache_size = 32 << 20;
        jit = std::make_unique<Dynarmic::A64::Jit>(config);
        env.jit = jit.get();
    }
    void code_changed(uint64_t address, uint64_t size) {
        queued.push_back({address, size});
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined4);
    }
    void apply() {
        for (auto& [address, size] : queued) jit->InvalidateCacheRange(address, size);
        queued.clear();
    }
    void run() {
        for (;;) {
            const Dynarmic::HaltReason reason = jit->Run();
            if (Dynarmic::Has(reason, Dynarmic::HaltReason::UserDefined4)) apply();
            using enum Dynarmic::HaltReason;
            if (Dynarmic::Has(reason, UserDefined1 | UserDefined2 | UserDefined3)) return;
        }
    }
};

struct RecycleStep {
    int replaced = -1;            // a program replaced before this one runs
    std::vector<uint32_t> words;  // by this
    uint32_t program = 0;
    bool all_registers = false;  // or only those the programs need, over what is there
    std::array<uint64_t, 31> x{};
    std::array<Dynarmic::A64::Vector, 32> v{};
    std::optional<uint32_t> pstate, fpcr;
    uint64_t memory_seed = 0;
};

void recycle_write(uint32_t program, const std::vector<uint32_t>& words) {
    auto* at = reinterpret_cast<uint32_t*>(kCode + kRecycleSlot * program);
    std::memset(at, 0, kRecycleSlot);
    std::memcpy(at, words.data(), words.size() * 4);
}

uint64_t recycle_hash(RecycleGuest& guest) {
    Dynarmic::A64::Jit& jit = *guest.jit;
    const auto x = jit.GetRegisters();
    const auto v = jit.GetVectors();
    const uint64_t rest[] = {jit.GetSP(), jit.GetPC(), jit.GetPstate(), jit.GetFpcr(), jit.GetFpsr(), guest.env.exception, guest.env.device};
    return fnv(fnv(fnv(0xcbf29ce484222325ull, x.data(), sizeof x), v.data(), sizeof v), rest, sizeof rest);
}

int recycle_test(uint32_t threads, uint64_t seed) {
    Rng rng{seed * 0x9e3779b97f4a7c15ull + 0x1234567};
    Dynarmic::ExclusiveMonitor monitor(kRecycleKept + 1);
    uint32_t replaced = 0;
    // The first four are about what a thread can leave behind: an exclusive
    // load without its store, a store without its load, a call that did not
    // return, and a return to behind that call.
    const auto make_program = [&](uint32_t program) -> std::vector<uint32_t> {
        const uint32_t version = 0xd2800000u | ((++replaced & 0xffff) << 5);  // movz x0, #version
        constexpr uint32_t kSvc = 0xd4000001u;
        switch (program) {
            case 0: return {version, 0xc85ffc00u | (kBaseReg << 5) | 1, kSvc};             // ldaxr x1, [base]
            case 1: return {version, 0xc802fc00u | (kBaseReg << 5) | 3, kSvc};             // stlxr w2, x3, [base]
            case 2: return {0x94000003u, version, kSvc, kSvc};                             // bl +12
            case 3: return {0xd65f03c0u};                                                  // ret
            default: break;
        }
        Rng own{rng.next() | 1};
        Generator generator{own, 20 + own.below(60), 0x7f, {}};
        generator.generate();
        return generator.code;
    };
    std::vector<std::vector<uint32_t>> programs;
    for (uint32_t i = 0; i < kRecyclePrograms; ++i) {
        programs.push_back(make_program(i));
        if (programs.back().size() * 4 > kRecycleSlot) return std::fprintf(stderr, "a program is too long\n"), 3;
        recycle_write(i, programs.back());
    }
    std::vector<std::unique_ptr<RecycleGuest>> kept;
    for (uint32_t i = 0; i < kRecycleKept; ++i) kept.push_back(std::make_unique<RecycleGuest>(monitor, i));

    uint64_t new_compiled = 0, kept_compiled = 0, steps_run = 0, compared = 0, given_up = 0;
    int failures = 0;
    auto* arena = reinterpret_cast<uint64_t*>(kArena);
    // The state behind every step; nothing after one that faulted, which only
    // asks the translator to stop at some point.
    const auto run_thread = [&](RecycleGuest& guest, const std::vector<RecycleStep>& steps, bool is_kept, std::vector<uint64_t>& hashes) {
        for (const RecycleStep& step : steps) {
            if (step.replaced >= 0) {
                const auto program = static_cast<uint32_t>(step.replaced);
                recycle_write(program, step.words);
                if (is_kept) for (auto& other : kept) other->code_changed(kCode + kRecycleSlot * program, kRecycleSlot);
                else guest.code_changed(kCode + kRecycleSlot * program, kRecycleSlot);
            }
            Rng memory{step.memory_seed | 1};
            for (uint64_t i = 0; i < kArenaSize / 8; ++i) arena[i] = memory.next();
            Dynarmic::A64::Jit& jit = *guest.jit;
            if (step.all_registers) {
                jit.SetRegisters(step.x);
                jit.SetVectors(step.v);
            }
            for (const uint32_t r : {kIndexReg, kDriftReg, kBaseReg, kDeviceReg}) jit.SetRegister(r, step.x[r]);
            if (step.program == 3) jit.SetRegister(30, kCode + kRecycleSlot * 2 + 4);
            if (step.pstate) jit.SetPstate(*step.pstate);
            if (step.fpcr) jit.SetFpcr(*step.fpcr);
            jit.SetSP(kArena + 0x18000);
            jit.SetPC(kCode + kRecycleSlot * step.program);
            guest.env.exception = 0;
            guest.run();
            if (guest.env.faulted) return;
            hashes.push_back(fnv(recycle_hash(guest), arena, kArenaSize));
        }
    };
    for (uint32_t thread = 0; thread < threads && failures < 10; ++thread) {
        // Programs replaced while no thread has the translators. Some hear of
        // it by a queued range, some had taken the range over already and
        // never ran again.
        for (uint32_t changes = rng.chance(50) ? 0 : 1 + rng.below(2); changes; --changes) {
            const uint32_t program = rng.below(kRecyclePrograms);
            programs[program] = make_program(program);
            recycle_write(program, programs[program]);
            for (auto& guest : kept) {
                guest->code_changed(kCode + kRecycleSlot * program, kRecycleSlot);
                if (rng.chance(40)) guest->apply();
            }
        }
        std::vector<RecycleStep> steps(1 + rng.below(8));
        for (RecycleStep& step : steps) {
            if (rng.chance(6)) {
                step.replaced = static_cast<int>(rng.below(kRecyclePrograms));
                step.words = make_program(static_cast<uint32_t>(step.replaced));
            }
            step.program = rng.chance(40) ? rng.below(4) : rng.below(kRecyclePrograms);
            step.all_registers = rng.chance(50);
            for (auto& r : step.x) r = interesting(rng);
            for (auto& r : step.v) r = {interesting_double(rng), interesting(rng)};
            step.x[kIndexReg] = rng.below(64);
            step.x[kDriftReg] = kArena + 0x8000;
            step.x[kBaseReg] = kArena + 0x10000;
            step.x[kDeviceReg] = kDevice + 0x8000;
            if (rng.chance(40)) step.pstate = rng.below(16) << 28;
            if (rng.chance(30)) step.fpcr = rng.chance(50) ? 0 : 0x03c00000;  // blocks are made per FPCR
            step.memory_seed = rng.next();
        }

        RecycleGuest own(monitor, kRecycleKept);
        const uint32_t which = rng.below(kRecycleKept);
        RecycleGuest& guest = *kept[which];
        monitor.ClearProcessor(own.processor);
        monitor.ClearProcessor(guest.processor);
        axrb::recycle_jit(*guest.jit);
        if (!guest.queued.empty()) guest.jit->HaltExecution(Dynarmic::HaltReason::UserDefined4);
        guest.env.device = 0;
        const auto differs = [&](const char* where, size_t step) {
            std::printf("FAIL thread %u (seed %llu), translator %u, step %zu, program %u: %s\n", thread, static_cast<unsigned long long>(seed), which,
                        step, step < steps.size() ? steps[step].program : 0, where);
            ++failures;
        };
        if (recycle_hash(own) != recycle_hash(guest)) differs("not the state of a new translator", 0);

        std::vector<uint64_t> expected, got;
        const uint64_t compiled_before = guest.env.compiled;
        run_thread(own, steps, false, expected);
        for (uint32_t i = 0; i < kRecyclePrograms; ++i) recycle_write(i, programs[i]);
        run_thread(guest, steps, true, got);
        for (const RecycleStep& step : steps)
            if (step.replaced >= 0) programs[static_cast<size_t>(step.replaced)] = step.words;
        for (uint32_t i = 0; i < kRecyclePrograms; ++i) recycle_write(i, programs[i]);  // (a fault left some out)
        new_compiled += own.env.compiled;
        kept_compiled += guest.env.compiled - compiled_before;
        steps_run += steps.size();
        compared += got.size();
        if (expected.size() != got.size()) differs("a fault in one of them only", std::min(expected.size(), got.size()));
        for (size_t i = 0; i < std::min(expected.size(), got.size()); ++i) {
            if (expected[i] == got[i]) continue;
            differs("another state", i);
            break;
        }
        if (guest.env.faulted || guest.env.exception) {  // the runtime keeps no such translator
            kept[which] = std::make_unique<RecycleGuest>(monitor, which);
            ++given_up;
        } else if (rng.chance(30)) {
            guest.jit->HaltExecution(rng.chance(50) ? Dynarmic::HaltReason::UserDefined1 : Dynarmic::HaltReason::UserDefined2);
        }
    }
    std::printf("recycle: %u threads, %llu of %llu programs compared, blocks translated by new translators %llu, by kept ones %llu, %llu given up\n",
                threads, static_cast<unsigned long long>(compared), static_cast<unsigned long long>(steps_run),
                static_cast<unsigned long long>(new_compiled), static_cast<unsigned long long>(kept_compiled), static_cast<unsigned long long>(given_up));
    if (kept_compiled * 5 > new_compiled * 4) {
        std::printf("FAIL the kept translators hardly had any use of what they had translated\n");
        ++failures;
    }
    std::printf(failures ? "RECYCLE_FAIL\n" : "RECYCLE_PASS\n");
    return failures ? 1 : 0;
}
#endif
}  // namespace
#endif

static int run(int argc, char** argv) {
#ifdef JITFUZZ_HAS_BLOCK_STORE
    if (argc >= 2 && std::strcmp(argv[1], "stored-damage") == 0)
        return Store::get() ? Store::get()->damage(argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1, argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 20) : 2;
#endif
    const bool flags_command = argc >= 2 && std::strcmp(argv[1], "flags-code") == 0;
    const bool exclusive_command = argc >= 2 && std::strncmp(argv[1], "exclusive", 9) == 0;
    const bool indirect_command = argc >= 2 && std::strncmp(argv[1], "indirect", 8) == 0;
    const bool recycle_command = argc >= 2 && std::strcmp(argv[1], "recycle") == 0;
    if (argc >= 2 && (flags_command || exclusive_command || indirect_command || recycle_command || std::strcmp(argv[1], "lse-stress") == 0)) {
        if (!VirtualAlloc(reinterpret_cast<void*>(kArena), kArenaSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) ||
            !VirtualAlloc(reinterpret_cast<void*>(kCode), kCodeSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
            std::fprintf(stderr, "cannot map the test arenas\n");
            return 3;
        }
        if (flags_command) {
#if defined(JITFUZZ_HAS_DEAD_FLAGS) && defined(JITFUZZ_HAS_SITE_DISPATCH)
            return flags_code_test();
#else
            std::printf("flags-code: this Dynarmic has no UserConfig::omit_dead_flags\n");
            return 0;
#endif
        }
        if (indirect_command) {
#ifdef JITFUZZ_HAS_SITE_DISPATCH
            std::setvbuf(stdout, nullptr, _IOLBF, 1 << 12);
            if (!std::strcmp(argv[1], "indirect")) return indirect_test(false);
            if (!std::strcmp(argv[1], "indirect-evict")) return indirect_test(true);
            if (!std::strcmp(argv[1], "indirect-bench")) return indirect_bench(argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 20000000);
            // indirect-asm [MODE 0-3: table, sites, table+calls, sites+calls] [br|blr]
            if (!std::strcmp(argv[1], "indirect-asm"))
                return indirect_asm(kSiteModes[argc > 2 ? std::atoi(argv[2]) & 3 : 3], !(argc > 3 && !std::strcmp(argv[3], "br")));
            std::fprintf(stderr, "usage: jitfuzz indirect | indirect-bench [ITERATIONS]\n");
            return 2;
#else
            std::printf("indirect: this Dynarmic has no UserConfig::indirect_branch_site_cache\n");
            return 0;
#endif
        }
        if (recycle_command) {
#if defined(JITFUZZ_HAS_DEAD_FLAGS) && defined(JITFUZZ_HAS_FALLBACKS_ON_DEMAND) && defined(JITFUZZ_HAS_SITE_DISPATCH)
            return recycle_test(argc > 2 ? static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 0)) : 2000, argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 1);
#else
            std::printf("recycle: this Dynarmic is not AXRB's\n");
            return 0;
#endif
        }
        if (!exclusive_command)
            return lse_stress(argc > 2 ? static_cast<unsigned>(std::atoi(argv[2])) : 4, argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 200000);
        // [MODE] [THREADS] [ITERATIONS]
        int at = 2;
        ExclusiveMode mode = default_exclusive_mode();
        if (argc > at && !(argv[at][0] >= '0' && argv[at][0] <= '9')) {
            const auto named = parse_exclusive_mode(argv[at++]);
            if (!named) {
                std::fprintf(stderr, "mode: strict, strict-callbacks or unsafe\n");
                return 2;
            }
            mode = *named;
        }
        std::setvbuf(stdout, nullptr, _IOLBF, 1 << 12);
        const unsigned threads = std::min(16u, std::max(1u, argc > at ? static_cast<unsigned>(std::atoi(argv[at])) : 4u));
        const std::string command = argv[1];
        if (command == "exclusive") return exclusive_test(mode);
        if (command == "exclusive-stress") return exclusive_stress(mode, threads, argc > at + 1 ? std::strtoull(argv[at + 1], nullptr, 0) : 200000);
        if (command == "exclusive-asm") return exclusive_asm(mode, argc > at ? static_cast<unsigned>(std::atoi(argv[at])) : 8);
        if (command == "exclusive-bench") return exclusive_bench(mode, threads, argc > at + 1 ? std::strtoull(argv[at + 1], nullptr, 0) : 2000000);
        std::fprintf(stderr, "usage: jitfuzz exclusive|exclusive-stress|exclusive-bench|exclusive-asm [MODE] [THREADS] [ITERATIONS]\n");
        return 2;
    }
    if (argc < 3) {
        std::fprintf(stderr, "usage: jitfuzz SEED COUNT [INDEX]\n");
        return 2;
    }
    const uint64_t seed = std::strtoull(argv[1], nullptr, 0);
    const uint32_t count = static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 0));
    const int dump = argc > 3 ? std::atoi(argv[3]) : -1;
    const char* length_text = std::getenv("FUZZ_LENGTH");
    const uint32_t length = length_text ? static_cast<uint32_t>(std::atoi(length_text)) : 40;
    uint32_t classes = 0;
    if (const char* only = std::getenv("FUZZ_ONLY")) {
        static const char* const names[] = {"int", "mem", "branch", "fp", "simd", "atomic", "lse", "flags", "lanes", "forms"};
        for (uint32_t i = 0; i < std::size(names); ++i)
            if (std::strstr(only, names[i])) classes |= 1u << i;
        if (std::strstr(only, "structures")) classes |= 0x400;
    }
    if (!(classes & 0x7f)) classes |= 0x7f;  // (flags, lanes, forms, structures: among all the others)

    if (!VirtualAlloc(reinterpret_cast<void*>(kArena), kArenaSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(reinterpret_cast<void*>(kCode), kCodeSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
        std::fprintf(stderr, "cannot map the test arenas\n");
        return 3;
    }

    Env env;
    Dynarmic::ExclusiveMonitor monitor(1);
    static std::mutex jit_lock;  // of the pointer: the watchdog below uses it
    static std::unique_ptr<Dynarmic::A64::Jit> current;
    const auto new_jit = [&] {
        std::lock_guard<std::mutex> held(jit_lock);
        current = std::make_unique<Dynarmic::A64::Jit>(with_store(make_config(env, monitor, 0)));
        env.jit = current.get();
    };
    new_jit();
    // What faulted in one program is translated otherwise in all that follow, and
    // not stored: with a store, each has a translator of its own.
    const bool jit_each = std::getenv("FUZZ_STORE") != nullptr;

    // A program that does not end (a translator fault, or a generator mistake)
    // is stopped and reported as such.
    static std::atomic<uint64_t> started{0};
    static std::atomic<bool> timed_out{false};
    std::thread([] {
        for (;;) {
            Sleep(250);
            const uint64_t since = started.load();
            if (since && GetTickCount64() - since > 3000) {
                timed_out = true;
                std::lock_guard<std::mutex> held(jit_lock);
                current->HaltExecution(Dynarmic::HaltReason::UserDefined4);
            }
            // The translated code does not test for the halt (upstream's returns
            // and indirect branches never do): nothing more can run here.
            if (since && GetTickCount64() - since > 15000) {
                std::puts("hang");
                std::fflush(stdout);
                std::_Exit(4);
            }
        }
    }).detach();
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);

    Rng rng{seed * 0x9e3779b97f4a7c15ull + 0x1234567};
    for (uint32_t index = 0; index < count; ++index) {
        if (jit_each && index) new_jit();
        Dynarmic::A64::Jit& jit = *current;
        Rng program_rng{rng.next() | 1};
        Generator generator{program_rng, length, classes, {}};
        generator.generate();

        // FUZZ_STOP_AT=n ends the program before instruction n; FUZZ_NOP=i,j,... removes instructions (for narrowing a failure down).
        if (const char* stop = std::getenv("FUZZ_STOP_AT"); stop && dump >= 0 && static_cast<size_t>(std::atoi(stop)) < generator.code.size())
            generator.code[static_cast<size_t>(std::atoi(stop))] = 0xd4000001u;
        if (const char* nops = std::getenv("FUZZ_NOP"); nops && dump >= 0) {
            for (const char* at = nops; *at;) {
                char* end = nullptr;
                const unsigned long i = std::strtoul(at, &end, 10);
                if (end == at) break;
                if (i < generator.code.size()) generator.code[i] = 0xd503201fu;
                at = *end ? end + 1 : end;
            }
        }

        // Fresh code, memory and registers.
        store_scope(seed << 32 | index);
        jit.InvalidateCacheRange(kCode, kCodeSize);
        std::memset(reinterpret_cast<void*>(kCode), 0, generator.code.size() * 4 + 64);
        std::memcpy(reinterpret_cast<void*>(kCode), generator.code.data(), generator.code.size() * 4);
        auto* arena = reinterpret_cast<uint64_t*>(kArena);
        for (uint64_t i = 0; i < kArenaSize / 8; ++i) arena[i] = (i & 7) == 0 ? interesting(program_rng) : program_rng.next();
        std::array<uint64_t, 31> x;
        for (auto& r : x) r = interesting(program_rng);
        x[kIndexReg] = program_rng.below(64);
        x[kDriftReg] = kArena + 0x8000;
        x[kBaseReg] = kArena + 0x10000;
        x[kDeviceReg] = kDevice + 0x8000;
        if (classes & 0x400) x[kAddressReg] = kArena + 0x10000 + program_rng.below(320);
        std::array<Dynarmic::A64::Vector, 32> v;
        for (auto& r : v) r = {program_rng.chance(50) ? interesting_double(program_rng) : interesting(program_rng), interesting(program_rng)};
        if (classes & 0x200)
            for (int i = 0; i < 6; ++i) v[i] = interesting_numbers(program_rng);
        jit.SetRegisters(x);
        jit.SetVectors(v);
        jit.SetSP(kArena + 0x18000);
        jit.SetPC(kCode);
        jit.SetPstate((program_rng.below(16)) << 28);
        // Mostly the default rounding mode; sometimes another, flush-to-zero or default NaN.
        uint32_t fpcr = 0;
        if (program_rng.chance(20)) fpcr |= program_rng.below(4) << 22;
        if (program_rng.chance(10)) fpcr |= 1u << 24;
        if (program_rng.chance(10)) fpcr |= 1u << 25;
        if (classes & 0x200) fpcr = program_rng.below(16) << 22;  // every mode
        jit.SetFpcr(fpcr);
        jit.SetFpsr(0);
        jit.ClearExclusiveState();
        env.faulted = false;
        env.exception = 0;
        env.device = 0;

        if (dump >= 0 && static_cast<uint32_t>(dump) == index && std::getenv("FUZZ_PRINT_FIRST")) {
            std::printf("code");
            for (uint32_t word : generator.code) std::printf(" %08x", word);
            std::printf("\n");
            std::fflush(stdout);
        }
        timed_out = false;
        started = GetTickCount64();
        jit.Run();
        started = 0;
        if (timed_out) {
            if (dump < 0) std::printf("%u timeout\n", index);
            else if (static_cast<uint32_t>(dump) == index) {
                std::printf("code");
                for (uint32_t word : generator.code) std::printf(" %08x", word);
                std::printf("\ntimeout\n");
                return 0;
            }
            continue;
        }

        sample_store(with_store(make_config(env, monitor, 0)));

        State state{};
        state.x = jit.GetRegisters();
        state.sp = jit.GetSP();
        state.pc = jit.GetPC();
        state.pstate = jit.GetPstate() & 0xf0000000u;
        state.fpcr = jit.GetFpcr();
        state.v = jit.GetVectors();
        state.flags = env.exception | (env.faulted ? 0x80000000u : 0);
        uint64_t h = 0xcbf29ce484222325ull;
        h = fnv(h, state.x.data(), sizeof state.x);
        h = fnv(h, &state.sp, 8);
        h = fnv(h, &state.pc, 8);
        h = fnv(h, &state.pstate, 4);
        h = fnv(h, state.v.data(), sizeof state.v);
        h = fnv(h, &state.flags, 4);
        h = fnv(h, &env.device, 8);
        // An estimate is a division on the host, which may be inexact, or, of
        // the unused lanes, overflow or divide by zero.
        if (classes & 0x200) {
            state.fpsr = jit.GetFpsr() & (generator.estimates ? ~0x16u : ~0u);
            h = fnv(h, &state.fpsr, 4);
        }
        const uint64_t memory = fnv(0xcbf29ce484222325ull, arena, kArenaSize);
        h = fnv(h, &memory, 8);
        // An access outside the arena only asks the translator to stop, which
        // it does at its next check for that: where differs between builds, so
        // nothing but the fact is compared.
        if (env.faulted) h = 0xfa017edull;
        if (dump < 0) {
            std::printf("%u %016llx\n", index, static_cast<unsigned long long>(h));
            std::fflush(stdout);
        } else if (static_cast<uint32_t>(dump) == index) {
            std::printf("code");
            for (uint32_t word : generator.code) std::printf(" %08x", word);
            std::printf("\nfpsr %08x", state.fpsr);
            std::printf("\nfpcr %08x flags %08x pc +%llx sp +%llx nzcv %x memory %016llx device %016llx\n", fpcr, state.flags,
                        static_cast<unsigned long long>(state.pc - kCode), static_cast<unsigned long long>(state.sp - kArena),
                        state.pstate >> 28, static_cast<unsigned long long>(memory), static_cast<unsigned long long>(env.device));
            for (int i = 0; i < 31; ++i) std::printf("x%-2d %016llx\n", i, static_cast<unsigned long long>(state.x[i]));
            for (int i = 0; i < 32; ++i)
                std::printf("v%-2d %016llx %016llx\n", i, static_cast<unsigned long long>(state.v[i][1]), static_cast<unsigned long long>(state.v[i][0]));
            // The first differing memory words are found by diffing these.
            for (uint64_t i = 0; i < kArenaSize / 8; ++i) {
                static uint64_t line_hash = 0;
                line_hash = fnv(line_hash ? line_hash : 0xcbf29ce484222325ull, &arena[i], 8);
                if ((i & 0x1ff) == 0x1ff) {
                    std::printf("mem +%05llx %016llx\n", static_cast<unsigned long long>((i - 0x1ff) * 8), static_cast<unsigned long long>(line_hash));
                    line_hash = 0;
                }
            }
            return 0;
        }
    }
    if (std::getenv("FUZZ_STATS"))
        std::fprintf(stderr, "model executed %llu instructions, %llu atomic callbacks\n", static_cast<unsigned long long>(env.interpreted),
                     static_cast<unsigned long long>(env.atomic_callbacks));
    return 0;
}

int main(int argc, char** argv) { return finish_store(run(argc, argv)); }
