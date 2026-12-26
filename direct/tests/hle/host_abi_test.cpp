// Host-side test of the HLE call ABI (abi.h), quad.h, libm.cpp and libc_memory.cpp:
// the real sources run against a fake HostCall (registers and stack in plain
// arrays), with no translator and no guest. Needs only mimalloc besides:
//   cl /std:c++20 /EHsc /MT /I direct/src /I third_party/mimalloc/include
//      direct/tests/hle/host_abi_test.cpp direct/src/hle/libm.cpp direct/src/hle/libc_memory.cpp
//      third_party/mimalloc/src/static.c advapi32.lib bcrypt.lib
// Prints HOST_ABI_PASS, or one line per failed check and a nonzero exit code.

#include <cfloat>

#include "hle/libc.h"
#include "hle/quad.h"
#include "log.h"
#include "memory.h"

#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace {

int g_failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++g_failures; \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        } \
    } while (0)

// The fake cpu.
uint64_t g_x[31];
axrb::Vec128 g_v[32];
uint64_t g_sp;
alignas(16) uint64_t g_stack[32];
std::map<std::string, axrb::HostFunction> g_functions;

axrb::GuestThread& thread() {
    static uint64_t tls[8];
    // Never constructed (that takes the kernel): only tpidr is used, for errno.
    alignas(axrb::GuestThread) static unsigned char storage[sizeof(axrb::GuestThread)];
    axrb::GuestThread& t = *reinterpret_cast<axrb::GuestThread*>(storage);
    t.tpidr = reinterpret_cast<uint64_t>(tls + 4);
    return t;
}

void reset_call() {
    std::memset(g_x, 0, sizeof g_x);
    std::memset(g_v, 0, sizeof g_v);
    std::memset(g_stack, 0, sizeof g_stack);
    g_sp = reinterpret_cast<uint64_t>(g_stack);
}
void run(const axrb::HostFunction& fn) {
    static const axrb::HostCall::Registers registers{g_x, &g_sp, &g_v[0][0]};
    axrb::HostCall call(thread(), registers, 0);
    fn(call);
}
void run(const char* name) {
    auto it = g_functions.find(name);
    if (it == g_functions.end()) {
        ++g_failures;
        std::printf("FAIL: %s is not exported\n", name);
        return;
    }
    run(it->second);
}
void set_f(int i, float f) {
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    g_v[i] = {bits | 0xdeadbeef00000000ull, 0};  // the upper bits of the register are not the argument
}
void set_d(int i, double d) {
    uint64_t bits;
    std::memcpy(&bits, &d, 8);
    g_v[i] = {bits, 0};
}
void set_q(int i, axrb::hle::Quad q) { g_v[i] = {q.lo, q.hi}; }
float ret_f() {
    float f;
    uint32_t bits = static_cast<uint32_t>(g_v[0][0]);
    std::memcpy(&f, &bits, 4);
    return f;
}
double ret_d() {
    double d;
    std::memcpy(&d, &g_v[0][0], 8);
    return d;
}
uint64_t bits_of(double d) {
    uint64_t b;
    std::memcpy(&b, &d, 8);
    return b;
}
uint32_t bits_of(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}
int& guest_errno() { return *axrb::hle::libc::errno_location(thread()); }

using axrb::hle::Quad;
constexpr Quad kQuadOne{0, 0x3fff000000000000ull};
constexpr Quad kQuadAboveOne{1, 0x3fff000000000000ull};          // 1 + 2^-112
constexpr Quad kQuadBelowOne{~0ull, 0x3ffeffffffffffffull};      // 1 - 2^-113
constexpr Quad kQuadInf{0, 0x7fff000000000000ull};
constexpr Quad kQuadNan{0, 0x7fff800000000000ull};
constexpr Quad kQuadMinusZero{0, 0x8000000000000000ull};
constexpr Quad kQuadTiny{1, 0};                                   // the smallest positive quad
Quad negate(Quad q) { return {q.lo, q.hi ^ (1ull << 63)}; }

// ---------------------------------------------------------------------------
// abi.h

uint64_t g_seen_ints[12];
double g_seen_doubles[10];
float g_seen_float;
Quad g_seen_quad;

int many_ints(int a, int64_t b, uint8_t c, int d, int e, int f, int g, int h, int64_t i, int j, const char* k) {
    const int64_t all[] = {a, b, c, d, e, f, g, h, i, j};
    for (int n = 0; n < 10; ++n) g_seen_ints[n] = static_cast<uint64_t>(all[n]);
    g_seen_ints[10] = reinterpret_cast<uint64_t>(k);
    return -7;
}
double mixed(double a, int x, double b, double c, double d, double e, double f, double g, double h, double i, float j,
             int y) {
    const double all[] = {a, b, c, d, e, f, g, h, i};
    for (int n = 0; n < 9; ++n) g_seen_doubles[n] = all[n];
    g_seen_float = j;
    g_seen_ints[0] = static_cast<uint64_t>(x);
    g_seen_ints[1] = static_cast<uint64_t>(y);
    return a + i;
}
void stack_quad(double, double, double, double, double, double, double, double, int, int, int, int, int, int, int, int,
                int ninth, Quad q, int after) {
    g_seen_ints[0] = static_cast<uint64_t>(ninth);
    g_seen_ints[1] = static_cast<uint64_t>(after);
    g_seen_quad = q;
}
int variadic(int count, axrb::hle::VarArgs& rest) {
    // What a nested guest call (or anything else moving the thread's SP)
    // does before the variadic arguments are read.
    g_sp += 4096;
    for (int n = 0; n < count; ++n) g_seen_ints[n] = rest.next_int();
    g_seen_doubles[0] = rest.next_double();
    return count;
}
float one_float(float x) { return x * 2; }
void no_arguments() {}
bool returns_bool() { return true; }
int8_t returns_narrow() { return -2; }

