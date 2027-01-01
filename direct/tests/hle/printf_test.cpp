// The printf family's formatting (format(), src/hle/libc_format.cpp) with
// numbered arguments, on the host: "%2$s %1$d" must give what the same
// conversions without numbers give for the arguments in the order of their use,
// and, except on Windows, what the C library makes of the same format.
//
// Each argument may only be read once, in its order and as what it is: a
// variadic function finds it in no other way. Prints PRINTF_PASS, or the
// formats that differ.
//   axrb-printf-test [cases] [first seed]

#include "hle/libc.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// What libc_format.cpp needs of the runtime.
namespace axrb {
GuestThread* current_thread() {
    static uint64_t tls[8];
    alignas(GuestThread) static unsigned char storage[sizeof(GuestThread)];
    auto* t = reinterpret_cast<GuestThread*>(storage);
    t->tpidr = reinterpret_cast<uint64_t>(tls + 4);
    return t;
}
}  // namespace axrb
namespace axrb::hle::libc {
std::string error_string(int) { return {}; }
// Only the scanf family's, which are not called here.
void* gcalloc(size_t, size_t) { return nullptr; }
void* grealloc(void*, size_t) { return nullptr; }
void gfree(void*) {}
int64_t decode_utf8(const uint8_t*, size_t, uint32_t&) { return -1; }
bool is_wide_space(uint32_t) { return false; }
}  // namespace axrb::hle::libc

namespace {

using namespace axrb::hle;

int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++failures <= 20) std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
        } \
    } while (0)

// The arguments of every call: i an int, w one for a '*', l a long, d a double,
// q a long double, s a string.
constexpr char kTypes[] = "iswwdlqsdlsdqi";
constexpr size_t kArguments = sizeof kTypes - 1;
const int64_t kIntegers[kArguments] = {-42, 0, 12, -9, 0, 0x123456789abcdef0, 0, 0, 0, -5000000000, 0, 0, 0, 65};
const double kReals[kArguments] = {0, 0, 0, 0, 3.14159265358979, 0, -0.5, 0, 1e20, 0, 0, -2.5e-5, 12345.75, 0};
const char* const kStrings[kArguments] = {nullptr, "text", nullptr, nullptr, nullptr, nullptr, nullptr, "", nullptr, nullptr, "longer than most %1$d", nullptr, nullptr, nullptr};

// Gives the arguments with these numbers, one after the other.
class Arguments final : public ArgSource {
public:
    explicit Arguments(std::vector<size_t> numbers) : numbers_(std::move(numbers)) {}
    uint64_t next_int() override {
        const size_t i = next("iwls");
        return kStrings[i] ? reinterpret_cast<uint64_t>(kStrings[i]) : static_cast<uint64_t>(kIntegers[i]);
    }
    double next_double() override { return kReals[next("d")]; }
    Quad next_quad() override { return double_to_quad(kReals[next("q")]); }
    size_t given() const { return given_; }

private:
    size_t next(const char* types) {
        CHECK(given_ < numbers_.size());
        const size_t i = given_ < numbers_.size() ? numbers_[given_++] - 1 : 0;
        CHECK(std::strchr(types, kTypes[i]));
        return i;
    }
    std::vector<size_t> numbers_;
    size_t given_ = 0;
};
std::vector<size_t> up_to(size_t last) {
    std::vector<size_t> numbers(last);
    for (size_t i = 0; i < last; ++i) numbers[i] = i + 1;
    return numbers;
}

class Random {
public:
    explicit Random(uint64_t seed) : state_(seed * 0x9e3779b97f4a7c15ull + 1) {}
    uint32_t next(size_t below) {
        state_ ^= state_ << 13, state_ ^= state_ >> 7, state_ ^= state_ << 17;
        return static_cast<uint32_t>((state_ >> 16) % below);
    }

private:
    uint64_t state_;
};

