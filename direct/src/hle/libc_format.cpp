// printf and scanf formatting with Android's types: long is 64 bits, wchar_t
// 32 bits, long double IEEE binary128 (passed in v registers, converted to
// double for printing).

#include "libc.h"
#include "quad.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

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

}  // namespace

std::string format(const char* fmt, ArgSource& args) {
    std::string out;
    if (!fmt) return out;
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%') {
            out += *p;
            continue;
        }
        const char* spec_start = p++;
        if (*p == '%') {
            out += '%';
            continue;
        }
        // Positional arguments (%1$d) are rare in games; they are read in order.
        const char* digits = p;
        while (std::isdigit(static_cast<unsigned char>(*p))) ++p;
        if (*p != '$') p = digits;
        else ++p;
        std::string flags;
        while (*p && std::strchr("-+ #0'", *p)) flags += *p++;
        std::string width, precision;
        bool has_precision = false;
        if (*p == '*') {
            width = std::to_string(static_cast<int>(args.next_int()));
            ++p;
        } else {
            while (std::isdigit(static_cast<unsigned char>(*p))) width += *p++;
        }
        if (*p == '.') {
            has_precision = true;
            ++p;
            if (*p == '*') {
                const int v = static_cast<int>(args.next_int());
                precision = v < 0 ? "" : std::to_string(v);
                if (v < 0) has_precision = false;
                ++p;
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
        const char conv = *p;
        if (!conv) break;
        std::string spec = "%" + flags + width + (has_precision ? "." + precision : "");
        char buffer[512];
        switch (conv) {
            case 'd':
            case 'i': {
                int64_t v = static_cast<int64_t>(args.next_int());
                if (length == 1) v = static_cast<int8_t>(v);
                else if (length == 2) v = static_cast<int16_t>(v);
                else if (length == 0) v = static_cast<int32_t>(v);
                std::snprintf(buffer, sizeof buffer, (spec + "lld").c_str(), static_cast<long long>(v));
                out += buffer;
                break;
            }
            case 'u':
            case 'x':
            case 'X':
            case 'o':
            case 'b': {
                uint64_t v = args.next_int();
                if (length == 1) v = static_cast<uint8_t>(v);
                else if (length == 2) v = static_cast<uint16_t>(v);
                else if (length == 0) v = static_cast<uint32_t>(v);
                if (conv == 'b') {
                    std::string bits;
                    do {
                        bits.insert(bits.begin(), static_cast<char>('0' + (v & 1)));
                        v >>= 1;
                    } while (v);
                    std::snprintf(buffer, sizeof buffer, (spec + "s").c_str(), bits.c_str());
                } else {
                    std::snprintf(buffer, sizeof buffer, (spec + "ll" + conv).c_str(), static_cast<unsigned long long>(v));
                }
                out += buffer;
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
                const int n = std::snprintf(buffer, sizeof buffer, (spec + conv).c_str(), v);
                if (n >= static_cast<int>(sizeof buffer)) {
                    std::string big(static_cast<size_t>(n) + 1, '\0');
                    std::snprintf(big.data(), big.size(), (spec + conv).c_str(), v);
                    big.resize(static_cast<size_t>(n));
                    out += big;
                } else {
                    out += buffer;
                }
                break;
            }
            case 'c': {
                const uint32_t c = static_cast<uint32_t>(args.next_int());
                std::string text;
                if (length == 3) append_utf8(text, c);
                else text = std::string(1, static_cast<char>(c));
                const int w = width.empty() ? 0 : std::atoi(width.c_str());
                const bool left = flags.find('-') != std::string::npos;
                if (!left)
                    for (int i = static_cast<int>(text.size()); i < w; ++i) out += ' ';
                out += text;
                if (left)
                    for (int i = static_cast<int>(text.size()); i < w; ++i) out += ' ';
                break;
            }
            case 's': {
                const uint64_t address = untag(args.next_int());
                std::string text;
                const size_t limit = has_precision ? static_cast<size_t>(std::atoll(precision.c_str())) : SIZE_MAX;
                if (!address) {
                    text = "(null)";
                } else if (length == 3) {
                    for (const uint32_t* w = reinterpret_cast<const uint32_t*>(address); *w && text.size() < limit; ++w)
                        append_utf8(text, *w);
                } else {
                    const char* s = reinterpret_cast<const char*>(address);
                    text.assign(s, strnlen(s, limit));
                }
                if (text.size() > limit) text.resize(limit);
                const int w = width.empty() ? 0 : std::atoi(width.c_str());
                const bool left = flags.find('-') != std::string::npos;
                if (!left)
                    for (int i = static_cast<int>(text.size()); i < w; ++i) out += ' ';
                out += text;
                if (left)
                    for (int i = static_cast<int>(text.size()); i < w; ++i) out += ' ';
                break;
            }
            case 'p': {
                const uint64_t v = args.next_int();
                std::snprintf(buffer, sizeof buffer, (spec + "s").c_str(),
                              (std::string("0x") + [&] {
                                  char hex[32];
                                  std::snprintf(hex, sizeof hex, "%llx", static_cast<unsigned long long>(v));
                                  return std::string(hex);
                              }()).c_str());
                out += buffer;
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
    // AXRB_DIRECT_SCANF=0: the old way.
    static const bool copy_always = [] {
        const char* setting = std::getenv("AXRB_DIRECT_SCANF");
        return setting && setting[0] == '0';
    }();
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
        // The text of a number for strto*, which find its end themselves: only a
        // width needs a copy. Copying the rest of the text for each number would
        // make reading a long text quadratic.
        std::string field;
        const auto number = [&] { return width || copy_always ? field.assign(s, strnlen(s, max)).c_str() : s; };
        switch (conv) {
            case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
                int base = conv == 'd' || conv == 'u' ? 10 : conv == 'o' ? 8 : conv == 'i' ? 0 : 16;
                const char* const text = number();
                char* end = nullptr;
                const uint64_t value = conv == 'd' || conv == 'i' ? static_cast<uint64_t>(std::strtoll(text, &end, base))
                                                                  : std::strtoull(text, &end, base);
                if (end == text) goto done;
                s += end - text;
                any_input = true;
                if (conv == 'p') length = 3;
                if (scan_store_int(args, length, suppress, value)) ++count;
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
                const char* const text = number();
                char* end = nullptr;
                const double value = std::strtod(text, &end);
                if (end == text) goto done;
                s += end - text;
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
