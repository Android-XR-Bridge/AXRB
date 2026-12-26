// printf and scanf formatting with Android's types: long is 64 bits, wchar_t
// 32 bits, long double IEEE binary128 (passed in v registers, converted to
// double for printing).

#include "libc.h"
#include "quad.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace axrb::hle {

// abi.h declares these; quad.h has the arithmetic.
double quad_to_double(Quad q) { return quad::to_double(q); }
Quad double_to_quad(double d) { return quad::from_double(d); }

namespace libc {
namespace {

void append_utf8(std::string& out, uint32_t c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) {
        out += static_cast<char>(0xc0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3f));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xe0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (c & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (c & 0x3f));
    }
}

// The arguments of a format that numbers them, as "%2$s %1$d" does. Where one
// lies depends on the types of all before it, so the format is gone through
// twice: the first time only to note the types.
class NumberedArgs final : public ArgSource {
public:
    size_t next = 1;  // the one to give next

    uint64_t next_int() override { return take(kInt).integer; }
    double next_double() override { return take(kDouble).real; }
    Quad next_quad() override { return take(kQuad).quad; }

    // Reads them all once their types are known. One that the format leaves out
    // is an int, as on Android (__find_arguments(), libc/stdio/printf_common.h).
    void read(ArgSource& args) {
        for (Argument& a : all_) {
            if (a.type == kInt) a.integer = args.next_int();
            else if (a.type == kDouble) a.real = args.next_double();
            else a.quad = args.next_quad();
        }
        next = 1;
        known_ = true;
    }

private:
    enum Type : uint8_t { kInt, kDouble, kQuad };
    struct Argument {
        Type type = kInt;
        uint64_t integer = 0;
        double real = 0;
        Quad quad{};
    };
    const Argument& take(Type type) {
        if (next > all_.size()) all_.resize(next);
        Argument& a = all_[next++ - 1];
        if (!known_) a.type = type;
        return a;
    }

    std::vector<Argument> all_;
    bool known_ = false;
};

// The number at `p` that a '$' follows, which `p` then moves past; or 0.
size_t argument_number(const char*& p) {
    constexpr size_t kMost = 4096;  // glibc's NL_ARGMAX
    const char* q = p;
    size_t n = 0;
    while (std::isdigit(static_cast<unsigned char>(*q)) && n <= kMost) n = n * 10 + static_cast<size_t>(*q++ - '0');
    if (*q != '$' || n > kMost) return 0;
    if (n) p = q + 1;
    return n;
}

