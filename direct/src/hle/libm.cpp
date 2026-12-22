// libm on the host C runtime. Calls run inside translated code, where MXCSR
// holds the guest's rounding mode and flush-to-zero setting, as on the
// device. long double functions compute in double precision, except
// nextafterl and nexttowardl, which step the long double itself. The fenv
// functions read and write the guest FPCR/FPSR, so they are guest code in
// the libc companion (guest/libc/fenv.S).

#include "hle.h"
#include "quad.h"

#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>

namespace axrb::hle {

namespace {

#define D1(name) double name##_d(double x) { return std::name(x); }
#define F1(name) float name##_f(float x) { return std::name(x); }
#define Q1(name) Quad name##_q(Quad x) { return quad::from_double(std::name(quad::to_double(x))); }
#define ALL1(name) D1(name) F1(name) Q1(name)
#define D2(name) double name##_d(double x, double y) { return std::name(x, y); }
#define F2(name) float name##_f(float x, float y) { return std::name(x, y); }
#define Q2(name) Quad name##_q(Quad x, Quad y) { return quad::from_double(std::name(quad::to_double(x), quad::to_double(y))); }
#define ALL2(name) D2(name) F2(name) Q2(name)

ALL1(acos) ALL1(asin) ALL1(atan) ALL1(cos) ALL1(sin) ALL1(tan) ALL1(cosh) ALL1(sinh) ALL1(tanh)
ALL1(acosh) ALL1(asinh) ALL1(atanh) ALL1(exp) ALL1(exp2) ALL1(expm1) ALL1(log) ALL1(log10) ALL1(log2)
ALL1(log1p) ALL1(logb) ALL1(cbrt) ALL1(sqrt) ALL1(ceil) ALL1(floor) ALL1(trunc) ALL1(round) ALL1(rint)
ALL1(nearbyint) ALL1(fabs) ALL1(erf) ALL1(erfc) ALL1(tgamma) ALL1(lgamma)
ALL2(atan2) ALL2(pow) ALL2(fmod) ALL2(hypot) ALL2(copysign) ALL2(fmax) ALL2(fmin) ALL2(fdim) ALL2(remainder)
D2(nextafter) F2(nextafter)
// One step of the long double: a step of the double is 2^60 of them.
Quad nextafter_q(Quad x, Quad y) { return quad::next_after(x, y); }

double fma_d(double x, double y, double z) { return std::fma(x, y, z); }
float fma_f(float x, float y, float z) { return std::fma(x, y, z); }
Quad fma_q(Quad x, Quad y, Quad z) { return quad::from_double(std::fma(quad::to_double(x), quad::to_double(y), quad::to_double(z))); }

double frexp_d(double x, int* e) { return std::frexp(x, e); }
float frexp_f(float x, int* e) { return std::frexp(x, e); }
Quad frexp_q(Quad x, int* e) { return quad::from_double(std::frexp(quad::to_double(x), e)); }
double ldexp_d(double x, int e) { return std::ldexp(x, e); }
float ldexp_f(float x, int e) { return std::ldexp(x, e); }
Quad ldexp_q(Quad x, int e) { return quad::from_double(std::ldexp(quad::to_double(x), e)); }
double modf_d(double x, double* i) { return std::modf(x, i); }
float modf_f(float x, float* i) { return std::modf(x, i); }
Quad modf_q(Quad x, Quad* i) {
    double whole;
    const double frac = std::modf(quad::to_double(x), &whole);
    *i = quad::from_double(whole);
    return quad::from_double(frac);
}
double scalbn_d(double x, int e) { return std::scalbn(x, e); }
float scalbn_f(float x, int e) { return std::scalbn(x, e); }
Quad scalbn_q(Quad x, int e) { return quad::from_double(std::scalbn(quad::to_double(x), e)); }
// The guest's long is 64 bits, the host's 32: an exponent beyond int already
// saturates the result, so clamping (not truncating) keeps it exact.
int scale_exponent(int64_t e) { return e > INT_MAX ? INT_MAX : e < INT_MIN ? INT_MIN : static_cast<int>(e); }
double scalbln_d(double x, int64_t e) { return std::scalbn(x, scale_exponent(e)); }
float scalbln_f(float x, int64_t e) { return std::scalbn(x, scale_exponent(e)); }
Quad scalbln_q(Quad x, int64_t e) { return quad::from_double(std::scalbn(quad::to_double(x), scale_exponent(e))); }
// bionic's FP_ILOGB0 is -INT_MAX; the host runtime's is INT_MIN.
// Zero and NaN are the host's choice, and hosts differ.
int ilogb_d(double x) { return x == 0 ? -INT_MAX : std::isnan(x) ? INT_MAX : std::ilogb(x); }
int ilogb_f(float x) { return ilogb_d(x); }
int ilogb_q(Quad x) { return ilogb_d(quad::to_double(x)); }
// Out of range, AArch64's conversions saturate (and give 0 for a NaN); the
// host's give INT64_MIN for everything.
bool rounds_in_range(double x, int64_t& out) {
    if (x > -0x1p63 && x < 0x1p63) return true;
    out = x != x ? 0 : x > 0 ? INT64_MAX : INT64_MIN;
    return false;
}
int64_t lrint_d(double x) {
    int64_t r;
    return rounds_in_range(x, r) ? std::llrint(x) : r;
}
int64_t lrint_f(float x) {
    int64_t r;
    return rounds_in_range(x, r) ? std::llrint(x) : r;
}
int64_t lrint_q(Quad x) { return lrint_d(quad::to_double(x)); }
int64_t lround_d(double x) {
    int64_t r;
    return rounds_in_range(x, r) ? std::llround(x) : r;
}
int64_t lround_f(float x) {
    int64_t r;
    return rounds_in_range(x, r) ? std::llround(x) : r;
}
int64_t lround_q(Quad x) { return lround_d(quad::to_double(x)); }
double remquo_d(double x, double y, int* q) { return std::remquo(x, y, q); }
float remquo_f(float x, float y, int* q) { return std::remquo(x, y, q); }
Quad remquo_q(Quad x, Quad y, int* q) { return quad::from_double(std::remquo(quad::to_double(x), quad::to_double(y), q)); }
void sincos_d(double x, double* s, double* c) {
    *s = std::sin(x);
    *c = std::cos(x);
}
void sincos_f(float x, float* s, float* c) {
    *s = std::sin(x);
    *c = std::cos(x);
}
void sincos_q(Quad x, Quad* s, Quad* c) {
    const double v = quad::to_double(x);
    *s = quad::from_double(std::sin(v));
    *c = quad::from_double(std::cos(v));
}
double nan_d(const char*) { return std::nan(""); }
float nan_f(const char*) { return std::nanf(""); }
Quad nan_q(const char*) { return quad::from_double(std::nan("")); }
// nexttoward's direction comes from comparing x with y at y's full precision:
// narrowing y first loses a direction closer to x than one step of x's type.
template <class T>
T nexttoward(T x, Quad y) {
    if (x != x) return x;
    if (quad::is_nan(y)) return std::numeric_limits<T>::quiet_NaN();
    // Every float and double is exactly a double, and so exactly a quad.
    const int order = quad::compare(quad::from_double(static_cast<double>(x)), y);
    // Equal: the result is y (its sign, for zeros).
    if (!order) return std::copysign(x, (y.hi >> 63) ? T(-1) : T(1));
    return std::nextafter(x, order < 0 ? std::numeric_limits<T>::infinity() : -std::numeric_limits<T>::infinity());
}
double nexttoward_d(double x, Quad y) { return nexttoward(x, y); }
float nexttoward_f(float x, Quad y) { return nexttoward(x, y); }
int signbit_d(double x) { return std::signbit(x); }
int signbit_f(float x) { return std::signbit(x); }
int signbit_q(Quad x) { return static_cast<int>(x.hi >> 63); }
int finite_d(double x) { return std::isfinite(x); }
int finite_f(float x) { return std::isfinite(x); }
int isnan_d(double x) { return std::isnan(x); }
int isnan_f(float x) { return std::isnan(x); }
int isinf_d(double x) { return std::isinf(x) ? (std::signbit(x) ? -1 : 1) : 0; }
int isinf_f(float x) { return std::isinf(x) ? (std::signbit(x) ? -1 : 1) : 0; }
// The sign of gamma(x): negative between a negative odd integer and the even
// one above it, and at -0. (tgamma itself underflows to zero or overflows long
// before lgamma's range ends, losing the sign.)
int gamma_sign(double x) {
    if (x == 0) return std::signbit(x) ? -1 : 1;
    if (!(x < 0)) return 1;
    const double below = std::floor(x);
    return below != x && std::fmod(below, 2.0) != 0 ? -1 : 1;
}
double lgamma_r_d(double x, int* sign) {
    const double r = std::lgamma(x);
    if (sign) *sign = gamma_sign(x);
    return r;
}
float lgamma_r_f(float x, int* sign) {
    const float r = std::lgamma(x);
    if (sign) *sign = gamma_sign(x);
    return r;
}
// lgamma also leaves the sign in the library's `signgam`.
int* g_signgam = nullptr;
double lgamma_sign_d(double x) { return lgamma_r_d(x, g_signgam); }
float lgamma_sign_f(float x) { return lgamma_r_f(x, g_signgam); }
Quad lgamma_r_q(Quad x, int* sign) { return quad::from_double(lgamma_r_d(quad::to_double(x), sign)); }
double significand_d(double x) { return std::scalbn(x, -ilogb_d(x)); }
float significand_f(float x) { return std::scalbn(x, -ilogb_f(x)); }
// The same functions, by the names each C library has.
#ifdef _WIN32
double bessel_j0(double x) { return _j0(x); }
double bessel_j1(double x) { return _j1(x); }
double bessel_jn(int n, double x) { return _jn(n, x); }
double bessel_y0(double x) { return _y0(x); }
double bessel_y1(double x) { return _y1(x); }
double bessel_yn(int n, double x) { return _yn(n, x); }
#else
double bessel_j0(double x) { return ::j0(x); }
double bessel_j1(double x) { return ::j1(x); }
double bessel_jn(int n, double x) { return ::jn(n, x); }
double bessel_y0(double x) { return ::y0(x); }
double bessel_y1(double x) { return ::y1(x); }
double bessel_yn(int n, double x) { return ::yn(n, x); }
#endif
double j0_d(double x) { return bessel_j0(x); }
double j1_d(double x) { return bessel_j1(x); }
double jn_d(int n, double x) { return bessel_jn(n, x); }
double y0_d(double x) { return bessel_y0(x); }
double y1_d(double x) { return bessel_y1(x); }
double yn_d(int n, double x) { return bessel_yn(n, x); }
float j0_f(float x) { return static_cast<float>(bessel_j0(x)); }
float j1_f(float x) { return static_cast<float>(bessel_j1(x)); }
float jn_f(int n, float x) { return static_cast<float>(bessel_jn(n, x)); }
float y0_f(float x) { return static_cast<float>(bessel_y0(x)); }
float y1_f(float x) { return static_cast<float>(bessel_y1(x)); }
float yn_f(int n, float x) { return static_cast<float>(bessel_yn(n, x)); }

// Complex functions are rare in games; cabs/carg cover what they use.
double cabs_d(double re, double im) { return std::hypot(re, im); }
float cabs_f(float re, float im) { return std::hypot(re, im); }
double carg_d(double re, double im) { return std::atan2(im, re); }
float carg_f(float re, float im) { return std::atan2(im, re); }

}  // namespace

void register_libm() {
    HostLibrary& lib = host_library("libm.so");
#define REG_ALL1(name) lib.fn<&name##_d>(#name); lib.fn<&name##_f>(#name "f"); lib.fn<&name##_q>(#name "l");
#define REG_ALL2(name) REG_ALL1(name)
    REG_ALL1(acos) REG_ALL1(asin) REG_ALL1(atan) REG_ALL1(cos) REG_ALL1(sin) REG_ALL1(tan) REG_ALL1(cosh) REG_ALL1(sinh)
    REG_ALL1(tanh) REG_ALL1(acosh) REG_ALL1(asinh) REG_ALL1(atanh) REG_ALL1(exp) REG_ALL1(exp2) REG_ALL1(expm1)
    REG_ALL1(log) REG_ALL1(log10) REG_ALL1(log2) REG_ALL1(log1p) REG_ALL1(logb) REG_ALL1(cbrt) REG_ALL1(sqrt)
    REG_ALL1(ceil) REG_ALL1(floor) REG_ALL1(trunc) REG_ALL1(round) REG_ALL1(rint) REG_ALL1(nearbyint) REG_ALL1(fabs)
    REG_ALL1(erf) REG_ALL1(erfc) REG_ALL1(tgamma) REG_ALL1(lgamma)
    REG_ALL2(atan2) REG_ALL2(pow) REG_ALL2(fmod) REG_ALL2(hypot) REG_ALL2(copysign) REG_ALL2(fmax) REG_ALL2(fmin)
    REG_ALL2(fdim) REG_ALL2(remainder) REG_ALL2(nextafter)
    REG_ALL1(fma) REG_ALL1(frexp) REG_ALL1(ldexp) REG_ALL1(modf) REG_ALL1(scalbn) REG_ALL1(ilogb) REG_ALL1(sincos)
    REG_ALL1(nan)
    lib.fn<&lrint_d>("lrint"); lib.fn<&lrint_f>("lrintf"); lib.fn<&lrint_q>("lrintl");
    lib.fn<&lrint_d>("llrint"); lib.fn<&lrint_f>("llrintf"); lib.fn<&lrint_q>("llrintl");
    lib.fn<&lround_d>("lround"); lib.fn<&lround_f>("lroundf"); lib.fn<&lround_q>("lroundl");
    lib.fn<&lround_d>("llround"); lib.fn<&lround_f>("llroundf"); lib.fn<&lround_q>("llroundl");
    lib.fn<&scalbln_d>("scalbln"); lib.fn<&scalbln_f>("scalblnf"); lib.fn<&scalbln_q>("scalblnl");
    lib.fn<&remquo_d>("remquo"); lib.fn<&remquo_f>("remquof"); lib.fn<&remquo_q>("remquol");
    // nexttowardl is nextafterl: both arguments are long double.
    lib.fn<&nexttoward_d>("nexttoward"); lib.fn<&nexttoward_f>("nexttowardf"); lib.fn<&nextafter_q>("nexttowardl");
    lib.fn<&remainder_d>("drem"); lib.fn<&remainder_f>("dremf");
    lib.fn<&signbit_d>("__signbit"); lib.fn<&signbit_f>("__signbitf"); lib.fn<&signbit_q>("__signbitl");
    lib.fn<&finite_d>("finite"); lib.fn<&finite_f>("finitef");
    lib.fn<&finite_d>("__isfinite"); lib.fn<&finite_f>("__isfinitef");
    lib.fn<&isnan_d>("isnan"); lib.fn<&isnan_f>("isnanf"); lib.fn<&isnan_d>("__isnan"); lib.fn<&isnan_f>("__isnanf");
    lib.fn<&isinf_d>("isinf"); lib.fn<&isinf_f>("isinff"); lib.fn<&isinf_d>("__isinf"); lib.fn<&isinf_f>("__isinff");
    lib.fn<&lgamma_r_d>("lgamma_r"); lib.fn<&lgamma_r_f>("lgammaf_r"); lib.fn<&lgamma_r_q>("lgammal_r");
    g_signgam = reinterpret_cast<int*>(lib.data("signgam", 4, 4));
    lib.fn<&lgamma_sign_d>("lgamma"); lib.fn<&lgamma_sign_f>("lgammaf");
    lib.fn<&lgamma_sign_d>("gamma"); lib.fn<&lgamma_sign_f>("gammaf");
    lib.fn<&lgamma_r_d>("gamma_r"); lib.fn<&lgamma_r_f>("gammaf_r");
    lib.fn<&significand_d>("significand"); lib.fn<&significand_f>("significandf");
    lib.fn<&j0_d>("j0"); lib.fn<&j1_d>("j1"); lib.fn<&jn_d>("jn"); lib.fn<&y0_d>("y0"); lib.fn<&y1_d>("y1"); lib.fn<&yn_d>("yn");
    lib.fn<&j0_f>("j0f"); lib.fn<&j1_f>("j1f"); lib.fn<&jn_f>("jnf"); lib.fn<&y0_f>("y0f"); lib.fn<&y1_f>("y1f"); lib.fn<&yn_f>("ynf");
    lib.fn<&cabs_d>("cabs"); lib.fn<&cabs_f>("cabsf");
    lib.fn<&carg_d>("carg"); lib.fn<&carg_f>("cargf");
#undef REG_ALL1
#undef REG_ALL2
}

}  // namespace axrb::hle