void test_abi() {
    using axrb::hle::bind;

    // Register-only calls never read SP.
    reset_call();
    set_f(0, 1.5f);
    run(bind<&one_float>());
    CHECK(ret_f() == 3.0f);
    CHECK(g_v[0][1] == 0 && (g_v[0][0] >> 32) == 0);

    reset_call();
    run(bind<&no_arguments>());
    run(bind<&returns_bool>());
    CHECK(g_x[0] == 1);
    run(bind<&returns_narrow>());
    CHECK(g_x[0] == ~1ull);

    reset_call();
    float s = 0, c = 0;
    set_f(0, 0.75f);
    g_x[0] = reinterpret_cast<uint64_t>(&s);
    g_x[1] = reinterpret_cast<uint64_t>(&c) | 0xb400000000000000ull;  // a tagged pointer
    run("sincosf");
    CHECK(s == std::sin(0.75f) && c == std::cos(0.75f));

    // Integer arguments beyond x7 come from the stack, in order.
    reset_call();
    for (int n = 0; n < 8; ++n) g_x[n] = 0xffffffff00000000ull | static_cast<uint32_t>(100 + n);
    g_x[1] = 0x123456789abcdefull;
    g_stack[0] = 0x1122334455667788ull;
    g_stack[1] = 0xffffffff00000000ull | 109;
    g_stack[2] = 0xab00000000001000ull;
    run(bind<&many_ints>());
    CHECK(g_seen_ints[0] == 100 && g_seen_ints[1] == 0x123456789abcdefull && g_seen_ints[2] == 102);
    CHECK(g_seen_ints[7] == 107 && g_seen_ints[8] == 0x1122334455667788ull && g_seen_ints[9] == 109);
    CHECK(g_seen_ints[10] == 0x1000);
    CHECK(g_x[0] == static_cast<uint64_t>(int64_t{-7}));

    // Floating-point and integer arguments allocate independently.
    reset_call();
    for (int n = 0; n < 8; ++n) set_d(n, n + 0.5);
    g_x[0] = 11;
    g_x[1] = 22;
    const double ninth = 8.5;
    std::memcpy(&g_stack[0], &ninth, 8);
    const float tenth = 9.25f;
    g_stack[1] = 0xdeadbeef00000000ull;
    std::memcpy(&g_stack[1], &tenth, 4);
    run(bind<&mixed>());
    for (int n = 0; n < 9; ++n) CHECK(g_seen_doubles[n] == n + 0.5);
    CHECK(g_seen_float == 9.25f && g_seen_ints[0] == 11 && g_seen_ints[1] == 22);
    CHECK(ret_d() == 9.0);

    // A quad on the stack is 16-byte aligned.
    reset_call();
    g_stack[0] = 9;
    g_stack[1] = 0x5555;  // padding
    g_stack[2] = kQuadAboveOne.lo;
    g_stack[3] = kQuadAboveOne.hi;
    g_stack[4] = 77;
    run(bind<&stack_quad>());
    CHECK(g_seen_ints[0] == 9 && g_seen_ints[1] == 77);
    CHECK(g_seen_quad.lo == kQuadAboveOne.lo && g_seen_quad.hi == kQuadAboveOne.hi);

    // Variadic arguments are read from the call's SP even when the function
    // has moved the thread's SP since.
    reset_call();
    g_x[0] = 9;
    for (int n = 1; n < 8; ++n) g_x[n] = static_cast<uint64_t>(n);
    g_stack[0] = 8;
    g_stack[1] = 9;
    set_d(0, 2.5);
    run(bind<&variadic>());
    for (int n = 0; n < 9; ++n) CHECK(g_seen_ints[n] == static_cast<uint64_t>(n + 1));
    CHECK(g_seen_doubles[0] == 2.5);
}

// ---------------------------------------------------------------------------
// quad.h

constexpr Quad kQuadMax{~0ull, 0x7ffeffffffffffffull};
constexpr Quad kQuadMinNormal{0, 0x0001000000000000ull};
constexpr Quad kQuadMaxSubnormal{~0ull, 0x0000ffffffffffffull};
bool same(Quad a, Quad b) { return a.lo == b.lo && a.hi == b.hi; }
// 1.f * 2^exponent, the fraction given as its top 64 bits.
Quad make_quad(int exponent, uint64_t fraction_top = 0, uint64_t fraction_rest = 0) {
    return {(fraction_top << 48) | (fraction_rest >> 16), (static_cast<uint64_t>(exponent + 16383) << 48) | (fraction_top >> 16)};
}
uint64_t narrowed(Quad q) { return bits_of(axrb::hle::quad::to_double(q)); }