// `numbered`: the arguments once more, where the format may number them.
std::string format_with(const char* fmt, ArgSource& args, NumberedArgs* numbered) {
    std::string out;
    // The argument for the '*' at p.
    const auto star = [&](const char*& p) {
        const size_t next = numbered ? numbered->next : 0, n = argument_number(++p);
        if (n && numbered) numbered->next = n;
        const int value = static_cast<int>(args.next_int());
        if (n && numbered) numbered->next = next;
        return value;
    };
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%') {
            const char* text = p;
            while (p[1] && p[1] != '%') ++p;
            out.append(text, p + 1);
            continue;
        }
        const char* spec_start = p++;
        if (*p == '%') {
            out += '%';
            continue;
        }
        if (const size_t n = argument_number(p); n && numbered) numbered->next = n;
        std::string flags;
        for (; *p && std::strchr("-+ #0'", *p); ++p)
            if (*p != '\'') flags += *p;  // no grouping on Android; Windows does not know the flag
        std::string width, precision;
        bool has_precision = false;
        if (*p == '*') {
            const int64_t v = star(p);
            if (v < 0) flags += '-';
            width = std::to_string(v < 0 ? -v : v);
        } else {
            while (std::isdigit(static_cast<unsigned char>(*p))) width += *p++;
        }
        if (*p == '.') {
            has_precision = true;
            ++p;
            if (*p == '*') {
                const int v = star(p);
                precision = v < 0 ? "" : std::to_string(v);
                if (v < 0) has_precision = false;
            } else {
                while (std::isdigit(static_cast<unsigned char>(*p))) precision += *p++;
                if (precision.empty()) precision = "0";
            }
        }
        // Length: hh h l ll L q j z t
        int length = 0;  // 1 hh, 2 h, 3 l, 4 ll, 5 L, 6 z/j/t (64-bit)
        if (*p == 'h') {
            length = p[1] == 'h' ? 1 : 2;
            p += p[1] == 'h' ? 2 : 1;
        } else if (*p == 'l') {
            length = p[1] == 'l' ? 4 : 3;
            p += p[1] == 'l' ? 2 : 1;
        } else if (*p == 'L' || *p == 'q') {
            length = *p == 'L' ? 5 : 4;
            ++p;
        } else if (*p == 'j' || *p == 'z' || *p == 't') {
            length = 6;
            ++p;
        }
        char conv = *p;
        if (!conv) break;
        // Android's names of old: %S is %ls, %C is %lc, %D is %ld, %O is %lo, %U is %lu.
        if (std::strchr("SCDOU", conv)) length = 3, conv += 'a' - 'A';
        // The C library's printf, with the flags, the width and the precision.
        const auto print = [&](std::string_view conversion, auto value) {
            std::string spec = "%";
            spec.append(flags).append(width);
            if (has_precision) spec.append(1, '.').append(precision);
            spec.append(conversion);
            char buffer[512];
            const int n = std::snprintf(buffer, sizeof buffer, spec.c_str(), value);
            if (n < 0) return;
            const size_t before = out.size(), size = static_cast<size_t>(n);
            if (size < sizeof buffer) {
                out.append(buffer, size);
                return;
            }
            out.resize(before + size + 1);
            std::snprintf(out.data() + before, size + 1, spec.c_str(), value);
            out.pop_back();
        };
        const auto pad = [&](std::string_view text) {
            if (width.empty()) {
                out += text;
                return;
            }
            const int w = std::atoi(width.c_str());
            const size_t n = w > 0 && static_cast<size_t>(w) > text.size() ? static_cast<size_t>(w) - text.size() : 0;
            const bool left = flags.find('-') != std::string::npos;
            if (!left) out.append(n, flags.find('0') != std::string::npos ? '0' : ' ');  // zeros, too, on Android
            out += text;
            if (left) out.append(n, ' ');
        };
        switch (conv) {
            case 'd':
            case 'i': {
                int64_t v = static_cast<int64_t>(args.next_int());
                if (length == 1) v = static_cast<int8_t>(v);
                else if (length == 2) v = static_cast<int16_t>(v);
                else if (length == 0) v = static_cast<int32_t>(v);
                print("lld", static_cast<long long>(v));
                break;
            }
            case 'u':
            case 'x':
            case 'X':
            case 'o':
            case 'b':
            case 'B': {
                uint64_t v = args.next_int();
                if (length == 1) v = static_cast<uint8_t>(v);
                else if (length == 2) v = static_cast<uint16_t>(v);
                else if (length == 0) v = static_cast<uint32_t>(v);
                if (conv == 'b' || conv == 'B') {  // not in every C library
                    std::string prefix, bits;
                    if (v && flags.find('#') != std::string::npos) prefix = {'0', conv};
                    for (; v; v >>= 1) bits.insert(bits.begin(), static_cast<char>('0' + (v & 1)));
                    int digits = 1;
                    if (has_precision) {
                        digits = std::atoi(precision.c_str());
                        std::erase(flags, '0');
                    } else if (flags.find('0') != std::string::npos && flags.find('-') == std::string::npos) {
                        digits = std::max(digits, std::atoi(width.c_str()) - static_cast<int>(prefix.size()));
                    }
                    if (static_cast<size_t>(digits) > bits.size()) bits.insert(0, static_cast<size_t>(digits) - bits.size(), '0');
                    pad(prefix + bits);
                } else {
                    const char conversion[] = {'l', 'l', conv};
                    print({conversion, 3}, static_cast<unsigned long long>(v));
                }
                break;
            }
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G':
            case 'a':
            case 'A': {
                const double v = length == 5 ? quad_to_double(args.next_quad()) : args.next_double();
                print({&conv, 1}, v);
                break;
            }
            case 'c': {
                const uint32_t c = static_cast<uint32_t>(args.next_int());
                std::string text;
                if (length == 3) append_utf8(text, c);
                else text = static_cast<char>(c);
                pad(text);
                break;
            }
            case 's': {
                const uint64_t address = untag(args.next_int());
                const size_t limit = has_precision ? static_cast<size_t>(std::atoll(precision.c_str())) : SIZE_MAX;
                if (address && length == 3) {
                    std::string text;
                    size_t whole = 0;  // the bytes of the characters that fit
                    for (const uint32_t* w = reinterpret_cast<const uint32_t*>(address); *w && text.size() < limit; ++w) {
                        append_utf8(text, *w);
                        if (text.size() <= limit) whole = text.size();
                    }
                    text.resize(whole);
                    pad(text);
                } else {
                    const char* s = address ? reinterpret_cast<const char*>(address) : "(null)";
                    pad({s, strnlen(s, limit)});
                }
                break;
            }
            case 'p': {
                char hex[32];
                std::snprintf(hex, sizeof hex, "0x%llx", static_cast<unsigned long long>(args.next_int()));
                print("s", static_cast<const char*>(hex));
                break;
            }
            case 'n': {
                const uint64_t address = untag(args.next_int());
                if (address) {
                    if (length == 1) *reinterpret_cast<int8_t*>(address) = static_cast<int8_t>(out.size());
                    else if (length == 2) *reinterpret_cast<int16_t*>(address) = static_cast<int16_t>(out.size());
                    else if (length >= 3) *reinterpret_cast<int64_t*>(address) = static_cast<int64_t>(out.size());
                    else *reinterpret_cast<int32_t*>(address) = static_cast<int32_t>(out.size());
                }
                break;
            }
            case 'm': out += error_string(get_errno()); break;
            default:
                // Unknown conversion: print it as written.
                out.append(spec_start, p + 1);
                break;
        }
    }
    return out;
}

}  // namespace

