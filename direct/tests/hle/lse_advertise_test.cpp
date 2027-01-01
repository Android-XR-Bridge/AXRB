// The opt-in advertisement of the LSE atomics (src/hle/lse_advertise.h) and
// what it makes guests execute: ID_AA64ISAR0 and CASP in the fallback
// interpreter (src/fallback.cpp, linked into this test with the CPU stubbed).
//
//   cl /std:c++20 /EHsc /O2 /I direct/src /DWIN32_LEAN_AND_MEAN /DNOMINMAX
//      direct/tests/hle/lse_advertise_test.cpp direct/src/fallback.cpp
#include "cpu.h"
#include "hle/lse_advertise.h"
#include "linux.h"
#include "log.h"
#include "platform/atomics.h"
#include "platform/faults.h"
#include "platform/os.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

// --- the CPU the interpreter acts on ------------------------------------------
namespace {
uint64_t g_x[31], g_sp, g_pc;
int g_signal;
uint64_t g_fault_address;
}  // namespace

namespace axrb {
uint64_t get_reg(GuestThread&, int index) { return g_x[index]; }
void set_reg(GuestThread&, int index, uint64_t value) { g_x[index] = value; }
uint64_t get_sp(GuestThread&) { return g_sp; }
void set_pc(GuestThread&, uint64_t pc) { g_pc = pc; }
void cpu_raise(GuestThread&, int signal, int, uint64_t address, uint64_t) {
    g_signal = signal;
    g_fault_address = address;
}
uint64_t cntpct() { return 0; }
std::string describe_address(uint64_t) { return "test"; }
void log_write(LogLevel, const char*, const char*, ...) {}
void log_flush() {}
[[noreturn]] void fatal(const char*, ...) { std::abort(); }
}  // namespace axrb

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

// CASP{A}{L}: 0 sz 001000 0 L 1 Rs o0 11111 Rn Rt
constexpr uint32_t casp(bool wide, bool acquire, bool release, int rs, int rn, int rt) {
    return 0x08207c00u | (wide ? 1u << 30 : 0) | (acquire ? 1u << 22 : 0) | (release ? 1u << 15 : 0) |
           (static_cast<uint32_t>(rs) << 16) | (static_cast<uint32_t>(rn) << 5) | static_cast<uint32_t>(rt);
}
// MRS Xt, ID_AA64ISAR0_EL1 (S3_0_C0_C6_0)
constexpr uint32_t mrs_isar0(int rt) { return 0xd5380600u | static_cast<uint32_t>(rt); }

bool run(axrb::GuestThread& thread, uint32_t instruction) {
    g_signal = 0;
    g_pc = 0x1000;
    const bool known = axrb::interpret_instruction(thread, 0x1000, instruction);
    return known && !g_signal && g_pc == 0x1004;
}

void set_environment(const char* lse, const char* translator) {
    axrb::os::set_environment("AXRB_DIRECT_HLE_LSE", lse);
    axrb::os::set_environment("AXRB_DIRECT_TRANSLATOR", translator);
}

}  // namespace