void test_quad() {
    namespace quad = axrb::hle::quad;
    const double inf = std::numeric_limits<double>::infinity();

    // Every double survives the round trip bit for bit.
    for (double d : {0.0, -0.0, 1.0, -1.0, 1.0 + DBL_EPSILON, 0.1, -1e300, DBL_MAX, -DBL_MAX, DBL_MIN, DBL_MIN / 2,
                     DBL_TRUE_MIN, -DBL_TRUE_MIN, 3 * DBL_TRUE_MIN, DBL_MIN - DBL_TRUE_MIN, inf, -inf}) {
        CHECK(narrowed(quad::from_double(d)) == bits_of(d));
    }
    CHECK(same(quad::from_double(1.0), kQuadOne));
    CHECK(same(quad::from_double(-0.0), kQuadMinusZero));
    CHECK(same(quad::from_double(inf), kQuadInf));
    CHECK(same(quad::from_double(DBL_TRUE_MIN), make_quad(-1074)));
    CHECK(same(quad::from_double(3 * DBL_TRUE_MIN), make_quad(-1073, 1ull << 63)));
    CHECK(same(quad::from_double(DBL_MAX), make_quad(1023, ~0ull << 12)));

    // NaNs keep sign and payload, and come back quiet.
    double payload_nan, signalling_nan;
    const uint64_t payload_bits = 0xfff8000000000abcull, signalling_bits = 0x7ff0000000000001ull;
    std::memcpy(&payload_nan, &payload_bits, 8);
    std::memcpy(&signalling_nan, &signalling_bits, 8);
    CHECK(same(quad::from_double(payload_nan), Quad{0xcull << 60, 0xffff8000000000abull}));
    CHECK(narrowed(quad::from_double(payload_nan)) == payload_bits);
    CHECK(same(quad::from_double(signalling_nan), Quad{1ull << 60, 0x7fff800000000000ull}));
    CHECK(quad::is_nan(quad::from_double(signalling_nan)) && !quad::is_nan(kQuadInf) && !quad::is_nan(kQuadMax));
    CHECK(narrowed(Quad{1, 0x7fff000000000000ull}) == 0x7ff8000000000000ull);  // a payload below the double's
    CHECK(narrowed(kQuadNan) == 0x7ff8000000000000ull);
    CHECK(narrowed(kQuadInf) == bits_of(inf) && narrowed(negate(kQuadInf)) == bits_of(-inf));

    // Narrowing rounds to nearest, ties to even.
    CHECK(narrowed(kQuadAboveOne) == bits_of(1.0));
    CHECK(narrowed(kQuadBelowOne) == bits_of(1.0));  // the carry reaches the exponent
    CHECK(narrowed(make_quad(0, 1ull << 11)) == bits_of(1.0));                          // 1 + ulp/2: to even, down
    CHECK(narrowed(make_quad(0, 1ull << 11, 1ull << 16)) == bits_of(1.0 + DBL_EPSILON));  // just above the tie
    CHECK(narrowed(make_quad(0, (1ull << 11) - 1, ~0ull)) == bits_of(1.0));             // just below it
    CHECK(narrowed(make_quad(0, 3ull << 11)) == bits_of(1.0 + 2 * DBL_EPSILON));        // 1 + 1.5 ulp: to even, up
    CHECK(narrowed(make_quad(0, 1ull << 12)) == bits_of(1.0 + DBL_EPSILON));
    CHECK(narrowed(negate(make_quad(0, 3ull << 11))) == bits_of(-1.0 - 2 * DBL_EPSILON));

    // The overflow boundary: DBL_MAX plus half a step is the tie, and goes up.
    CHECK(narrowed(make_quad(1023, ~0ull << 12)) == bits_of(DBL_MAX));
    CHECK(narrowed(make_quad(1023, (~0ull << 11) - 1, ~0ull)) == bits_of(DBL_MAX));
    CHECK(narrowed(make_quad(1023, ~0ull << 11)) == bits_of(inf));
    CHECK(narrowed(negate(make_quad(1023, ~0ull << 11))) == bits_of(-inf));
    CHECK(narrowed(make_quad(1024)) == bits_of(inf));
    CHECK(narrowed(kQuadMax) == bits_of(inf) && narrowed(negate(kQuadMax)) == bits_of(-inf));

    // Subnormal results, down to the tie under the smallest double.
    CHECK(narrowed(make_quad(-1022)) == bits_of(DBL_MIN));
    CHECK(narrowed(make_quad(-1023)) == bits_of(DBL_MIN / 2));
    CHECK(narrowed(make_quad(-1023, ~0ull << 12)) == bits_of(DBL_MIN));              // (2^53-1) half steps: to even, up
    CHECK(narrowed(make_quad(-1023, ~0ull << 13)) == bits_of(DBL_MIN - DBL_TRUE_MIN));  // exact
    CHECK(narrowed(make_quad(-1023, (~0ull << 13) | (1ull << 11))) == bits_of(DBL_MIN - DBL_TRUE_MIN));
    CHECK(narrowed(make_quad(-1074)) == bits_of(DBL_TRUE_MIN));
    CHECK(narrowed(make_quad(-1074, 1ull << 63)) == bits_of(2 * DBL_TRUE_MIN));      // 1.5 steps: to even, up
    CHECK(narrowed(make_quad(-1073, 1ull << 62)) == bits_of(2 * DBL_TRUE_MIN));      // 2.5 steps: to even, down
    CHECK(narrowed(make_quad(-1073, 1ull << 62, 1ull << 16)) == bits_of(3 * DBL_TRUE_MIN));
    CHECK(narrowed(make_quad(-1074, (1ull << 63) - 1, ~0ull)) == bits_of(DBL_TRUE_MIN));
    CHECK(narrowed(make_quad(-1075)) == 0);                                           // half a step: to even, zero
    CHECK(narrowed(make_quad(-1075, 0, 1ull << 16)) == bits_of(DBL_TRUE_MIN));
    CHECK(narrowed(negate(make_quad(-1075, 0, 1ull << 16))) == bits_of(-DBL_TRUE_MIN));
    CHECK(narrowed(make_quad(-1075, ~0ull, ~0ull)) == bits_of(DBL_TRUE_MIN));
    CHECK(narrowed(make_quad(-1076, ~0ull, ~0ull)) == 0);
    CHECK(narrowed(negate(make_quad(-1075))) == bits_of(-0.0));
    CHECK(narrowed(make_quad(-1200)) == 0 && narrowed(kQuadMinNormal) == 0);
    CHECK(narrowed(kQuadTiny) == 0 && narrowed(kQuadMaxSubnormal) == 0);
    CHECK(narrowed(negate(kQuadTiny)) == bits_of(-0.0) && narrowed(kQuadMinusZero) == bits_of(-0.0));
    // Each subnormal exponent against the host's own scaling of 1.75.
    for (int e = -1080; e <= -1018; ++e) CHECK(narrowed(make_quad(e, 3ull << 62)) == bits_of(std::ldexp(1.75, e)));

    CHECK(quad::compare(kQuadOne, kQuadAboveOne) == -1 && quad::compare(kQuadAboveOne, kQuadOne) == 1);
    CHECK(quad::compare(negate(kQuadOne), negate(kQuadAboveOne)) == 1 && quad::compare(kQuadOne, kQuadOne) == 0);
    CHECK(quad::compare(Quad{}, kQuadMinusZero) == 0 && quad::compare(kQuadMinusZero, kQuadTiny) == -1);
    CHECK(quad::compare(negate(kQuadTiny), Quad{}) == -1 && quad::compare(kQuadInf, kQuadMax) == 1);
    CHECK(quad::compare(negate(kQuadInf), negate(kQuadMax)) == -1 && quad::compare(negate(kQuadOne), kQuadTiny) == -1);
}

