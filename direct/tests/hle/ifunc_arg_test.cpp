// The arguments of an arm64 IFUNC resolver (src/hle/ifunc_arg.h): the loader
// once passed _IFUNC_ARG_HWCAP with a null second argument, which a resolver
// written against sys/ifunc.h dereferences.
//
//   cl /std:c++20 /EHsc /O2 /I direct/src direct/tests/hle/ifunc_arg_test.cpp
#include "hle/ifunc_arg.h"

#include <cstdio>
#include <cstring>

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

// sys/ifunc.h of NDK 29.0.14206865, as an LP64 guest compiles it.
typedef struct __ifunc_arg_t {
    unsigned long long _size;
    unsigned long long _hwcap;
    unsigned long long _hwcap2;
} __ifunc_arg_t;
#define _IFUNC_ARG_HWCAP (1ULL << 62)

constexpr uint64_t kHwcapAtomics = 1ull << 8;  // HWCAP_ATOMICS
constexpr uint64_t kHwcap2Bti = 1ull << 17;    // HWCAP2_BTI

// A resolver as guests write them: no null check on the second argument when
// the first one has _IFUNC_ARG_HWCAP (compiler-rt's __init_cpu_features_resolver
// reads _hwcap2 that way).
struct Seen {
    bool has_arg;
    uint64_t size, hwcap, hwcap2;
};
Seen resolver(uint64_t x0, uint64_t x1) {
    Seen seen{};
    seen.hwcap = x0 & ~_IFUNC_ARG_HWCAP;
    if (!(x0 & _IFUNC_ARG_HWCAP)) return seen;
    const auto* arg = reinterpret_cast<const __ifunc_arg_t*>(x1);
    seen.has_arg = true;
    seen.size = arg->_size;
    // A field is only there when _size covers it.
    if (arg->_size >= offsetof(__ifunc_arg_t, _hwcap2) + sizeof arg->_hwcap2) seen.hwcap2 = arg->_hwcap2;
    if (arg->_hwcap != seen.hwcap) seen.has_arg = false;
    return seen;
}

}  // namespace

int main() {
    using namespace axrb::hle;

    // --- the layout the guest reads ---------------------------------------------
    static_assert(kIfuncArgHwcap == _IFUNC_ARG_HWCAP);
    static_assert(sizeof(IfuncArg) == sizeof(__ifunc_arg_t) && sizeof(IfuncArg) == 24);
    static_assert(offsetof(IfuncArg, size) == offsetof(__ifunc_arg_t, _size));
    static_assert(offsetof(IfuncArg, hwcap) == offsetof(__ifunc_arg_t, _hwcap));
    static_assert(offsetof(IfuncArg, hwcap2) == offsetof(__ifunc_arg_t, _hwcap2));

    // --- the call -----------------------------------------------------------------
    constexpr uint64_t hwcap = 0xff | kHwcapAtomics, hwcap2 = kHwcap2Bti;
    IfuncArg block;
    std::memset(&block, 0xa5, sizeof block);
    const IfuncCall call = ifunc_call(&block, hwcap, hwcap2);
    check(call.x0 == (hwcap | _IFUNC_ARG_HWCAP), "x0 is AT_HWCAP with _IFUNC_ARG_HWCAP");
    check(call.x1 != 0, "_IFUNC_ARG_HWCAP never comes with a null __ifunc_arg_t");
    check(call.x1 == reinterpret_cast<uint64_t>(&block), "x1 is the block");
    check(block.size == sizeof(__ifunc_arg_t), "_size is sizeof(__ifunc_arg_t)");
    check(block.hwcap == hwcap, "_hwcap is AT_HWCAP, without the flag");
    check(block.hwcap2 == hwcap2, "_hwcap2 is AT_HWCAP2");

    const Seen seen = resolver(call.x0, call.x1);
    check(seen.has_arg && seen.size == 24, "a resolver finds the structure");
    check(seen.hwcap == hwcap && seen.hwcap2 == hwcap2, "a resolver reads both words as getauxval reports them");

    // What the runtime advertises today: no AT_HWCAP2 feature, LSE off.
    const IfuncCall plain = ifunc_call(&block, 0xff, 0);
    const Seen plain_seen = resolver(plain.x0, plain.x1);
    check(plain_seen.has_arg && plain_seen.hwcap == 0xff && plain_seen.hwcap2 == 0, "no HWCAP2 feature: the structure is still there");
    check(!(plain_seen.hwcap & kHwcapAtomics), "no LSE unless AT_HWCAP has it");

    if (failures) return 1;
    std::printf("ifunc_arg_test: ok\n");
    return 0;
}
