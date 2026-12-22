#pragma once
// IEEE binary128 (AArch64's long double) in integer arithmetic: the host has
// no such type. Nothing here touches the floating-point environment, so the
// results do not depend on the rounding mode the guest left in MXCSR;
// narrowing always rounds to nearest, ties to even.

#include "abi.h"

#include <bit>
#include <cstdint>
#include <cstring>

namespace axrb::hle::quad {

inline constexpr uint64_t kSignBit = 1ull << 63;
inline constexpr uint64_t kExponentMask = 0x7fffull << 48;   // of hi
inline constexpr uint64_t kFractionHiMask = (1ull << 48) - 1;  // of hi: the top 48 of 112 fraction bits
inline constexpr uint64_t kQuietBit = 1ull << 47;            // of hi

inline bool is_nan(Quad q) { return (q.hi & kExponentMask) == kExponentMask && ((q.hi & kFractionHiMask) | q.lo); }
inline bool is_zero(Quad q) { return !((q.hi & ~kSignBit) | q.lo); }

// -1, 0 or 1 as a < b, a == b or a > b (the zeros are equal); neither is a NaN.
inline int compare(Quad a, Quad b) {
    const bool a_zero = is_zero(a), b_zero = is_zero(b);
    if (a_zero && b_zero) return 0;
    const bool a_neg = (a.hi >> 63) && !a_zero, b_neg = (b.hi >> 63) && !b_zero;
    if (a_neg != b_neg) return a_neg ? -1 : 1;
    const uint64_t a_hi = a.hi & ~kSignBit, b_hi = b.hi & ~kSignBit;
    const int magnitude = a_hi != b_hi ? (a_hi < b_hi ? -1 : 1) : a.lo != b.lo ? (a.lo < b.lo ? -1 : 1) : 0;
    return a_neg ? -magnitude : magnitude;
}

// The nearest double, ties to even: overflow gives an infinity, results below
// the smallest normal double are subnormal or zero. A NaN keeps its sign and
// the top of its payload and comes back quiet.
inline double to_double(Quad q) {
    const uint64_t sign = q.hi & kSignBit;
    const int exponent = static_cast<int>((q.hi >> 48) & 0x7fff);
    const uint64_t fraction_hi = q.hi & kFractionHiMask;
    uint64_t bits;
    if (exponent == 0x7fff) {
        bits = sign | (0x7ffull << 52);
        if (fraction_hi | q.lo) bits |= (1ull << 51) | (fraction_hi << 4) | (q.lo >> 60);
    } else if (exponent == 0) {
        // Zero, or a subnormal quad: below 2^-16382, far under half of the
        // smallest double.
        bits = sign;
    } else {
        // The significand 1.f as the 113-bit integer hi:lo; the double keeps
        // its top 53 bits, fewer where the result is subnormal.
        const uint64_t hi = fraction_hi | (1ull << 48);
        const uint64_t lo = q.lo;
        const int e = exponent - 16383 + 1023;  // the double's biased exponent, before rounding
        if (e >= 0x7ff) {
            bits = sign | (0x7ffull << 52);
        } else {
            const int shift = e >= 1 ? 60 : 61 - e;  // 60..113 matter; beyond, under half a step
            uint64_t kept = 0;
            if (shift <= 113) {
                kept = shift < 64 ? (hi << (64 - shift)) | (lo >> shift) : hi >> (shift - 64);
                const int half_at = shift - 1;  // 59..112
                const bool half = half_at < 64 ? (lo >> half_at) & 1 : (hi >> (half_at - 64)) & 1;
                const bool below = half_at < 64 ? (lo & ((1ull << half_at) - 1)) != 0
                                   : half_at == 64 ? lo != 0
                                                   : (lo | (hi & ((1ull << (half_at - 64)) - 1))) != 0;
                if (half && (below || (kept & 1))) ++kept;
            }
            // `kept` holds the leading 1 at bit 52 for a normal result, so it
            // adds one to the exponent field; a carry out of the fraction
            // adds another, up to the infinity's encoding.
            bits = sign | ((static_cast<uint64_t>(e >= 1 ? e - 1 : 0) << 52) + kept);
        }
    }
    double d;
    std::memcpy(&d, &bits, 8);
    return d;
}

// Exact: every double is a quad. A NaN keeps its sign and payload and comes
// back quiet.
inline Quad from_double(double d) {
    uint64_t bits;
    std::memcpy(&bits, &d, 8);
    const uint64_t sign = bits & kSignBit;
    const int exponent = static_cast<int>((bits >> 52) & 0x7ff);
    uint64_t fraction = bits & ((1ull << 52) - 1);
    uint64_t e;
    if (exponent == 0x7ff) {
        e = 0x7fff;
        if (fraction) fraction |= 1ull << 51;
    } else if (exponent == 0) {
        if (!fraction) return {0, sign};
        // A subnormal double: bring its leading 1 up to bit 52.
        const int shift = std::countl_zero(fraction) - 11;
        fraction = (fraction << shift) & ((1ull << 52) - 1);
        e = static_cast<uint64_t>(1 - 1023 + 16383 - shift);
    } else {
        e = static_cast<uint64_t>(exponent - 1023 + 16383);
    }
    return {fraction << 60, sign | (e << 48) | (fraction >> 4)};
}

// nextafterl: the quad one step from x towards y. y itself (its sign, for
// zeros) where they are equal; a NaN argument comes back quiet.
inline Quad next_after(Quad x, Quad y) {
    if (is_nan(x)) return {x.lo, x.hi | kQuietBit};
    if (is_nan(y)) return {y.lo, y.hi | kQuietBit};
    const int order = compare(x, y);
    if (!order) return y;
    // The smallest subnormal, on y's side of zero.
    if (is_zero(x)) return {1, order < 0 ? 0 : kSignBit};
    // Below the sign the encoding orders magnitudes as a 127-bit integer:
    // one up from the largest finite value is the infinity, one down from the
    // smallest subnormal is the zero of x's sign.
    const bool negative = x.hi >> 63;
    Quad r = x;
    if ((order < 0) != negative) {
        if (++r.lo == 0) ++r.hi;
    } else {
        if (r.lo-- == 0) --r.hi;
    }
    return r;
}

}  // namespace axrb::hle::quad