// ---------------------------------------------------------------------------
// libm.cpp

Quad call_qq(const char* name, Quad x, Quad y) {
    reset_call();
    set_q(0, x);
    set_q(1, y);
    run(name);
    return {g_v[0][0], g_v[0][1]};
}
double call_scalbln(const char* name, double x, int64_t e) {
    reset_call();
    set_d(0, x);
    g_x[0] = static_cast<uint64_t>(e);
    run(name);
    return ret_d();
}
float call_nexttowardf(float x, Quad y) {
    reset_call();
    set_f(0, x);
    set_q(1, y);
    run("nexttowardf");
    return ret_f();
}
double call_nexttoward(double x, Quad y) {
    reset_call();
    set_d(0, x);
    set_q(1, y);
    run("nexttoward");
    return ret_d();
}
int64_t call_d_to_int(const char* name, double x) {
    reset_call();
    set_d(0, x);
    run(name);
    return static_cast<int64_t>(g_x[0]);
}
int64_t call_f_to_int(const char* name, float x) {
    reset_call();
    set_f(0, x);
    run(name);
    return static_cast<int64_t>(g_x[0]);
}
int call_lgamma_sign(double x) {
    reset_call();
    int sign = 0;
    set_d(0, x);
    g_x[0] = reinterpret_cast<uint64_t>(&sign);
    run("lgamma_r");
    CHECK(ret_d() == std::lgamma(x) || (ret_d() != ret_d() && x != x));
    return sign;
}