std::string format(const char* fmt, ArgSource& args) {
    if (!fmt) return {};
    if (!std::strchr(fmt, '$')) return format_with(fmt, args, nullptr);
    NumberedArgs numbered;
    format_with(fmt, numbered, &numbered);
    numbered.read(args);
    return format_with(fmt, numbered, &numbered);
}

namespace {

bool scan_store_int(ArgSource& args, int length, bool suppress, uint64_t value) {
    if (suppress) return false;
    const uint64_t address = untag(args.next_int());
    switch (length) {
        case 1: *reinterpret_cast<uint8_t*>(address) = static_cast<uint8_t>(value); break;
        case 2: *reinterpret_cast<uint16_t*>(address) = static_cast<uint16_t>(value); break;
        case 3: case 4: case 6: *reinterpret_cast<uint64_t*>(address) = value; break;
        default: *reinterpret_cast<uint32_t*>(address) = static_cast<uint32_t>(value); break;
    }
    return true;
}

// isspace() of the C locale, without Windows' call for it.
bool is_space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// A text in memory as scan_from() reads it.
class TextInput {
public:
    explicit TextInput(const char* text) : start_(text), at_(text) {}
    int peek() const { return *at_ ? static_cast<unsigned char>(*at_) : -1; }
    void take() { ++at_; }
    void give_back(std::string_view text) { at_ -= text.size(); }
    void fail() {}
    size_t taken() const { return static_cast<size_t>(at_ - start_); }

