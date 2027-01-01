// Whether the HLE runtime tells the guest that the CPU has the ARMv8.1 LSE
// atomics (CAS, CASP, LD<op>, SWP), and the three places that say so, which
// must agree: AT_HWCAP (getauxval, and the argument of IFUNC resolvers),
// ID_AA64ISAR0_EL1 (the MRS that Linux emulates) and /proc/cpuinfo.
//
// Code built with -moutline-atomics (the NDK's default) asks once, in a
// constructor of each library (compiler-rt's __aarch64_have_lse_atomics, from
// getauxval(AT_HWCAP)), and then runs every atomic operation either as one LSE
// instruction or as an exclusive load and store. Under the HLE runtime's
// global exclusive monitor (cpu.cpp, strict exclusive stores) the pair is the
// expensive one; the translator makes one host instruction of an LSE atomic.
//
// Off unless AXRB_DIRECT_HLE_LSE=1, and only for the HLE runtime on Dynarmic
// (AXRB_DIRECT_TRANSLATOR unset or "dynarmic"): the ART-based mode and
// Digitalis never advertise it. Not the default yet: an LSE atomic is a host
// compare-and-swap that the exclusive monitor does not see, so an exclusive
// pair in one library (inline atomics, -mno-outline-atomics, the libc
// companion) does not notice an A-B-A sequence of LSE atomics in another on
// the same word. No test covers that mix.
//
// Header-only: the HLE libc decides (register_libc_misc, before any guest code
// runs, so before every constructor and IFUNC resolver), fallback.cpp and
// sysroot.cpp read the decision; in the ART-based mode nothing decides and it
// stays off.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace axrb::hle {

constexpr uint64_t kHwcapAtomics = 1ull << 8;      // HWCAP_ATOMICS
constexpr uint64_t kIsar0AtomicShift = 20;         // ID_AA64ISAR0_EL1.Atomic, bits 23:20
constexpr uint64_t kIsar0AtomicLse = 2;            // 0b0010: the LSE atomics are implemented

// The rule alone: `setting` is AXRB_DIRECT_HLE_LSE, `translator` AXRB_DIRECT_TRANSLATOR.
inline bool lse_wanted(const char* setting, const char* translator) {
    if (!setting || std::strcmp(setting, "1") != 0) return false;
    return !translator || !*translator || !std::strcmp(translator, "dynarmic");
}

inline std::atomic<bool> g_lse_advertised{false};

// What fallback.cpp and sysroot.cpp report. False until the HLE libc decided.
inline bool lse_advertised() { return g_lse_advertised.load(std::memory_order_relaxed); }

// Called once by the HLE libc while it registers getauxval.
inline bool lse_decide_from_environment() {
    const bool on = lse_wanted(std::getenv("AXRB_DIRECT_HLE_LSE"), std::getenv("AXRB_DIRECT_TRANSLATOR"));
    g_lse_advertised.store(on, std::memory_order_relaxed);
    return on;
}

constexpr uint64_t lse_hwcap(uint64_t hwcap, bool lse) { return lse ? hwcap | kHwcapAtomics : hwcap & ~kHwcapAtomics; }

constexpr uint64_t lse_isar0(uint64_t isar0, bool lse) {
    const uint64_t without = isar0 & ~(0xfull << kIsar0AtomicShift);
    return lse ? without | (kIsar0AtomicLse << kIsar0AtomicShift) : without;
}

// The "Features" list of /proc/cpuinfo: Linux prints "atomics" after "crc32".
inline std::string lse_cpuinfo_features(const std::string& features, bool lse) {
    return lse ? features + " atomics" : features;
}

}  // namespace axrb::hle