void test_libm() {
    const double inf = std::numeric_limits<double>::infinity();
    const float inff = std::numeric_limits<float>::infinity();

    // scalbln's exponent is a 64-bit long in the guest.
    CHECK(call_scalbln("scalbln", 3.0, 4) == 48.0);
    CHECK(call_scalbln("scalbln", 48.0, -4) == 3.0);
    CHECK(call_scalbln("scalbln", 1.0, int64_t{1} << 32) == inf);
    CHECK(call_scalbln("scalbln", 1.0, (int64_t{1} << 32) + 3) == inf);
    CHECK(call_scalbln("scalbln", -1.0, INT64_MAX) == -inf);
    CHECK(call_scalbln("scalbln", 1.0, -(int64_t{1} << 32)) == 0.0);
    CHECK(call_scalbln("scalbln", 1.0, (int64_t{-1} << 32) + 3) == 0.0);
    CHECK(std::signbit(call_scalbln("scalbln", -1.0, INT64_MIN)));
    CHECK(call_scalbln("scalbln", 0.0, INT64_MAX) == 0.0);
    CHECK(call_scalbln("scalbln", DBL_TRUE_MIN, 1074 + 1023) == 0x1p1023);
    reset_call();
    set_f(0, 1.0f);
    g_x[0] = uint64_t{1} << 32;
    run("scalblnf");
    CHECK(ret_f() == inff);
    reset_call();
    set_f(0, 3.0f);
    g_x[0] = 2;
    run("scalblnf");
    CHECK(ret_f() == 12.0f);
    reset_call();
    set_q(0, kQuadOne);
    g_x[0] = uint64_t{1} << 40;
    run("scalblnl");
    CHECK(g_v[0][0] == kQuadInf.lo && g_v[0][1] == kQuadInf.hi);

    // nexttoward compares at long double precision.
    CHECK(call_nexttowardf(1.0f, kQuadAboveOne) == std::nextafter(1.0f, 2.0f));
    CHECK(call_nexttowardf(1.0f, kQuadBelowOne) == std::nextafter(1.0f, 0.0f));
    CHECK(call_nexttowardf(1.0f, kQuadOne) == 1.0f);
    CHECK(call_nexttowardf(-1.0f, negate(kQuadAboveOne)) == std::nextafter(-1.0f, -2.0f));
    CHECK(call_nexttowardf(-1.0f, negate(kQuadBelowOne)) == std::nextafter(-1.0f, 0.0f));
    CHECK(call_nexttowardf(-1.0f, kQuadTiny) == std::nextafter(-1.0f, 0.0f));
    CHECK(call_nexttowardf(0.0f, kQuadTiny) == FLT_TRUE_MIN);
    CHECK(call_nexttowardf(0.0f, negate(kQuadTiny)) == -FLT_TRUE_MIN);
    CHECK(bits_of(call_nexttowardf(0.0f, kQuadMinusZero)) == 0x80000000u);
    CHECK(bits_of(call_nexttowardf(-0.0f, Quad{})) == 0u);
    CHECK(call_nexttowardf(FLT_MAX, kQuadInf) == inff);
    CHECK(call_nexttowardf(inff, kQuadInf) == inff);
    CHECK(call_nexttowardf(inff, kQuadOne) == FLT_MAX);
    CHECK(call_nexttowardf(-inff, kQuadOne) == -FLT_MAX);
    CHECK(std::isnan(call_nexttowardf(1.0f, kQuadNan)));
    CHECK(std::isnan(call_nexttowardf(std::numeric_limits<float>::quiet_NaN(), kQuadOne)));
    // A double that is no float: the old narrowing rounded it onto x.
    CHECK(call_nexttowardf(1.0f, axrb::hle::quad::from_double(1.0 + DBL_EPSILON)) == std::nextafter(1.0f, 2.0f));
    CHECK(call_nexttowardf(16777216.0f, axrb::hle::quad::from_double(16777217.0)) == 16777218.0f);

    CHECK(call_nexttoward(1.0, kQuadAboveOne) == std::nextafter(1.0, 2.0));
    CHECK(call_nexttoward(1.0, kQuadBelowOne) == std::nextafter(1.0, 0.0));
    CHECK(call_nexttoward(1.0, kQuadOne) == 1.0);
    CHECK(call_nexttoward(0.0, kQuadTiny) == DBL_TRUE_MIN);
    CHECK(call_nexttoward(0.0, negate(kQuadTiny)) == -DBL_TRUE_MIN);
    CHECK(bits_of(call_nexttoward(0.0, kQuadMinusZero)) == 0x8000000000000000ull);
    CHECK(call_nexttoward(DBL_MAX, kQuadInf) == inf);
    CHECK(call_nexttoward(-inf, kQuadTiny) == -DBL_MAX);
    CHECK(std::isnan(call_nexttoward(1.0, kQuadNan)));

    // nextafterl and nexttowardl step the long double, not a double.
    const Quad two = make_quad(1);
    for (const char* name : {"nextafterl", "nexttowardl"}) {
        CHECK(same(call_qq(name, kQuadOne, two), kQuadAboveOne));
        CHECK(same(call_qq(name, kQuadOne, Quad{}), kQuadBelowOne));
        CHECK(same(call_qq(name, kQuadOne, kQuadAboveOne), kQuadAboveOne));
        CHECK(same(call_qq(name, kQuadAboveOne, kQuadOne), kQuadOne));
        CHECK(same(call_qq(name, kQuadBelowOne, kQuadInf), kQuadOne));
        CHECK(same(call_qq(name, kQuadOne, kQuadOne), kQuadOne));
        CHECK(same(call_qq(name, negate(kQuadOne), negate(two)), negate(kQuadAboveOne)));
        CHECK(same(call_qq(name, negate(kQuadOne), kQuadTiny), negate(kQuadBelowOne)));
        // The carry between the halves, both ways.
        CHECK(same(call_qq(name, Quad{~0ull, 0x3fff000000000000ull}, two), Quad{0, 0x3fff000000000001ull}));
        CHECK(same(call_qq(name, Quad{0, 0x3fff000000000001ull}, Quad{}), Quad{~0ull, 0x3fff000000000000ull}));
        // Around zero: the result has the direction's sign, an equal zero is y.
        CHECK(same(call_qq(name, Quad{}, kQuadOne), kQuadTiny));
        CHECK(same(call_qq(name, Quad{}, negate(kQuadOne)), negate(kQuadTiny)));
        CHECK(same(call_qq(name, kQuadMinusZero, kQuadTiny), kQuadTiny));
        CHECK(same(call_qq(name, kQuadMinusZero, negate(kQuadInf)), negate(kQuadTiny)));
        CHECK(same(call_qq(name, Quad{}, kQuadMinusZero), kQuadMinusZero));
        CHECK(same(call_qq(name, kQuadMinusZero, Quad{}), Quad{}));
        CHECK(same(call_qq(name, kQuadTiny, Quad{}), Quad{}));
        CHECK(same(call_qq(name, kQuadTiny, negate(kQuadOne)), Quad{}));
        CHECK(same(call_qq(name, negate(kQuadTiny), kQuadOne), kQuadMinusZero));
        CHECK(same(call_qq(name, kQuadTiny, kQuadOne), Quad{2, 0}));
        // Subnormal to normal, and the ends of the range.
        CHECK(same(call_qq(name, kQuadMaxSubnormal, kQuadOne), kQuadMinNormal));
        CHECK(same(call_qq(name, kQuadMinNormal, Quad{}), kQuadMaxSubnormal));
        CHECK(same(call_qq(name, kQuadMax, kQuadInf), kQuadInf));
        CHECK(same(call_qq(name, negate(kQuadMax), negate(kQuadInf)), negate(kQuadInf)));
        CHECK(same(call_qq(name, kQuadInf, kQuadInf), kQuadInf));
        CHECK(same(call_qq(name, kQuadInf, kQuadOne), kQuadMax));
        CHECK(same(call_qq(name, negate(kQuadInf), kQuadInf), negate(kQuadMax)));
        CHECK(same(call_qq(name, kQuadMax, Quad{}), Quad{~0ull - 1, kQuadMax.hi}));
        // A power of two from above: the step below is half the size.
        CHECK(same(call_qq(name, two, kQuadOne), Quad{~0ull, 0x3fffffffffffffffull}));
        // NaNs come back quiet, with their payload.
        CHECK(same(call_qq(name, kQuadNan, kQuadOne), kQuadNan));
        CHECK(same(call_qq(name, kQuadOne, negate(kQuadNan)), negate(kQuadNan)));
        CHECK(same(call_qq(name, Quad{5, 0x7fff000000000000ull}, kQuadOne), Quad{5, 0x7fff800000000000ull}));
        CHECK(same(call_qq(name, kQuadInf, Quad{5, 0x7fff000000000000ull}), Quad{5, 0x7fff800000000000ull}));
    }

    // ilogb's special results are bionic's.
    CHECK(call_d_to_int("ilogb", 0.0) == -INT_MAX);
    CHECK(call_f_to_int("ilogbf", -0.0f) == -INT_MAX);
    CHECK(call_d_to_int("ilogb", inf) == INT_MAX);
    CHECK(call_d_to_int("ilogb", std::nan("")) == INT_MAX);
    CHECK(call_d_to_int("ilogb", 8.0) == 3);
    CHECK(call_d_to_int("ilogb", DBL_TRUE_MIN) == -1074);
    reset_call();
    set_d(0, 0.0);
    run("significand");
    CHECK(ret_d() == 0.0);
    reset_call();
    set_d(0, 24.0);
    run("significand");
    CHECK(ret_d() == 1.5);

    // Conversions to long saturate as AArch64's do.
    CHECK(call_d_to_int("lrint", 2.5) == 2 && call_d_to_int("lrint", 3.5) == 4 && call_d_to_int("lrint", -2.5) == -2);
    CHECK(call_d_to_int("lround", 2.5) == 3 && call_d_to_int("lround", -2.5) == -3);
    CHECK(call_d_to_int("llrint", 1e30) == INT64_MAX && call_d_to_int("llrint", -1e30) == INT64_MIN);
    CHECK(call_d_to_int("lrint", 0x1p63) == INT64_MAX && call_d_to_int("lrint", -0x1p63) == INT64_MIN);
    CHECK(call_d_to_int("lrint", 0x1.fffffffffffffp62) == 0x7ffffffffffffc00ll);
    CHECK(call_d_to_int("lrint", inf) == INT64_MAX && call_d_to_int("lrint", -inf) == INT64_MIN);
    CHECK(call_d_to_int("lrint", std::nan("")) == 0 && call_d_to_int("lround", std::nan("")) == 0);
    CHECK(call_d_to_int("lround", 1e30) == INT64_MAX && call_d_to_int("llround", -inf) == INT64_MIN);
    CHECK(call_f_to_int("lrintf", 2.5f) == 2 && call_f_to_int("lroundf", 2.5f) == 3);
    CHECK(call_f_to_int("lrintf", 1e30f) == INT64_MAX && call_f_to_int("lroundf", -1e30f) == INT64_MIN);
    CHECK(call_f_to_int("llrintf", std::numeric_limits<float>::quiet_NaN()) == 0);
    CHECK(call_f_to_int("lrintf", -0x1p62f) == -(int64_t{1} << 62));

    // lgamma_r's sign where tgamma has long over- or underflowed.
    CHECK(call_lgamma_sign(0.5) == 1 && call_lgamma_sign(3.0) == 1 && call_lgamma_sign(1e300) == 1);
    CHECK(call_lgamma_sign(-0.5) == -1 && call_lgamma_sign(-1.5) == 1 && call_lgamma_sign(-2.5) == -1);
    CHECK(call_lgamma_sign(-170.5) == -1 && call_lgamma_sign(-171.5) == 1);
    CHECK(call_lgamma_sign(-1000.5) == -1 && call_lgamma_sign(-1001.5) == 1);
    CHECK(call_lgamma_sign(0.0) == 1 && call_lgamma_sign(-0.0) == -1);
    CHECK(call_lgamma_sign(-3.0) == 1 && call_lgamma_sign(-1e300) == 1 && call_lgamma_sign(-inf) == 1);
    CHECK(call_lgamma_sign(std::nan("")) == 1);
    for (double x = -30.75; x < 30; x += 0.5) CHECK(call_lgamma_sign(x) == (std::tgamma(x) < 0 ? -1 : 1));

    for (const char* name : {"scalblnl", "remquol", "nexttowardl", "lgammal_r"}) CHECK(g_functions.count(name) == 1);
}

