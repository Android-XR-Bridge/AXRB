#pragma once
// Made-up scanf formats and texts for the scanf tests: conversions with and
// without widths, and texts that mostly fit them, with the numbers a parser can
// get wrong (hexadecimal floats, infinities, unfinished exponents, overflow).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace scan_cases {

class Random {
public:
    explicit Random(uint64_t seed) : state_(seed * 0x9e3779b97f4a7c15ull + 1) {}
    uint32_t next(uint32_t below) {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 7;
        state_ ^= state_ << 17;
        return static_cast<uint32_t>((state_ >> 16) % below);
    }
    template <size_t N>
    const char* of(const char* const (&list)[N]) {
        return list[next(static_cast<uint32_t>(N))];
    }

private:
    uint64_t state_;
};

inline const char* const kSpaces[] = {" ", " ", " ", "\n", "\t", "  \n ", "\r\n", "\v\f", "", "\xa0"};
inline const char* const kIntegers[] = {
    "0", "7", "17", "-5", "+8", "123456", "-2147483648", "2147483647", "4294967295", "4294967296", "0x1f", "-0xAb", "0X", "0x", "0xg", "017", "09", "08x",
    "9223372036854775807", "9223372036854775808", "-9223372036854775808", "-9223372036854775809", "18446744073709551615", "18446744073709551616",
    "0b101", "-0B11", "0b", "0b2", "0b1x", "+0b", "00b1", "0b0b101", "0b0111111111111111111111111111111111111111111111111111111111111111", "-0b10000000000000000000000000000000000000000000000000000000000000000", "0b1111111111111111111111111111111111111111111111111111111111111111", "101", "-1101",
    "-18446744073709551616", "00000000000000000000000001", "-", "+", "+-3", "--1", "- 5", "ff", "12abc", "1,2", "0x10000000000000000", "-0"};
inline const char* const kReals[] = {
    "1.5", "0.1", "-2.25", "+3", ".5", "5.", ".", "-.", "1.e3", "1e5", "-1E+05", "1e-5", "1e", "1e+", "1e-x", "1ex", "1.5e+", "0x1.8p3", "0x1p", "0x1.p-2", "0x.8",
    "0x", "0xg", "0x.", "0x1.8", "-0X1.FP+1", "inf", "INF", "-inf", "+Inf", "infinity", "INFINITY", "infinit", "infi", "in", "i", "nan", "NAN", "-nan", "nan(123)",
    "nan(", "nan()", "nan(ab", "nan(1_a)x", "na", "nanx", "1e999", "-1e999", "1e-999", "4.9e-324", "2.2250738585072011e-308", "1.7976931348623157e308",
    "1.7976931348623159e308", "3.4028236e38", "1e-46", "123456789012345678901234567890", "0.000000000000000000000000000001", "9007199254740993",
    "1.2.3", "1,5", "1e5e5", "0e0", "-0.0", "00001.5000000", "1e00000000000000000005", "8.5899345920000001e9", "0.1000000000000000055511151231257827021181583404541015625"};
inline const char* const kWords[] = {"abc", "v", "x", "hello,world", "a=b", "\xc3\xa9t\xc3\xa9", "\x01", "\xff\xfe", "#", "]", "a-c", "^", "name:", "%", "%%", "0", "zzz9"};
inline const char* const kLiterals[] = {",", ":", "x", "v ", "/", "%%", "abc", "0", "-", "=", "e", "%7%"};
inline const char* const kSets[] = {"[a-z]", "[^,]", "[0-9.]", "[^\n]", "[]x]", "[^]]", "[a-]", "[-a]", "[abc]", "[^ \t\n]", "[0-9a-fA-Fx]", "[z-a]", "[%]", "[^a-z]", "[a-c-e]", "[+--]", "[]-a]", "[^]a]"};
// Characters of one to four bytes, two spaces among them, and what is no UTF-8.
inline const char* const kWideWords[] = {"h\xc3\xa9llo", "\xc3\xa9", "\xe2\x82\xac" "5", "\xf0\x9f\x98\x80!", "a\xe3\x80\x80z", "\xe2\x80\xa8", "z\xc3\xa9,\xe2\x82\xac]",
                                         "ab\xc3", "\xe2\x82", "\xff", "x\x80y", "\xc3(", "\xf0\x9f\x98 ",
                                         "a\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80"};
inline const char* const kLengths[] = {"hh", "h", "l", "ll", "j", "z", "t", "w8", "w16", "w32", "w64", "wf8", "wf16", "wf32", "wf64"};

struct Case {
    std::string format, text;
    // A letter for each argument: q long double, d double, f float, s and w the
    // address of new memory with a string or a wide one, n a position (not counted),
    // - anything else.
    std::string stored;
};