    // Reads a number with `parse` (a strto* function), which finds its end
    // itself: only a width needs a copy. Copying the rest of the text for each
    // number would make reading a long text quadratic.
    template <class Parse>
    bool number(int, size_t width, Parse parse) {
        std::string field;
        const char* const text = width || old_scanf() ? field.assign(at_, strnlen(at_, width ? width : SIZE_MAX)).c_str() : at_;
        char* end = nullptr;
        parse(text, &end);
        at_ += end - text;
        return end != text;
    }

private:
    const char *start_, *at_;
};

// What a stream's characters must be to go on with a number that begins with
// `text`: scan() may take no more of a stream than that. The base of an integer
// is 0 for %i; kReal is a floating point number.
constexpr int kReal = -1;
class NumberShape {
public:
    explicit NumberShape(int base) : base_(base), prefix_(base == 0 || base == 16 || base == kReal), binary_(base == 0 || base == 2) {}

    bool accepts(const std::string& text, int c) {
        const bool digit = c >= '0' && c <= '9';
        const int lower = c >= 'A' && c <= 'Z' ? c + 32 : c;
        if (text.empty() && (c == '+' || c == '-')) {
            sign_ = 1;
            return true;
        }
        const size_t at = text.size() - sign_;
        if (at == 1 && lower == 'x' && prefix_ && text.back() == '0') {
            hex_ = true;
            digits_ = false;
            return true;
        }
        if (at == 1 && lower == 'b' && binary_ && text.back() == '0') {
            base_ = 2;
            return true;
        }
        const bool hex_digit = digit || (lower >= 'a' && lower <= 'f');
        if (base_ != kReal) {
            if (at == 0 && base_ == 0) base_ = c == '0' ? 8 : 10;
            return hex_ || base_ == 16 ? hex_digit : digit && c - '0' < base_;
        }
        if (at == 0 && (lower == 'i' || lower == 'n')) word_ = lower == 'i' ? "infinity" : "nan(";
        if (word_) {
            if (at < std::strlen(word_)) return lower == word_[at];
            return *word_ == 'n' && text.back() != ')' && (digit || (lower >= 'a' && lower <= 'z') || c == '_' || c == ')');
        }
        if (exponent_) return digit || (text.size() == exponent_ && (c == '+' || c == '-'));
        if (hex_ ? hex_digit : digit) return digits_ = true;
        if (c == '.' && !point_) return point_ = true;
        if (lower == (hex_ ? 'p' : 'e') && digits_) exponent_ = text.size() + 1;
        return exponent_ != 0;
    }

private:
    int base_;
    const bool prefix_, binary_;  // 0x may come, 0b
    size_t sign_ = 0;    // 1 after a sign
    const char* word_ = nullptr;
    bool hex_ = false, digits_ = false, point_ = false;
    size_t exponent_ = 0;  // where the exponent begins
};

// A stream as scan_from() reads it.
class StreamInput {
public:
    explicit StreamInput(ScanInput& stream) : stream_(stream) {}
    int peek() { return stream_.peek(); }
    void take() {
        stream_.take();
        ++taken_;
    }
    void give_back(std::string_view text) {
        stream_.give_back(text);
        taken_ -= text.size();
    }
    void fail() { stream_.fail(); }
    size_t taken() const { return taken_; }

    template <class Parse>
    bool number(int base, size_t width, Parse parse) {
        constexpr size_t kMost = 512;  // as on Android
        NumberShape shape(base);
        std::string text;
        for (int c; (c = peek()) >= 0 && text.size() < (width && width < kMost ? width : kMost) && shape.accepts(text, c); take())
            text += static_cast<char>(c);
        // An unfinished rest, such as the "e+" of "1e+", belongs to what follows.
        char* end = nullptr;
        parse(text.c_str(), &end);
        const auto used = static_cast<size_t>(end - text.c_str());
        if (used < text.size()) give_back(std::string_view(text).substr(used));
        return used != 0;
    }

private:
    ScanInput& stream_;
    size_t taken_ = 0;
};

// Where %lc, %ls and %l[ and those with 'm' put their characters: at the argument's
// address, nowhere with '*' (address 0), or with 'm' in new memory that the argument
// points to at the end.
template <class Unit>
class ScanTarget {
public:
    ScanTarget(uint64_t address, bool allocate, size_t room)
        : argument_(allocate ? address : 0), room_(room), at_(reinterpret_cast<Unit*>(allocate ? reinterpret_cast<uint64_t>(gcalloc(room, sizeof(Unit))) : address)) {}
    ~ScanTarget() {
        if (argument_) gfree(at_);
    }
    ScanTarget(const ScanTarget&) = delete;

