// The scanf family's parsing (scan(), src/hle/libc_format.cpp) on the host: a
// text in memory and a stream of the same characters must give the same count,
// position and stored bytes, for many made-up formats and texts. scanf_test.cpp
// compares both with Android's own in the runtime.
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
namespace axrb::hle::libc {
std::string error_string(int) { return {}; }
int blocks = 0;  // of memory in use
void* gcalloc(size_t count, size_t size) {
    ++blocks;
    return std::calloc(count, size);
}
void* grealloc(void* p, size_t size) { return std::realloc(p, size); }
void gfree(void* p) {
    --blocks;
    std::free(p);
}
int64_t decode_utf8(const uint8_t* s, size_t n, uint32_t& out) {
    const size_t length = *s < 0x80 ? 1 : *s >= 0xf0 ? 4 : *s >= 0xe0 ? 3 : 2;
    if (*s >= 0xf8 || (*s >= 0x80 && *s < 0xc0)) return -1;
    out = length == 1 ? *s : *s & (0x7fu >> length);
    for (size_t i = 1; i < length; ++i) {
        if (i == n) return -2;
        if ((s[i] & 0xc0) != 0x80) return -1;
        out = out << 6 | (s[i] & 0x3f);
    }
    return *s ? static_cast<int64_t>(length) : 0;
}
bool is_wide_space(uint32_t c) { return c == ' ' || (c >= 9 && c <= 13) || c == 0x2028 || c == 0x3000; }
}  // namespace axrb::hle::libc

namespace {

using namespace axrb;
using namespace axrb::hle;

constexpr size_t kPage = 65536;
constexpr int kSlots = 9;
constexpr size_t kSlotSize = 1600;  // more than the longest text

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
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++failures; \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
        } \
    } while (0)

// The text as a stream that gives a few characters at a time.
class Characters final : public libc::ScanInput {
public:
    explicit Characters(const char* text) : start_(reinterpret_cast<const uint8_t*>(text)) { at_ = end_ = start_; }
    void give_back(std::string_view text) override {
        CHECK(at_ >= start_ + text.size() && at_ <= end_);
        at_ -= text.size();
        CHECK(!std::memcmp(at_, text.data(), text.size()));
        end_ = at_;  // peek() has to ask for it again
    }
    void fail() override { failed_ = true; }
    bool failed() const { return failed_; }
    size_t taken() const {
        CHECK(at_ <= end_);
        return static_cast<size_t>(at_ - start_);
    }

private:
    bool more() override {
        CHECK(at_ == end_);
        for (size_t most = static_cast<size_t>(at_ - start_) % 7 + 1; most && *end_; --most) ++end_;
        return at_ < end_;
    }

    const uint8_t* start_;
    bool failed_ = false;
};
int scan_text(const char* text, const char* format, ArgSource& args, size_t* consumed) { return libc::scan(text, format, args, consumed); }
int scan_stream(const char* text, const char* format, ArgSource& args, size_t* consumed) {
    Characters stream(text);
    const int count = libc::scan(stream, format, args);
    *consumed = stream.taken();
    return count;
}

bool same(const std::string& format, const std::string& text, const std::string& stored) {
    static Result a, b;
    const char* at = at_page_end(text);
    run(scan_text, a, at, format.c_str());
    run(scan_stream, b, at, format.c_str());
    for (Result* r : {&a, &b}) scan_cases::fetch_all(stored, r->count, r->stored, kSlotSize, libc::gfree);
    CHECK(!libc::blocks);
    const int slot = first_difference(a, b);
    if (slot < 0) return true;
    if (++failures <= 20) {
        std::printf("FAIL \"%s\" of \"%s\": text %d, %zu characters; stream %d, %zu; value %d:", scan_cases::shown(format).c_str(),
                    scan_cases::shown(text).c_str(), a.count, a.consumed, b.count, b.consumed, slot);
        for (int i = 0; i < 8; ++i) std::printf(" %02x/%02x", a.stored[slot * kSlotSize + i], b.stored[slot * kSlotSize + i]);
        std::printf("\n");
    }
    return false;
}