int main() {
    using namespace axrb;
    using namespace axrb::hle;
#ifndef _WIN32
    faults::install([](uint64_t, bool) { return false; });
#endif
    // The stubs above never look at the thread (its constructor lives in threads.cpp).
    alignas(GuestThread) static unsigned char thread_storage[sizeof(GuestThread)];
    GuestThread& thread = *reinterpret_cast<GuestThread*>(thread_storage);

    // --- the rule ---------------------------------------------------------------
    check(!lse_wanted(nullptr, nullptr), "unset: off");
    check(!lse_wanted("", nullptr), "empty: off");
    check(!lse_wanted("0", nullptr), "0: off");
    check(!lse_wanted("10", nullptr) && !lse_wanted("yes", nullptr) && !lse_wanted("true", nullptr), "only \"1\" turns it on");
    check(lse_wanted("1", nullptr) && lse_wanted("1", "") && lse_wanted("1", "dynarmic"), "1 on Dynarmic: on");
    check(!lse_wanted("1", "digitalis"), "never on Digitalis");
    check(!lse_wanted("1", "something-else"), "never on an unknown translator");

    // --- the three reports --------------------------------------------------------
    constexpr uint64_t base_hwcap = 0xff;  // fp ... crc32
    static_assert(lse_hwcap(base_hwcap, false) == 0xff);
    static_assert(lse_hwcap(base_hwcap, true) == 0x1ff);
    static_assert(lse_hwcap(0x1ff, false) == 0xff);
    static_assert(kHwcapAtomics == linux_abi::HWCAP_ATOMICS_);
    constexpr uint64_t base_isar0 = (2ull << 4) | (1ull << 8) | (1ull << 12) | (1ull << 16);
    static_assert(lse_isar0(base_isar0, false) == base_isar0);
    static_assert(lse_isar0(base_isar0, true) == (base_isar0 | (2ull << 20)));
    static_assert(lse_isar0(base_isar0 | (0xfull << 20), false) == base_isar0);
    check(lse_cpuinfo_features("fp crc32", false) == "fp crc32", "cpuinfo without atomics");
    check(lse_cpuinfo_features("fp crc32", true) == "fp crc32 atomics", "cpuinfo with atomics");

    // --- the decision, as fallback.cpp reports it ------------------------------------
    // Nothing decided (the ART-based mode never calls the HLE libc): no LSE,
    // whatever the environment says.
    set_environment("1", nullptr);
    check(!lse_advertised(), "off until the HLE libc decides");
    check(run(thread, mrs_isar0(3)) && g_x[3] == base_isar0, "ID_AA64ISAR0 without LSE before the decision");

    set_environment("1", "digitalis");
    check(!lse_decide_from_environment() && !lse_advertised(), "environment: Digitalis stays off");
    check(run(thread, mrs_isar0(3)) && g_x[3] == base_isar0, "ID_AA64ISAR0 without LSE on Digitalis");

    set_environment(nullptr, nullptr);
    check(!lse_decide_from_environment() && !lse_advertised(), "environment: default off");
    check(run(thread, mrs_isar0(3)) && g_x[3] == base_isar0, "ID_AA64ISAR0 without LSE by default");

    set_environment("1", "dynarmic");
    check(lse_decide_from_environment() && lse_advertised(), "environment: on");
    check(run(thread, mrs_isar0(3)) && g_x[3] == (base_isar0 | (2ull << 20)), "ID_AA64ISAR0 with Atomic = 2");
    check(((g_x[3] >> 20) & 0xf) == 2 && lse_hwcap(base_hwcap, lse_advertised()) & kHwcapAtomics, "HWCAP and ISAR0 agree");

    // --- CASP, which the translator leaves to the interpreter ---------------------------
    alignas(16) static uint64_t cell[2];
    {  // 64-bit pair, match: memory takes Xt:Xt+1, Xs:Xs+1 keep the old value.
        cell[0] = 0x1111111111111111ull, cell[1] = 0x2222222222222222ull;
        g_x[0] = cell[0], g_x[1] = cell[1], g_x[2] = 0xaaaaaaaaaaaaaaaaull, g_x[3] = 0xbbbbbbbbbbbbbbbbull;
        g_x[4] = reinterpret_cast<uint64_t>(cell);
        check(run(thread, casp(true, true, true, 0, 4, 2)), "CASPAL X executes");
        check(cell[0] == 0xaaaaaaaaaaaaaaaaull && cell[1] == 0xbbbbbbbbbbbbbbbbull, "CASPAL X match: stored, low half first");
        check(g_x[0] == 0x1111111111111111ull && g_x[1] == 0x2222222222222222ull, "CASPAL X match: old value returned");
    }
    {  // 64-bit pair, mismatch in the high half only: nothing stored, both halves returned.
        cell[0] = 0x1111111111111111ull, cell[1] = 0x2222222222222222ull;
        g_x[0] = cell[0], g_x[1] = 0x2222222222222223ull, g_x[2] = 7, g_x[3] = 8;
        check(run(thread, casp(true, false, false, 0, 4, 2)), "CASP X executes");
        check(cell[0] == 0x1111111111111111ull && cell[1] == 0x2222222222222222ull, "CASP X mismatch: memory unchanged");
        check(g_x[0] == 0x1111111111111111ull && g_x[1] == 0x2222222222222222ull, "CASP X mismatch: memory's value returned");
    }
    {  // 32-bit pair: the upper halves of the registers are ignored and cleared.
        cell[0] = 0x2222222211111111ull, cell[1] = 0x5555555555555555ull;
        g_x[0] = 0xdead000011111111ull, g_x[1] = 0xbeef000022222222ull;
        g_x[2] = 0xffff0000aaaaaaaaull, g_x[3] = 0xffff0000bbbbbbbbull;
        check(run(thread, casp(false, true, false, 0, 4, 2)), "CASPA W executes");
        check(cell[0] == 0xbbbbbbbbaaaaaaaaull && cell[1] == 0x5555555555555555ull, "CASPA W match: 8 bytes stored, no more");
        check(g_x[0] == 0x11111111ull && g_x[1] == 0x22222222ull, "CASPA W: results zero-extended");
        g_x[0] = 0x11111111ull, g_x[1] = 0x22222222ull;
        check(run(thread, casp(false, false, true, 0, 4, 2)), "CASPL W executes");
        check(cell[0] == 0xbbbbbbbbaaaaaaaaull, "CASPL W mismatch: memory unchanged");
        check(g_x[0] == 0xaaaaaaaaull && g_x[1] == 0xbbbbbbbbull, "CASPL W mismatch: memory's value returned");
    }
    {  // The base register is SP for Rn = 31, and a tagged address is untagged.
        cell[0] = 1, cell[1] = 2;
        g_sp = reinterpret_cast<uint64_t>(cell) | (0xb4ull << 56);
        g_x[0] = 1, g_x[1] = 2, g_x[2] = 3, g_x[3] = 4;
        check(run(thread, casp(true, false, false, 0, 31, 2)) && cell[0] == 3 && cell[1] == 4, "CASP at [sp], tagged");
    }
    {  // Odd Rs or Rt is undefined; a bad address is SIGSEGV with nothing changed.
        g_signal = 0;
        check(!interpret_instruction(thread, 0x1000, casp(true, false, false, 1, 4, 2)), "CASP with odd Rs is undefined");
        check(!interpret_instruction(thread, 0x1000, casp(true, false, false, 0, 4, 3)), "CASP with odd Rt is undefined");
        g_x[0] = 1, g_x[1] = 2, g_x[4] = 0x10;
        g_pc = 0x1000;
        check(interpret_instruction(thread, 0x1000, casp(true, false, false, 0, 4, 2)) && g_signal == linux_abi::SIGSEGV_ &&
                  g_fault_address == 0x10 && g_pc == 0x1000 && g_x[0] == 1 && g_x[1] == 2,
              "CASP on an unmapped address raises SIGSEGV");
        g_x[4] = reinterpret_cast<uint64_t>(cell);
    }
    {  // Atomicity against a host compare-and-swap of the same 16 bytes (what
       // another guest thread's CASP or exclusive pair store is): a counter in
       // each half, both incremented together, must never tear or lose a count.
        cell[0] = 0, cell[1] = 0;
        constexpr int kEach = 200000;
        std::atomic<bool> go{false};
        std::thread other([&] {
            while (!go.load()) {}
            for (int i = 0; i < kEach; ++i) {
                uint64_t seen[2] = {cell[0], cell[1]};
                while (!atomics::compare_exchange_pair(reinterpret_cast<uint64_t>(cell), seen, seen[0] + 1, seen[1] + 1)) {}
            }
        });
        go.store(true);
        bool torn = false;
        for (int i = 0; i < kEach; ++i) {
            g_x[0] = cell[0], g_x[1] = g_x[0];
            for (;;) {
                const uint64_t low = g_x[0], high = g_x[1];
                g_x[2] = low + 1, g_x[3] = high + 1;
                g_pc = 0x1000;
                if (!interpret_instruction(thread, 0x1000, casp(true, true, true, 0, 4, 2))) {
                    torn = true;
                    break;
                }
                if (g_x[0] != g_x[1]) torn = true;
                if (g_x[0] == low && g_x[1] == high) break;
            }
        }
        other.join();
        check(!torn, "CASP never observes a torn pair");
        check(cell[0] == 2ull * kEach && cell[1] == 2ull * kEach, "CASP loses no update against a concurrent 128-bit CAS");
    }

    if (failures) return 1;
    std::printf("lse advertise: ok\n");
    return 0;
}