// The same conversions with and without numbers.
struct Formats {
    std::string numbered, plain;
    std::vector<size_t> used;  // the arguments in the order of their use

    size_t last() const { return *std::max_element(used.begin(), used.end()); }
    void text(const std::string& t) { numbered += t, plain += t; }
    size_t star(Random& random) {
        size_t n;
        do n = 1 + random.next(kArguments);
        while (kTypes[n - 1] != 'w');
        numbered += '*' + std::to_string(n) + '$', plain += '*';
        used.push_back(n);
        return n;
    }
    void conversion(Random& random, size_t n) {
        const char type = kTypes[n - 1];
        numbered += '%' + std::to_string(n) + '$', plain += '%';
        const uint32_t width = random.next(6);
        // No zeros for %s and %c, where only Android has them, and none before a '*':
        // glibc puts them behind a real number if the width is negative.
        const bool character = type == 'i' && !random.next(10);
        const std::string flags = type == 's' || character ? "-" : width ? "-+ #0" : "-+ #";
        while (!random.next(3)) text(std::string(1, flags[random.next(flags.size())]));
        if (width == 0) star(random);
        else if (width < 3) text(std::to_string(1 + random.next(40)));
        const uint32_t precision = character ? 5 : random.next(6);
        if (precision < 3) text(".");
        if (precision == 0) star(random);
        else if (precision == 1) text(std::to_string(random.next(20)));
        static const char* const lengths[] = {"", "h", "hh", "l", "ll", "j", "z", "t"};
        if (type == 'l') text(lengths[3 + random.next(5)] + std::string(1, "diuxXo"[random.next(6)]));
        else if (type == 'i' || type == 'w') text(character ? "c" : lengths[random.next(3)] + std::string(1, "diuxXo"[random.next(6)]));
        else if (type == 's') text("s");
        else text((type == 'q' ? "L" : "") + std::string(1, "feEgG"[random.next(5)]));
        used.push_back(n);
    }
};

Formats make(Random& random) {
    static const char* const texts[] = {"", " ", ", ", "%%", "$", "1$", "%%1$d", "\n", "%%%%2$"};
    Formats f;
    for (uint32_t i = 1 + random.next(6); i; --i) f.text(texts[random.next(std::size(texts))]), f.conversion(random, 1 + random.next(kArguments));
    // Only integers may be left out: nothing tells of other types.
    for (size_t n = 1; n <= f.last(); ++n)
        if (std::find(f.used.begin(), f.used.end(), n) == f.used.end() && !std::strchr("iwl", kTypes[n - 1])) f.conversion(random, n);
    return f;
}

void differ(const char* what, const Formats& f, const std::string& got, const std::string& expected) {
    if (++failures <= 20) std::printf("FAIL %s \"%s\":\n  \"%s\", not\n  \"%s\"\n", what, f.numbered.c_str(), got.c_str(), expected.c_str());
}

std::string numbered(const char* format, size_t arguments) {
    Arguments all(up_to(arguments));
    std::string text = libc::format(format, all);
    CHECK(all.given() == arguments);
    return text;
}

// One argument, an integer or the address of a text.
std::string one(const char* format, uint64_t value) {
    struct Value final : ArgSource {
        uint64_t value;
        uint64_t next_int() override { return value; }
        double next_double() override { return ++failures, 0; }
        Quad next_quad() override { return ++failures, Quad{}; }
    } argument;
    argument.value = value;
    return libc::format(format, argument);
}