// ---------------------------------------------------------------------------
// libc_memory.cpp

void* call_alloc(const char* name, uint64_t a, uint64_t b = 0, uint64_t c = 0) {
    reset_call();
    g_x[0] = a;
    g_x[1] = b;
    g_x[2] = c;
    guest_errno() = 0;
    run(name);
    return reinterpret_cast<void*>(g_x[0]);
}
bool aligned(void* p, uint64_t align) { return p && !(reinterpret_cast<uint64_t>(p) & (align - 1)); }
void release(void* p) { call_alloc("free", reinterpret_cast<uint64_t>(p)); }

void test_memory() {
    using namespace axrb::linux_abi;
    constexpr uint64_t kHuge = SIZE_MAX - 100;

    void* p = call_alloc("malloc", 100);
    CHECK(p && guest_errno() == 0);
    std::memset(p, 0x5a, 100);
    release(p);
    CHECK(!call_alloc("malloc", kHuge) && guest_errno() == ENOMEM_);
    CHECK(!call_alloc("calloc", uint64_t{1} << 33, uint64_t{1} << 33) && guest_errno() == ENOMEM_);

    // pvalloc rounds up to pages; a size that wraps must fail.
    p = call_alloc("pvalloc", 1);
    CHECK(aligned(p, 4096) && guest_errno() == 0);
    CHECK(call_alloc("malloc_usable_size", reinterpret_cast<uint64_t>(p)) >= reinterpret_cast<void*>(uint64_t{4096}));
    std::memset(p, 1, 4096);
    release(p);
    p = call_alloc("pvalloc", 4097);
    CHECK(aligned(p, 4096));
    CHECK(reinterpret_cast<uint64_t>(call_alloc("malloc_usable_size", reinterpret_cast<uint64_t>(p))) >= 8192);
    release(p);
    for (uint64_t n : std::initializer_list<uint64_t>{SIZE_MAX, SIZE_MAX - 1, SIZE_MAX - 4094, SIZE_MAX - 4095, SIZE_MAX - 8191,
                       uint64_t{1} << 63}) {
        CHECK(!call_alloc("pvalloc", n));
        CHECK(guest_errno() == ENOMEM_);
    }
    CHECK(!call_alloc("valloc", kHuge) && guest_errno() == ENOMEM_);
    p = call_alloc("valloc", 10);
    CHECK(aligned(p, 4096) && guest_errno() == 0);
    release(p);

    // memalign: any alignment, rounded up to a power of two.
    for (uint64_t align : {uint64_t{0}, uint64_t{1}, uint64_t{8}, uint64_t{16}, uint64_t{64}, uint64_t{4096},
                           uint64_t{1} << 20}) {
        p = call_alloc("memalign", align, 200);
        CHECK(aligned(p, align ? align : 1) && guest_errno() == 0);
        if (p) std::memset(p, 2, 200);
        release(p);
    }
    p = call_alloc("memalign", 24, 100);
    CHECK(aligned(p, 32) && guest_errno() == 0);
    release(p);
    p = call_alloc("memalign", 4097, 100);
    CHECK(aligned(p, 8192) && guest_errno() == 0);
    release(p);
    CHECK(!call_alloc("memalign", 64, kHuge) && guest_errno() == ENOMEM_);
    CHECK(!call_alloc("memalign", 64, uint64_t{PTRDIFF_MAX} - 32) && guest_errno() == ENOMEM_);
    CHECK(!call_alloc("memalign", uint64_t{1} << 63, 16) && guest_errno() == ENOMEM_);
    CHECK(!call_alloc("memalign", (uint64_t{1} << 63) + 1, 16) && guest_errno() == EINVAL_);
    CHECK(!call_alloc("memalign", uint64_t{1} << 40, uint64_t{1} << 62) && guest_errno() == ENOMEM_);

    // aligned_alloc: a power of two or EINVAL.
    p = call_alloc("aligned_alloc", 64, 100);
    CHECK(aligned(p, 64) && guest_errno() == 0);
    release(p);
    CHECK(!call_alloc("aligned_alloc", 0, 16) && guest_errno() == EINVAL_);
    CHECK(!call_alloc("aligned_alloc", 48, 96) && guest_errno() == EINVAL_);
    CHECK(!call_alloc("aligned_alloc", 64, kHuge) && guest_errno() == ENOMEM_);

    // posix_memalign reports through its result only.
    void* out = &out;
    auto posix_memalign = [&](uint64_t align, uint64_t n) {
        return static_cast<int>(reinterpret_cast<uint64_t>(call_alloc("posix_memalign", reinterpret_cast<uint64_t>(&out), align, n)));
    };
    CHECK(posix_memalign(3, 16) == EINVAL_ && out == &out && guest_errno() == 0);
    CHECK(posix_memalign(0, 16) == EINVAL_ && posix_memalign(4, 16) == EINVAL_ && posix_memalign(24, 16) == EINVAL_);
    CHECK(posix_memalign(4096, kHuge) == ENOMEM_ && out == &out && guest_errno() == 0);
    CHECK(posix_memalign(uint64_t{1} << 63, 16) == ENOMEM_ && out == &out);
    CHECK(posix_memalign(256, 1000) == 0 && aligned(out, 256) && out != &out);
    release(out);

    // reallocf frees and reports when it cannot grow.
    p = call_alloc("malloc", 64);
    CHECK(!call_alloc("reallocf", reinterpret_cast<uint64_t>(p), kHuge) && guest_errno() == ENOMEM_);
    p = call_alloc("malloc", 64);
    CHECK(!call_alloc("reallocarray", reinterpret_cast<uint64_t>(p), uint64_t{1} << 33, uint64_t{1} << 33) &&
          guest_errno() == ENOMEM_);
    release(p);
}

