// printf and scanf formatting with Android's types: long is 64 bits, wchar_t
// 32 bits, long double IEEE binary128 (passed in v registers, converted to
// double for printing).

#include "libc.h"
#include "quad.h"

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

}  // namespace

int scan(const char* input, const char* fmt, ArgSource& args, size_t* consumed) {
    const char* s = input;
    int count = 0;
    bool any_input = false;
    for (const char* p = fmt; *p; ++p) {
        if (std::isspace(static_cast<unsigned char>(*p))) {
            while (std::isspace(static_cast<unsigned char>(*s))) ++s;
            continue;
        }
        if (*p != '%') {
            if (*s != *p) break;
            ++s;
            continue;
        }
        ++p;
        if (*p == '%') {
            while (std::isspace(static_cast<unsigned char>(*s))) ++s;
            if (*s != '%') break;
            ++s;
            continue;
        }
        bool suppress = false;
        if (*p == '*') {
            suppress = true;
            ++p;
        }
        int width = 0;
        while (std::isdigit(static_cast<unsigned char>(*p))) width = width * 10 + (*p++ - '0');
        int length = 0;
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
        const char conv = *p;
        if (conv != 'c' && conv != '[' && conv != 'n')
            while (std::isspace(static_cast<unsigned char>(*s))) ++s;
        if (conv != 'n' && !*s) {
            if (!any_input && count == 0) return -1;
            break;
        }
        const size_t max = width ? static_cast<size_t>(width) : SIZE_MAX;
        std::string field;
        switch (conv) {
            case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
                int base = conv == 'd' || conv == 'u' ? 10 : conv == 'o' ? 8 : conv == 'i' ? 0 : 16;
                field.assign(s, strnlen(s, max));
                char* end = nullptr;
                const uint64_t value = conv == 'd' || conv == 'i' ? static_cast<uint64_t>(std::strtoll(field.c_str(), &end, base))
                                                                  : std::strtoull(field.c_str(), &end, base);
                if (end == field.c_str()) goto done;
                s += end - field.c_str();
                any_input = true;
                if (conv == 'p') length = 3;
                if (scan_store_int(args, length, suppress, value)) ++count;
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
                field.assign(s, strnlen(s, max));
                char* end = nullptr;
                const double value = std::strtod(field.c_str(), &end);
                if (end == field.c_str()) goto done;
                s += end - field.c_str();
                any_input = true;
                if (!suppress) {
                    const uint64_t address = untag(args.next_int());
                    if (length == 3) *reinterpret_cast<double*>(address) = value;
                    else if (length == 5) *reinterpret_cast<Quad*>(address) = double_to_quad(value);
                    else *reinterpret_cast<float*>(address) = static_cast<float>(value);
                    ++count;
                }
                break;
            }
            case 's': {
                const char* start = s;
                while (*s && !std::isspace(static_cast<unsigned char>(*s)) && static_cast<size_t>(s - start) < max) ++s;
                any_input = true;
                if (!suppress) {
                    char* out = reinterpret_cast<char*>(untag(args.next_int()));
                    std::memcpy(out, start, static_cast<size_t>(s - start));
                    out[s - start] = 0;
                    ++count;
                }
                break;
            }
            case 'c': {
                const size_t n = width ? static_cast<size_t>(width) : 1;
                if (strnlen(s, n) < n) goto done;
                any_input = true;
                if (!suppress) {
                    std::memcpy(reinterpret_cast<char*>(untag(args.next_int())), s, n);
                    ++count;
                }
                s += n;
                break;
            }
            case '[': {
                ++p;
                bool negate = false;
                if (*p == '^') {
                    negate = true;
                    ++p;
                }
                bool set[256] = {};
                if (*p == ']') {
                    set[static_cast<unsigned char>(']')] = true;
                    ++p;
                }
                for (; *p && *p != ']'; ++p) {
                    if (p[1] == '-' && p[2] && p[2] != ']') {
                        for (int c = static_cast<unsigned char>(p[0]); c <= static_cast<unsigned char>(p[2]); ++c) set[c] = true;
                        p += 2;
                    } else {
                        set[static_cast<unsigned char>(*p)] = true;
                    }
                }
                const char* start = s;
                while (*s && set[static_cast<unsigned char>(*s)] != negate && static_cast<size_t>(s - start) < max) ++s;
                if (s == start) goto done;
                any_input = true;
                if (!suppress) {
                    char* out = reinterpret_cast<char*>(untag(args.next_int()));
                    std::memcpy(out, start, static_cast<size_t>(s - start));
                    out[s - start] = 0;
                    ++count;
                }
                break;
            }
            case 'n':
                scan_store_int(args, length, suppress, static_cast<uint64_t>(s - input));
                break;
            default:
                goto done;
        }
    }
done:
    if (consumed) *consumed = static_cast<size_t>(s - input);
    return count;
}

}  // namespace libc
}  // namespace axrb::hle