// Binary numbers and Android's own names: not every C library has them. What is
// expected is what Android 16 prints.
void test_android() {
    CHECK(one("%b", 5) == "101" && one("%B", 5) == "101" && one("%hhb", 0x1ff) == "11111111" && one("%lb", 1ull << 40) == '1' + std::string(40, '0'));
    CHECK(one("%#b", 5) == "0b101" && one("%#B", 5) == "0B101" && one("%#b", 0) == "0" && one("%.0b", 0).empty() && one("%+b", 5) == "101");
    CHECK(one("%08b", 5) == "00000101" && one("%#010b", 5) == "0b00000101" && one("%#06B", 0) == "000000" && one("%#03b", 5) == "0b101");
    CHECK(one("%.8b", 5) == "00000101" && one("%#12.8b", 5) == "  0b00000101" && one("%012.8b", 5) == "    00000101" && one("%.2b", 5) == "101");
    CHECK(one("%8b|", 5) == "     101|" && one("%-#8b|", 5) == "0b101   |" && one("%0-8b|", 5) == "101     |" && one("%.70b", 5) == std::string(67, '0') + "101");
    const uint32_t wide[] = {0x1f600, 'x', 0};
    CHECK(one("%S", reinterpret_cast<uint64_t>(wide)) == "\xf0\x9f\x98\x80x" && one("%7S|", reinterpret_cast<uint64_t>(wide)) == "  \xf0\x9f\x98\x80x|");
    CHECK(one("%.3S", reinterpret_cast<uint64_t>(wide)).empty() && one("%.4ls", reinterpret_cast<uint64_t>(wide)) == "\xf0\x9f\x98\x80");
    CHECK(one("%C", 0xe9) == "\xc3\xa9" && one("%S", 0) == "(null)");
    CHECK(one("%D", static_cast<uint64_t>(-5000000000)) == "-5000000000" && one("%U", ~0ull) == "18446744073709551615" && one("%#O", 1ull << 33) == "0100000000000");
}

void test_known() {
    CHECK(numbered("%2$s is %1$d", 2) == "text is -42");
    CHECK(numbered("%1$d %1$d %1$x", 1) == "-42 -42 ffffffd6");
    CHECK(numbered("%1$*3$d|%5$.*3$f|", 5) == "         -42|3.141592653590|");  // 2 and 4 are left out
    CHECK(numbered("%2$*4$s|%6$lx %5$.*4$f", 6) == "text     |123456789abcdef0 3.141593");
    // Without a number an argument is the one after the last.
    CHECK(numbered("%1$d %s %d", 3) == "-42 text 12");
    // A field wider than the buffer in format(), a flag that Windows does not know, zeros before a text.
    CHECK(numbered("%1$700d", 1) == std::string(697, ' ') + "-42" && numbered("%1$.700x", 1) == std::string(692, '0') + "ffffffd6");
    CHECK(numbered("%1$'d %2$07s", 2) == "-42 000text");
    // Nothing is numbered here.
    CHECK(numbered("$1 %d$ %s%%1$d", 2) == "$1 -42$ text%1$d");
    CHECK(numbered("%0$", 0) == "%0$" && numbered("%99999999999$", 0) == "%99999999999$");
}

}  // namespace

int main(int argc, char** argv) {
    const uint64_t cases = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 200000;
    const uint64_t first = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;
    test_known();
    test_android();
    for (uint64_t seed = first; seed < first + cases; ++seed) {
        Random random(seed);
        const Formats f = make(random);
        const std::string got = numbered(f.numbered.c_str(), f.last());
        Arguments in_order(f.used);
        if (const std::string expected = libc::format(f.plain.c_str(), in_order); got != expected) differ("numbers", f, got, expected);
#ifndef _WIN32
        char expected[2048];
        const auto& i = kIntegers;
        const auto& d = kReals;
        const auto& s = kStrings;
        std::snprintf(expected, sizeof expected, f.numbered.c_str(), static_cast<int>(i[0]), s[1], static_cast<int>(i[2]), static_cast<int>(i[3]), d[4], i[5],
                      static_cast<long double>(d[6]), s[7], d[8], i[9], s[10], d[11], static_cast<long double>(d[12]), static_cast<int>(i[13]));
        if (got != expected) differ("C library", f, got, expected);
#endif
    }
    std::printf(failures ? "PRINTF_FAIL %d\n" : "PRINTF_PASS\n", failures);
    return failures != 0;
}