// The guest heap's reservation commits on first touch, as the address space does.
uint64_t g_heap_start, g_heap_end;
#ifdef _WIN32
LONG CALLBACK commit_on_touch(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t at = info->ExceptionRecord->ExceptionInformation[1];
    if (at < g_heap_start || at >= g_heap_end) return EXCEPTION_CONTINUE_SEARCH;
    if (!VirtualAlloc(reinterpret_cast<void*>(at & ~0xffffull), 0x10000, MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}
#endif

}  // namespace

// ---------------------------------------------------------------------------
// What the sources under test link against.

namespace axrb {

bool guest_read(uint64_t addr, void* out, size_t len) {
    std::memcpy(out, reinterpret_cast<void*>(addr), len);
    return true;
}
void GuestCpuDeleter::operator()(GuestCpu*) const {}
GuestThread* current_thread() { return &thread(); }
int64_t do_syscall(GuestThread&, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) { return -38; }
bool restarts_after_signal(GuestThread&, uint64_t, uint64_t, uint64_t, uint64_t) { return false; }
[[noreturn]] void fatal(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::exit(99);
}
AddressSpace& address_space() {
    static AddressSpace space;
    return space;
}
int64_t AddressSpace::mmap(uint64_t, uint64_t length, uint32_t, uint32_t, std::shared_ptr<OpenFile>, uint64_t, const char*) {
#ifdef _WIN32
    void* at = VirtualAlloc(nullptr, length, MEM_RESERVE, PAGE_READWRITE);
    if (!at) return -12;
    AddVectoredExceptionHandler(1, commit_on_touch);
#else
    void* at = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (at == MAP_FAILED) return -12;
#endif
    g_heap_start = reinterpret_cast<uint64_t>(at);
    g_heap_end = g_heap_start + length;
    return static_cast<int64_t>(g_heap_start);
}

namespace hle {

void HostLibrary::function(const std::string& name, HostFunction fn, HostCallMode) { g_functions[name] = std::move(fn); }
uint64_t HostLibrary::data(const std::string&, size_t size, size_t) {
    static uint64_t room[8];
    return size <= sizeof room ? reinterpret_cast<uint64_t>(room) : 0;
}
HostLibrary& host_library(const std::string& soname) {
    static HostLibrary library(soname);
    return library;
}

}  // namespace hle
}  // namespace axrb

int main() {
    axrb::hle::register_libm();
    axrb::hle::libc::register_libc_memory(axrb::hle::host_library("libc.so"));
    test_abi();
    test_quad();
    test_libm();
    test_memory();
    if (g_failures) {
        std::printf("HOST_ABI_FAIL %d\n", g_failures);
        return 1;
    }
    std::puts("HOST_ABI_PASS");
    return 0;
}