    size_t size() const { return size_; }
    bool out_of_memory() const { return argument_ && !at_; }
    // Both false without memory.
    bool add(uint32_t c) {
        if (!put(c)) return false;
        ++size_;
        return true;
    }
    bool finish(bool terminate) {
        if (terminate && !put(0)) return false;
        if (argument_) *reinterpret_cast<Unit**>(argument_) = at_;
        argument_ = 0;
        return true;
    }

private:
    bool put(uint32_t c) {
        if (argument_ && size_ == room_) {
            void* const larger = grealloc(at_, 2 * room_ * sizeof(Unit));
            if (!larger) return false;
            at_ = static_cast<Unit*>(larger);
            room_ *= 2;
        }
        if (at_) at_[size_] = static_cast<Unit>(c);
        return true;
    }

    uint64_t argument_;  // of 'm', until it has the memory
    size_t room_, size_ = 0;
    Unit* at_;
};

// Reads up to `most` characters that belong. False where Android has an input failure.
template <class Input, class Belongs>
bool scan_text(Input& in, size_t most, ScanTarget<char>& out, Belongs belongs, size_t*) {
    for (int c; out.size() < most && (c = in.peek()) >= 0 && belongs(c); in.take())
        if (!out.add(static_cast<uint32_t>(c))) return false;
    return true;
}
// The same with 'l': characters in UTF-8, stored as wchar_t. `dropped` is for %ls:
// it gets the bytes of a character that a space cuts off, which %n does not count.
template <class Input, class Belongs>
bool scan_text(Input& in, size_t most, ScanTarget<uint32_t>& out, Belongs belongs, size_t* dropped) {
    while (in.peek() >= 0 && out.size() < most) {
        uint8_t bytes[4];
        size_t n = 0;
        uint32_t c = 0;
        int64_t length;
        do {
            const int next = in.peek();
            if (n && dropped && is_space(next)) {  // no error, as on Android
                *dropped += n;
                return true;
            }
            if (next >= 0) {
                in.take();
                bytes[n++] = static_cast<uint8_t>(next);
            }
            length = next < 0 ? -1 : decode_utf8(bytes, n, c);
            if (length == -1) {
                if (next >= 0) set_errno(linux_abi::EILSEQ_);
                in.fail();
                return false;
            }
        } while (length == -2);
        if (!belongs(c)) {
            in.give_back({reinterpret_cast<const char*>(bytes), n});
            break;
        }
        if (!out.add(c)) return false;
    }
    return true;
}

// What stands between the '%' and the letter of a conversion, in any order.
struct ScanFlags {
    bool suppress = false, allocate = false;
    bool valid = true;  // false for a %w that Android ends the app for
    size_t width = 0;
    int length = 0;  // as for scan_store_int(); 5 is L

