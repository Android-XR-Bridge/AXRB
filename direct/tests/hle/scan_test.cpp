// sscanf's parsing (scan(), src/hle/libc_format.cpp) against the way it was done
// before: each number's text, up to the end of the whole text, copied and given
// to strto*. That code is kept here as the reference. Many made-up formats and
// texts must give the same count, position and stored bytes from both.
//
// Every text ends right before a page nobody may read, so reading past its end
// ends the test. Prints SCAN_PASS, or the cases that differ.
//   axrb-scan-test [cases] [first seed]

#include "hle/libc.h"
#include "scan_cases.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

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
std::string axrb::hle::libc::error_string(int) { return {}; }

namespace {

using namespace axrb;
using namespace axrb::hle;

namespace before {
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
}  // namespace before

constexpr size_t kPage = 65536;
constexpr int kSlots = 9;
constexpr size_t kSlotSize = 1200;  // more than the longest text

// A copy of `text` whose last byte is the last one before an unreadable page.
const char* at_page_end(const std::string& text, bool terminated = true) {
    static char* const pages = [] {
#ifdef _WIN32
        char* p = static_cast<char*>(VirtualAlloc(nullptr, 2 * kPage, MEM_RESERVE, PAGE_NOACCESS));
        VirtualAlloc(p, kPage, MEM_COMMIT, PAGE_READWRITE);
#else
        char* p = static_cast<char*>(mmap(nullptr, 2 * kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        mprotect(p, kPage, PROT_READ | PROT_WRITE);
#endif
        return p;
    }();
    const size_t size = text.size() + terminated;
    return static_cast<const char*>(std::memcpy(pages + kPage - size, text.c_str(), size));
}

class Slots final : public ArgSource {
public:
    explicit Slots(unsigned char* at) : at_(at) {}
    uint64_t next_int() override { return reinterpret_cast<uint64_t>(at_ + kSlotSize * static_cast<size_t>(next_++)); }
    double next_double() override { return 0; }
    Quad next_quad() override { return {}; }

private:
    unsigned char* at_;
    int next_ = 0;
};

struct Result {
    int count = 0;
    size_t consumed = 0;
    alignas(16) unsigned char stored[kSlots * kSlotSize];
};
template <class Scan>
const Result& run(Scan scan, Result& r, const char* text, const char* format) {
    r.consumed = 12345;  // left alone where nothing could be read
    std::memset(r.stored, 0xee, sizeof r.stored);
    Slots slots(r.stored);
    r.count = scan(text, format, slots, &r.consumed);
    return r;
}
int first_difference(const Result& a, const Result& b) {
    if (a.count != b.count || a.consumed != b.consumed) return 0;
    for (int i = 0; i < kSlots; ++i)
        if (std::memcmp(a.stored + i * kSlotSize, b.stored + i * kSlotSize, kSlotSize)) return i;
    return -1;
}

int failures = 0;
bool same(const std::string& format, const std::string& text, bool terminated = true) {
    static Result a, b;
    const char* at = at_page_end(text, terminated);
    run(before::scan, a, at, format.c_str());
    run(libc::scan, b, at, format.c_str());
    const int slot = first_difference(a, b);
    if (slot < 0) return true;
    if (++failures <= 20) {
        std::printf("FAIL \"%s\" of \"%s\": before %d, %zu characters; now %d, %zu; value %d:", scan_cases::shown(format).c_str(),
                    scan_cases::shown(text).c_str(), a.count, a.consumed, b.count, b.consumed, slot);
        for (int i = 0; i < 8; ++i) std::printf(" %02x/%02x", a.stored[slot * kSlotSize + i], b.stored[slot * kSlotSize + i]);
        std::printf("\n");
    }
    return false;
}

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++failures; \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
        } \
    } while (0)

void test_known() {
    static Result r;
    const auto number = [](int slot) {
        double d;
        std::memcpy(&d, r.stored + slot * kSlotSize, 8);
        return d;
    };
    // A width cuts an exponent and a hexadecimal prefix.
    run(libc::scan, r, at_page_end("1e5"), "%2lf");
    CHECK(r.count == 1 && number(0) == 1 && r.consumed == 1);
    run(libc::scan, r, at_page_end("0x1.8p3 inf -nan(7)"), "%lf %lf %lf");
    CHECK(r.count == 3 && number(0) == 12 && std::isinf(number(1)) && std::isnan(number(2)) && r.consumed == 19);
    run(libc::scan, r, at_page_end("99999999999999999999 1e999"), "%lld %lf");
    int64_t most;
    std::memcpy(&most, r.stored, 8);
    CHECK(r.count == 2 && most == INT64_MAX && std::isinf(number(1)));
    // A field that ends with its width need not be terminated.
    run(libc::scan, r, at_page_end("12.5", false), "%4lf");
    CHECK(r.count == 1 && number(0) == 12.5);
    CHECK(same("%4d", "1234", false) && same("%2d%2x", "12ff", false));
}

// A model's vertices, read from one text the way small loaders do.
void test_long_text() {
    std::string text;
    char line[64];
    for (int i = 0; i < 1500; ++i) {
        std::snprintf(line, sizeof line, "v %.6f %d %.4e\n", i / 7.0, i * 31, i * 1e-9);
        text += line;
    }
    const char* at = at_page_end(text);
    static Result r;
    int read = 0;
    for (; run(libc::scan, r, at, "v %lf %d %lf ").count == 3; ++read) {
        double x;
        int y;
        std::memcpy(&x, r.stored, 8);
        std::memcpy(&y, r.stored + kSlotSize, 4);
        if (std::fabs(x - read / 7.0) > 1e-6 || y != read * 31) break;
        at += r.consumed;
    }
    CHECK(read == 1500 && !*at);
}

}  // namespace

int main(int argc, char** argv) {
    const uint64_t cases = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 500000;
    const uint64_t first = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;
    test_known();
    test_long_text();
    uint64_t stored = 0;
    for (uint64_t seed = first; seed < first + cases; ++seed) {
        scan_cases::Random random(seed);
        const scan_cases::Case c = scan_cases::make(random);
        same(c.format, c.text);
        static Result r;
        if (run(libc::scan, r, c.text.c_str(), c.format.c_str()).count > 0) ++stored;
    }
    // Most of the made-up texts must fit their formats, or little is tested.
    if (cases >= 1000) CHECK(stored > cases / 2);
    std::printf(failures ? "SCAN_FAIL %d\n" : "SCAN_PASS\n", failures);
    return failures != 0;
}
