#pragma once
// What the loader passes to an arm64 IFUNC resolver, as bionic does from API
// level 30 on (NDK 29.0.14206865, sys/ifunc.h):
//
//   x0 = getauxval(AT_HWCAP) | _IFUNC_ARG_HWCAP
//   x1 = a pointer to an __ifunc_arg_t the resolver can read
//
// _IFUNC_ARG_HWCAP promises the second argument, so it is never set with a
// null x1: resolvers (compiler-rt's and libc's own among them) read
// _hwcap2 through it without a check.
#include <cstddef>
#include <cstdint>

namespace axrb::hle {

// _IFUNC_ARG_HWCAP
constexpr uint64_t kIfuncArgHwcap = 1ull << 62;

// __ifunc_arg_t of an LP64 guest: three unsigned long.
struct IfuncArg {
    uint64_t size;    // _size: sizeof(__ifunc_arg_t)
    uint64_t hwcap;   // _hwcap: getauxval(AT_HWCAP)
    uint64_t hwcap2;  // _hwcap2: getauxval(AT_HWCAP2)
};
static_assert(sizeof(IfuncArg) == 24 && alignof(IfuncArg) == 8);
static_assert(offsetof(IfuncArg, size) == 0 && offsetof(IfuncArg, hwcap) == 8 && offsetof(IfuncArg, hwcap2) == 16);

struct IfuncCall {
    uint64_t x0, x1;
};

// Fills `block` (guest-readable memory of sizeof(IfuncArg)) and returns the two
// arguments of the resolver. `hwcap` and `hwcap2` are what getauxval reports.
inline IfuncCall ifunc_call(IfuncArg* block, uint64_t hwcap, uint64_t hwcap2) {
    block->size = sizeof(IfuncArg);
    block->hwcap = hwcap;
    block->hwcap2 = hwcap2;
    return {hwcap | kIfuncArgHwcap, reinterpret_cast<uint64_t>(block)};
}

}  // namespace axrb::hle