    // Leaves p at the letter.
    void read(const char*& p) {
        for (;; ++p) {
            switch (*p) {
                case '*': suppress = true; break;
                case 'm': allocate = true; break;
                case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
                    width = width * 10 + static_cast<size_t>(*p - '0');
                    break;
                case 'h': length = p[1] == 'h' ? ++p, 1 : 2; break;
                case 'l': length = p[1] == 'l' ? ++p, 4 : 3; break;
                case 'q': length = 4; break;
                case 'L': length = 5; break;
                case 'j': case 'z': case 't': length = 6; break;
                case 'w': {  // int32_t for %w32d, int_fast32_t, which has 64 bits, for %wf32d
                    const bool fast = p[1] == 'f';
                    if (fast) ++p;
                    unsigned bits = 0;
                    for (; p[1] >= '0' && p[1] <= '9'; ++p) bits = std::min(bits, 1000u) * 10 + static_cast<unsigned>(p[1] - '0');
                    length = bits == 8 ? 1 : fast || bits == 64 ? 4 : bits == 16 ? 2 : 0;
                    valid = valid && (bits == 8 || bits == 16 || bits == 32 || bits == 64);
                    break;
                }
                default: return;
            }
        }
    }
};

// strtoll(), which on Android knows the prefix 0b for the bases 0 and 2.
int64_t parse_signed(const char* text, char** end, int base) {
    if (base > 2) return std::strtoll(text, end, base);
    const bool minus = *text == '-';
    const char* const digits = text + (minus || *text == '+');
    if (digits[0] != '0' || (digits[1] | 32) != 'b' || (digits[2] != '0' && digits[2] != '1')) return std::strtoll(text, end, base);
    // Without strtoull(), which takes a second 0b in newer C libraries.
    const uint64_t most = static_cast<uint64_t>(INT64_MAX) + minus;
    uint64_t value = 0;
    const char* p = digits + 2;
    for (; *p == '0' || *p == '1'; ++p) {
        const uint64_t bit = static_cast<uint64_t>(*p - '0');
        value = value > (most - bit) / 2 ? most : value * 2 + bit;
    }
    *end = const_cast<char*>(p);
    return static_cast<int64_t>(minus ? 0 - value : value);
}

template <class Input>
int scan_from(Input& in, const char* fmt, ArgSource& args) {
    int count = 0;
    size_t dropped = 0;
    const auto skip_spaces = [&] {
        while (is_space(in.peek())) in.take();
    };
    const auto at_end = [&] { return count ? count : -1; };
    for (const char* p = fmt; *p; ++p) {
        if (is_space(*p)) {
            skip_spaces();
            continue;
        }
        ScanFlags flags;
        char conv = 0;  // 0: the character itself must come
        if (*p == '%') {
            flags.read(++p);
            conv = *p;
            if (!conv) return -1;
            if (!flags.valid) return count;
        }
        if (!conv || conv == '%') {
            const int c = in.peek();
            if (c < 0) return at_end();
            if (c != static_cast<unsigned char>(*p)) return count;
            in.take();
            continue;
        }
        const bool suppress = flags.suppress, allocate = flags.allocate;
        const size_t width = flags.width;
        int length = flags.length;
        if (conv != 'c' && conv != '[' && conv != 'n') skip_spaces();
        if (conv != 'n' && in.peek() < 0) return at_end();
        switch (conv) {
            default:  // on Android %D is %ld and %O is %lo, any other letter %d or, as a capital, %ld
                if (conv >= 'A' && conv <= 'Z') length = 3;
                [[fallthrough]];
            case 'b': case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
                const bool octal = conv == 'o' || conv == 'O', hexadecimal = conv == 'x' || conv == 'X' || conv == 'p';
                const int base = octal ? 8 : hexadecimal ? 16 : conv == 'i' ? 0 : conv == 'b' ? 2 : 10;
                const bool has_sign = base < 8 || (base == 10 && conv != 'u');
                uint64_t value = 0;
                if (!in.number(base, width, [&](const char* text, char** end) {
                        value = has_sign ? static_cast<uint64_t>(parse_signed(text, end, base)) : std::strtoull(text, end, base);
                        // Windows finds no number in "0x" without a digit after it, Android the 0.
                        const char* const zero = text + (*text == '+' || *text == '-');
                        if (*end == text && *zero == '0') *end = const_cast<char*>(zero + 1);
                    }))
                    return count;
                if (conv == 'p') length = 3;
                if (scan_store_int(args, length, suppress, value)) ++count;
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
                double value = 0;
                const bool is_float = length != 3 && length != 5;
                if (!in.number(kReal, width, [&](const char* text, char** end) { value = is_float ? std::strtof(text, end) : std::strtod(text, end); })) return count;
                if (!suppress) {
                    const uint64_t address = untag(args.next_int());
                    if (length == 3) *reinterpret_cast<double*>(address) = value;
                    else if (length == 5) *reinterpret_cast<Quad*>(address) = double_to_quad(value);
                    else *reinterpret_cast<float*>(address) = static_cast<float>(value);
                    ++count;
                }
                break;
            }
            case 's': case 'c': case '[': {
                bool set[256], negate = false;  // for '['
                if (conv == '[') {
                    std::memset(set, 0, sizeof set);
                    negate = p[1] == '^';
                    if (negate) ++p;
                    int last = -1;
                    while (*++p && (*p != ']' || last < 0)) {
                        int c = static_cast<unsigned char>(*p);
                        // A range, unless it is the wrong way round or the '-' is the last one.
                        if (const int to = static_cast<unsigned char>(p[1]); c == '-' && last >= 0 && to && to != ']' && to >= last) {
                            for (c = to, ++p; last < c;) set[++last] = true;
                        }
                        set[c] = true;
                        last = c;
                    }
                    if (!*p) --p;  // no ']': the format ends here
                }
                const auto belongs = [&](int c) { return conv == 'c' || (conv == 's' ? !is_space(c) : set[c] != negate); };
                const size_t most = width ? width : conv == 'c' ? 1 : SIZE_MAX;
                if (length != 3 && !allocate) {
                    if (!belongs(in.peek())) return count;
                    char* const out = suppress ? nullptr : reinterpret_cast<char*>(untag(args.next_int()));
                    size_t n = 0;
                    for (int c; n < most && (c = in.peek()) >= 0 && belongs(c); ++n) {
                        in.take();
                        if (out) out[n] = static_cast<char>(c);
                    }
                    if (out) {
                        if (conv != 'c') out[n] = 0;
                        ++count;
                    }
                    break;
                }
                const uint64_t address = suppress ? 0 : untag(args.next_int());
                const auto scan_as = [&](auto unit, auto take) {
                    // What 'm' gets to begin with, as on Android.
                    ScanTarget<decltype(unit)> out(address, allocate && !suppress, conv == 'c' ? most : std::min<size_t>(most, 32));
                    if (out.out_of_memory() || !scan_text(in, most, out, take, conv == 's' ? &dropped : nullptr)) return at_end();
                    if (conv == '[' && !out.size()) return count;
                    if (!out.finish(conv != 'c')) return at_end();
                    if (!suppress) ++count;
                    return -2;
                };
                const int ended = length == 3 ? scan_as(uint32_t{}, [&](uint32_t c) {
                    // Only what is one byte can be outside a set.
                    return conv == 'c' || (conv == 's' ? !is_wide_space(c) : c >= 0x80 || set[c] != negate);
                }) : scan_as(char{}, belongs);
                if (ended != -2) return ended;
                break;
            }
            case 'n': scan_store_int(args, length, suppress, in.taken() - dropped); break;
        }
    }
    return count;
}

}  // namespace

bool old_scanf() {
    static const bool old = [] {
        const char* setting = std::getenv("AXRB_DIRECT_SCANF");
        return setting && setting[0] == '0';
    }();
    return old;
}

int scan(const char* input, const char* fmt, ArgSource& args, size_t* consumed) {
    TextInput text(input);
    const int count = scan_from(text, fmt, args);
    if (consumed) *consumed = text.taken();
    return count;
}
int scan(ScanInput& input, const char* fmt, ArgSource& args) {
    StreamInput stream(input);
    return scan_from(stream, fmt, args);
}

}  // namespace libc
}  // namespace axrb::hle