void test_known() {
    static Result r;
    const auto number = [](int slot) {
        double d;
        std::memcpy(&d, r.stored + slot * kSlotSize, 8);
        return d;
    };
    // A width cuts an exponent and a hexadecimal prefix.
    run(scan_text, r, at_page_end("1e5"), "%2lf");
    CHECK(r.count == 1 && number(0) == 1 && r.consumed == 1);
    run(scan_text, r, at_page_end("0x1.8p3 inf -nan(7)"), "%lf %lf %lf");
    CHECK(r.count == 3 && number(0) == 12 && std::isinf(number(1)) && std::isnan(number(2)) && r.consumed == 19);
    run(scan_text, r, at_page_end("99999999999999999999 1e999"), "%lld %lf");
    int64_t most;
    std::memcpy(&most, r.stored, 8);
    CHECK(r.count == 2 && most == INT64_MAX && std::isinf(number(1)));
    // A float is rounded once: as a double first, this one would be 1024 less.
    run(scan_text, r, at_page_end("18.5899345920000001e9"), "%f");
    const float once = 18.5899345920000001e9f;
    CHECK(r.count == 1 && !std::memcmp(r.stored, &once, 4) && once != static_cast<float>(18.5899345920000001e9));
    // A field that ends with its width need not be terminated.
    run(scan_text, r, at_page_end("12.5", false), "%4lf");
    CHECK(r.count == 1 && number(0) == 12.5);
    run(scan_text, r, at_page_end("12ff", false), "%2d%2x");
    CHECK(r.count == 2 && r.stored[0] == 12 && r.stored[kSlotSize] == 255);
    // What Android's does and others do not: a 0 before an x that begins no
    // number, %c with fewer characters than it asks for, no spaces before %%.
    for (const auto scan : {scan_text, scan_stream}) {
        run(scan, r, "0xg", "%x%c");
        CHECK(r.count == 2 && r.stored[0] == 0 && r.stored[kSlotSize] == 'x' && r.consumed == 2);
        run(scan, r, "ab", "%5c");
        CHECK(r.count == 1 && !std::memcmp(r.stored, "ab\xee", 3));
        run(scan, r, " %", "%%");
        CHECK(r.count == 0 && r.consumed == 0);
        run(scan, r, "1e+ 2", "%lf%c");
        CHECK(r.count == 2 && number(0) == 1 && r.stored[kSlotSize] == 'e');
        // Characters in UTF-8 become wchar_t; the set ends at a byte, not within a character.
        run(scan, r, "a\xc3\xa9\xe2\x82\xac,", "%l[^,]%lc%lc");
        const uint32_t wide[] = {'a', 0xe9, 0x20ac, 0};
        CHECK(r.count == 2 && !std::memcmp(r.stored, wide, sizeof wide) && r.stored[kSlotSize] == ',' && r.stored[2 * kSlotSize] == 0xee);
        // The end before anything was stored is -1, something else than asked for 0.
        CHECK(run(scan, r, "", "a%d").count == -1 && run(scan, r, "7", "%*d%d").count == -1 && run(scan, r, "b", "a%d").count == 0);
    }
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
    for (; run(scan_text, r, at, "v %lf %d %lf ").count == 3; ++read) {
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
        same(c.format, c.text, c.stored);
        static Result r;
        if (run(scan_text, r, c.text.c_str(), c.format.c_str()).count > 0) ++stored;
        scan_cases::fetch_all(c.stored, r.count, r.stored, kSlotSize, libc::gfree);
    }
    // Most of the made-up texts must fit their formats, or little is tested.
    if (cases >= 1000) CHECK(stored > cases / 2);
    std::printf(failures ? "SCAN_FAIL %d\n" : "SCAN_PASS\n", failures);
    return failures != 0;
}