// One format of up to five parts and a text for it. `conversions` keeps what is
// stored to below eight; %n needs no text.
inline Case make(Random& r) {
    Case c;
    int conversions = 0;
    const uint32_t parts = 1 + r.next(5);
    for (uint32_t i = 0; i < parts && conversions < 8; ++i) {
        std::string text;
        const uint32_t kind = r.next(20);
        if (kind < 4) {
            c.format += r.of(kSpaces);
            text = r.of(kSpaces);
        } else if (kind < 6) {
            text = r.of(kLiterals);
            c.format += text;
            if (text[0] == '%') text = "%";
        } else {
            ++conversions;
            c.format += '%';
            const bool suppress = !r.next(8);
            if (suppress) c.format += '*';
            char type = '-';
            if (!r.next(3)) c.format += std::to_string(r.next(20) ? r.next(12) : 300 + r.next(80));
            if (r.next(3)) text = r.of(kSpaces);
            if (kind < 11) {
                if (!r.next(3)) {
                    // Android takes the width and the length in any order, but the
                    // digits after a 'w' belong to it.
                    const std::string length = r.of(kLengths);
                    c.format.insert(r.next(8) || length[0] == 'w' ? c.format.size() : c.format.find_last_of("%*") + 1, length);
                }
                // The last ones are no conversions, but Android's names of old for %ld, %lo and %d.
                c.format += r.next(5) ? "ddiuxXopb"[r.next(9)] : "DOUBCy"[r.next(6)];
                text += r.of(kIntegers);
            } else if (kind < 16) {
                const uint32_t length = r.next(4);
                if (length < 2) c.format += length ? "L" : "l";
                type = length ? length == 1 ? 'q' : 'f' : 'd';
                c.format += "ffFeEgGaA"[r.next(9)];
                text += r.next(5) ? r.of(kReals) : r.of(kIntegers);
            } else if (kind < 19) {
                // Without a width the memory of a wide text would have to be large.
                const bool wide = !r.next(3), allocate = kind != 17 && !suppress && !r.next(3);
                if (wide && !allocate && kind != 17 && c.format.back() == (suppress ? '*' : '%')) c.format += std::to_string(1 + r.next(12));
                if (allocate) c.format += 'm', type = wide ? 'w' : 's';
                if (wide) c.format += 'l';
                c.format += kind == 16 ? "s" : kind == 17 ? "c" : r.of(kSets);
                text += r.next(wide ? 2 : 10) ? r.of(kWords) : r.of(kWideWords);
            } else {
                type = 'n';
                if (!r.next(3)) c.format += r.of(kLengths);
                c.format += 'n';
            }
            if (!suppress) c.stored += type;
        }
        // Now and then something else than the format asks for, or a very long number.
        if (!r.next(12)) text = r.next(2) ? r.of(kWords) : r.of(kReals);
        if (!r.next(60)) text += std::string(100 + r.next(60), static_cast<char>('0' + r.next(10)));
        c.text += text;
    }
    if (r.next(3)) c.text += r.of(kSpaces);
    if (!r.next(4)) c.text += r.of(kIntegers);
    // Android returns -1 there, whatever was read before.
    if (!r.next(200) && c.stored.find_first_of("sw") == std::string::npos) c.format += r.next(2) ? "%" : "%3l";
    return c;
}

// Puts the text itself, as far as there is room, where `slot` has its address, and
// gives the memory back.
template <class Unit, class Free>
void fetch(unsigned char* slot, size_t room, Free release) {
    Unit* text;
    std::memcpy(&text, slot, sizeof text);
    size_t n = 0;
    while (text[n]) ++n;
    const uint64_t length = n;
    std::memcpy(slot, &length, sizeof length);
    std::memcpy(slot + sizeof length, text, n * sizeof(Unit) < room - sizeof length ? n * sizeof(Unit) : room - sizeof length);
    release(text);
}
// For everything `count` conversions stored of a case.
template <class Free>
void fetch_all(const std::string& stored, int count, unsigned char* slots, size_t slot_size, Free release) {
    for (size_t i = 0; i < stored.size() && count > 0; ++i) {
        if (stored[i] == 's') fetch<char>(slots + i * slot_size, slot_size, release);
        if (stored[i] == 'w') fetch<uint32_t>(slots + i * slot_size, slot_size, release);
        if (stored[i] != 'n') --count;
    }
}

// For messages: anything unprintable as \xx.
inline std::string shown(const std::string& s) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (const char c : s) {
        const auto b = static_cast<unsigned char>(c);
        if (b >= 0x20 && b < 0x7f) out += c;
        else out += {'\\', hex[b >> 4], hex[b & 15]};
    }
    return out;
}

}  // namespace scan_cases
