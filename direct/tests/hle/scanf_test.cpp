// The scanf family of the runtime (src/hle/libc_format.cpp, libc_stdio.cpp)
// against Android's own: this arm64 library carries bionic's stdio from the
// NDK's static libc and reads the same made-up texts, files and streams with
// both. What they return and store, the position in the stream, its end and its
// error must be the same after every call. strtol and its family are compared the
// same way.
//
// Long doubles are compared as doubles, which is all the runtime reads of them.

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <malloc.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>

#include "scan_cases.h"

// What bionic's stdio wants of the rest of bionic and never gets to use here,
// apart from the open mode.
extern "C" {

#define UNUSED(name) \
    void name() { abort(); }
UNUSED(__fgetwc_unlock)
UNUSED(__vfprintf)
UNUSED(__vfwprintf)
UNUSED(__vfwscanf)
UNUSED(__swbuf)
UNUSED(__sfvwrite)
UNUSED(async_safe_fatal_va_list)
void axrb_get_shell_path() __asm__("__bionic_get_shell_path");
UNUSED(axrb_get_shell_path)
int __sflags(const char*, int* flags) {
    *flags = O_RDONLY;
    return 4;  // __SRD
}
}

namespace {

using namespace scan_cases;

// The functions under test, once the runtime's and once bionic's.
struct Stdio {
    const char* name;
    FILE* (*open)(const char*, const char*);
    FILE* (*open_fd)(int, const char*);
    FILE* (*open_functions)(const void*, int (*)(void*, char*, int), int (*)(void*, const char*, int), fpos_t (*)(void*, fpos_t, int), int (*)(void*));
    int (*close)(FILE*);
    int (*scan_text)(const char*, const char*, ...);
    int (*scan)(FILE*, const char*, ...);
    int (*get)(FILE*);
    int (*unget)(int, FILE*);
    int (*ended)(FILE*);
    int (*failed)(FILE*);
    long (*tell)(FILE*);
    int (*seek)(FILE*, long, int);
    int (*buffering)(FILE*, char*, int, size_t);
};
const Stdio bionic = {"Android", fopen, fdopen, funopen, fclose, sscanf, fscanf, fgetc, ungetc, feof, ferror, ftell, fseek, setvbuf};
template <class F>
void find(F& f, const char* name) {
    f = reinterpret_cast<F>(dlsym(RTLD_DEFAULT, name));
}
int (*say)(const char*, ...);
Stdio find_runtime() {
    Stdio r{};
    r.name = "runtime";
    find(r.open, "fopen"), find(r.open_fd, "fdopen"), find(r.open_functions, "funopen"), find(r.close, "fclose");
    find(r.scan_text, "sscanf"), find(r.scan, "fscanf"), find(r.get, "fgetc"), find(r.unget, "ungetc"), find(r.ended, "feof");
    find(r.failed, "ferror"), find(r.tell, "ftell"), find(r.seek, "fseek"), find(r.buffering, "setvbuf");
    find(say, "printf");
    return r;
}
Stdio runtime;

int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++failures; \
            say("FAILED line %d: %s\n", __LINE__, #condition); \
        } \
    } while (0)

constexpr int kSlots = 9;
constexpr size_t kSlotSize = 8192;

struct Result {
    int count, ended, failed;
    long position;
    alignas(16) unsigned char stored[kSlots][kSlotSize];

    void clear() { memset(this, 0, sizeof *this), memset(stored, 0xee, sizeof stored); }
    bool untouched(int slot) const {
        return std::all_of(stored[slot], stored[slot] + 4, [](unsigned char c) { return c == 0xee; });
    }
    template <class F, class From>
    void scan(F f, From from, const char* format) {
        count = f(from, format, stored[0], stored[1], stored[2], stored[3], stored[4], stored[5], stored[6], stored[7], stored[8]);
    }
    // One value for each number that counts as the same.
    template <class T>
    void settle(int slot) {
        if (untouched(slot)) return;
        T value;
        memcpy(&value, stored[slot], sizeof value);
        double as_double = static_cast<double>(value);
        if (isnan(as_double)) as_double = 12345;
        memset(stored[slot], 0, 16);
        memcpy(stored[slot], &as_double, sizeof as_double);
    }
    void settle(const std::string& types) {
        for (size_t i = 0; i < types.size(); ++i) {
            if (types[i] == 'q') settle<long double>(static_cast<int>(i));
            if (types[i] == 'd') settle<double>(static_cast<int>(i));
            if (types[i] == 'f') settle<float>(static_cast<int>(i));
        }
    }
};
Result a, b;

bool same(const char* what, uint64_t seed, const Case& c, const std::string& text) {
    for (Result* r : {&a, &b}) fetch_all(c.stored, r->count, r->stored[0], kSlotSize, free);
    // Where a set matches nothing Android's %m[ leaves an address that is no result.
    for (size_t i = 0, counted = 0; i < c.stored.size(); ++i) {
        if (c.stored[i] != 'n') ++counted;
        if ((c.stored[i] == 's' || c.stored[i] == 'w') && static_cast<int>(counted) > b.count) memset(b.stored[i], 0xee, sizeof(void*));
    }
    a.settle(c.stored);
    b.settle(c.stored);
    if (!memcmp(&a, &b, sizeof a)) return true;
    if (++failures > 20) return false;
    int slot = 0;
    while (slot < kSlots - 1 && !memcmp(a.stored[slot], b.stored[slot], kSlotSize)) ++slot;
    say("FAILED %s %llu: \"%s\" of \"%s\"\n", what, static_cast<unsigned long long>(seed), shown(c.format).c_str(), shown(text.substr(0, 160)).c_str());
    for (const Result* r : {&a, &b}) {
        say("  %s: %d, at %ld, end %d, error %d, value %d:", r == &a ? "runtime" : "Android", r->count, r->position, r->ended, r->failed, slot);
        for (int i = 0; i < 16; ++i) say(" %02x", r->stored[slot][i]);
        say("\n");
    }
    return false;
}

void test_texts(uint64_t cases) {
    uint64_t stored = 0;
    for (uint64_t seed = 1; seed <= cases; ++seed) {
        Random random(seed);
        const Case c = make(random);
        a.clear(), b.clear();
        a.scan(runtime.scan_text, c.text.c_str(), c.format.c_str());
        b.scan(bionic.scan_text, c.text.c_str(), c.format.c_str());
        same("text", seed, c, c.text);
        if (b.count > 0) ++stored;
    }
    CHECK(stored > cases / 2);  // or little is tested
}

const char kPath[] = "/data/local/tmp/scanf-test.txt";
void write_file(const std::string& text) {
    const int fd = open(kPath, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    CHECK(fd >= 0 && write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()));
    close(fd);
}

// A stream of functions that gives the text in pieces of odd sizes.
struct Pieces {
    std::string text;
    size_t at = 0;
    static int read(void* cookie, char* out, int room) {
        auto& p = *static_cast<Pieces*>(cookie);
        const size_t n = std::min({static_cast<size_t>(room), p.text.size() - p.at, p.at % 5 + 1});
        memcpy(out, p.text.data() + p.at, n);
        p.at += n;
        return static_cast<int>(n);
    }
};

// A file of several made-up texts, read with their formats and with others, and
// with what else moves the position of a stream.
void test_streams(uint64_t cases) {
    for (uint64_t seed = 1; seed <= cases; ++seed) {
        Random random(seed * 7919);
        std::string text(random.next(4) ? 0 : 4070 + random.next(40), ' ');  // around the end of a buffer
        Case all[24];
        const uint32_t used = 1 + random.next(24);
        for (uint32_t i = 0; i < used; ++i) {
            all[i] = make(random);
            text += all[i].text;
            if (random.next(3)) text += random.of(kSpaces);
            if (!random.next(40)) text += '\0';
        }
        const bool functions = !random.next(3), unbuffered = !functions && !random.next(3);
        // Android's fread(), which its %c uses, mixes up what was given back to
        // an unbuffered stream or to one nobody has read from: not done here.
        const bool may_give_back = !unbuffered && random.next(2);
        Pieces first{text}, second{text};
        FILE *f, *g;
        if (functions) {
            f = runtime.open_functions(&first, Pieces::read, nullptr, nullptr, nullptr);
            g = bionic.open_functions(&second, Pieces::read, nullptr, nullptr, nullptr);
        } else {
            write_file(text);
            f = runtime.open(kPath, "r");
            g = bionic.open(kPath, "r");
            if (unbuffered) runtime.buffering(f, nullptr, _IONBF, 0), bionic.buffering(g, nullptr, _IONBF, 0);
        }
        CHECK(f && g);
        if (!f || !g) return;
        if (may_give_back) CHECK(runtime.get(f) == bionic.get(g));
        for (uint32_t step = 0; step < used + 6; ++step) {
            a.clear(), b.clear();
            Case c;
            const uint32_t what = random.next(12);
            if (what == 0) {
                c.format = "fgetc";
                a.count = runtime.get(f), b.count = bionic.get(g);
            } else if (what == 1 && may_give_back) {
                c.format = "ungetc";
                const int back = static_cast<int>("7 x-0."[random.next(6)]);
                a.count = runtime.unget(back, f), b.count = bionic.unget(back, g);
            } else if (what == 2 && !functions) {
                c.format = "fseek";
                const long to = static_cast<long>(random.next(static_cast<uint32_t>(text.size()) + 1));
                a.count = runtime.seek(f, to, SEEK_SET), b.count = bionic.seek(g, to, SEEK_SET);
            } else {
                c = random.next(10) ? all[step % used] : make(random);
                if (unbuffered && c.format.find('c') != std::string::npos) continue;
                a.scan(runtime.scan, f, c.format.c_str());
                b.scan(bionic.scan, g, c.format.c_str());
            }
            a.ended = runtime.ended(f) != 0, b.ended = bionic.ended(g) != 0;
            a.failed = runtime.failed(f) != 0, b.failed = bionic.failed(g) != 0;
            if (!functions) a.position = runtime.tell(f), b.position = bionic.tell(g);
            const std::string rest = functions || b.position < 0 ? text : text.substr(std::min(text.size(), static_cast<size_t>(b.position)));
            if (!same(functions ? "functions" : "file", seed, c, rest)) break;
        }
        // What is left must be the same, too.
        for (;;) {
            const int x = runtime.get(f), y = bionic.get(g);
            if (x != y) {
                if (++failures <= 20) say("FAILED rest of %llu: %d, Android %d\n", static_cast<unsigned long long>(seed), x, y);
                break;
            }
            if (y < 0) break;
        }
        runtime.close(f), bionic.close(g);
    }
    unlink(kPath);
}

// %mc and %mlc: as many characters as there are, and no null character after them.
void test_allocated_characters() {
    const std::string text = "a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80z\xc3\xa9";
    const size_t starts[] = {0, 1, 3, 6, 10, 11, 13};
    for (size_t width = 1; width <= 60; ++width) {
        const std::string narrow = "%" + std::to_string(width) + "mc", wide = "%" + std::to_string(width) + "mlc";
        for (size_t characters = 0; characters <= 6; ++characters) {
            const std::string part = text.substr(0, starts[characters]);
            char *x = nullptr, *y = nullptr;
            const int read = runtime.scan_text(part.c_str(), narrow.c_str(), &x), expected = bionic.scan_text(part.c_str(), narrow.c_str(), &y);
            CHECK(read == expected && !x == !y);
            if (x && y) CHECK(malloc_usable_size(x) >= width && !memcmp(x, y, std::min(width, part.size())));
            free(x), free(y);
            wchar_t *v = nullptr, *w = nullptr;
            CHECK(runtime.scan_text(part.c_str(), wide.c_str(), &v) == bionic.scan_text(part.c_str(), wide.c_str(), &w) && !v == !w);
            if (v && w) CHECK(malloc_usable_size(v) >= width * sizeof(wchar_t) && !memcmp(v, w, std::min(width, characters) * sizeof(wchar_t)));
            free(v), free(w);
        }
    }
    // Memory that is not there ends the input, on both sides.
    char* none = nullptr;
    for (const Stdio* s : {&std::as_const(runtime), &bionic}) CHECK(s->scan_text("abc", "%4000000000000000mc", &none) == -1 && !none);
    int number = 0;
    for (const Stdio* s : {&std::as_const(runtime), &bionic}) CHECK(s->scan_text("5abc", "%d%4000000000000000mc", &number, &none) == 1 && number == 5 && !none);
    // A long text makes the memory grow.
    const std::string long_text(100000, 'x');
    CHECK(runtime.scan_text((long_text + " y").c_str(), "%ms", &none) == 1 && none == long_text);
    free(none);
}

// The runtime's UTF-8 (libc_wchar.cpp), which the wide formats read, against Android's:
// made-up bytes in pieces, with the state of a character that has begun.
struct Characters {
    size_t (*next)(wchar_t*, const char*, size_t, mbstate_t*);
    size_t (*length)(const char*, size_t, mbstate_t*);
    size_t (*some)(wchar_t*, const char**, size_t, size_t, mbstate_t*);
    size_t (*all)(wchar_t*, const char**, size_t, mbstate_t*);
    size_t (*simple)(wchar_t*, const char*, size_t);
    int (*begun)(const mbstate_t*);
};
void test_characters(uint64_t cases) {
    Characters ours, theirs = {mbrtowc, mbrlen, mbsnrtowcs, mbsrtowcs, mbstowcs, mbsinit};
    find(ours.next, "mbrtowc"), find(ours.length, "mbrlen"), find(ours.some, "mbsnrtowcs"), find(ours.all, "mbsrtowcs");
    find(ours.simple, "mbstowcs"), find(ours.begun, "mbsinit");
    // Whole characters, what is too long, too high or a surrogate, and pieces of them.
    const char* const parts[] = {"a", "\xc2\x80", "\xdf\xbf", "\xe0\xa0\x80", "\xed\x9f\xbf", "\xee\x80\x80", "\xef\xbf\xbf", "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf",
                                 "\xc0\x80", "\xc1\xbf", "\xe0\x9f\xbf", "\xf0\x8f\xbf\xbf", "\xed\xa0\x80", "\xed\xbf\xbf", "\xf4\x90\x80\x80", "\xf7\xbf\xbf\xbf", "\xf8\x88\x80\x80\x80",
                                 "\x80", "\xc3", "\xe2\x82", "\xf0\x9f\x98", "\xff"};
    // One in four of all combinations of three bytes from 0x80 on, with one that fits a fourth.
    for (uint32_t bytes = 0x800000; bytes < 0x1000000; bytes += 1 + bytes % 7) {
        const char text[] = {static_cast<char>(bytes >> 16), static_cast<char>(bytes >> 8), static_cast<char>(bytes), '\x80', 0};
        wchar_t x = -1, y = -1;
        mbstate_t s = {}, t = {};
        if (ours.next(&x, text, 4, &s) == theirs.next(&y, text, 4, &t) && x == y && !memcmp(&s, &t, 4)) continue;
        if (++failures <= 20) say("FAILED character %06x: %x, Android %x\n", bytes, x, y);
    }
    for (uint64_t seed = 1; seed <= cases; ++seed) {
        Random random(seed * 31);
        std::string text;
        for (uint32_t n = random.next(6); n; --n) text += random.next(3) ? parts[random.next(9)] : random.of(parts);
        mbstate_t states[2] = {};
        const Characters* const both[2] = {&ours, &theirs};
        const uint32_t what = random.next(5), room = random.next(8);
        const bool measure = !random.next(4);
        struct {
            wchar_t out[4][8];
            size_t result[8];
            ptrdiff_t at;
            int error, begun;
        } got[2];
        for (int side = 0; side < 2; ++side) {
            const Characters& f = *both[side];
            auto& g = got[side];
            memset(&g, 0x55, sizeof g);
            Random again(seed);
            const char* p = text.c_str();
            size_t left = text.size() + again.next(2);
            errno = 0;
            // Now and then a character that began in an earlier call.
            size_t begin = again.next(3) ? 0 : std::min<size_t>(again.next(3), left);
            if (begin) {
                g.result[7] = f.next(nullptr, p, begin, &states[side]);
                if (g.result[7] != static_cast<size_t>(-2)) memset(&states[side], 0, sizeof states[side]);
                p += begin, left -= begin;
            }
            if (what < 2) {
                for (int i = 0; i < 7; ++i) {
                    const size_t piece = std::min<size_t>(left, again.next(5));
                    const size_t r = g.result[i] = what ? f.length(p, piece, &states[side]) : f.next(&g.out[0][i], p, piece, &states[side]);
                    const size_t used = r == static_cast<size_t>(-1) ? (piece ? 1 : 0) : r == static_cast<size_t>(-2) ? piece : r;
                    p += used, left -= used;
                }
            } else if (what == 2) {
                g.result[0] = f.some(measure ? nullptr : g.out[0], &p, again.next(16) ? std::min<size_t>(left, again.next(20)) : 0, room, &states[side]);
            } else if (what == 3) {
                g.result[0] = f.all(measure ? nullptr : g.out[0], &p, room, &states[side]);
            } else {
                g.result[0] = f.simple(measure ? nullptr : g.out[0], p, room);
            }
            g.at = p ? p - text.c_str() : -1;
            g.error = errno;
            g.begun = !f.begun(&states[side]);
        }
        if (!memcmp(&got[0], &got[1], sizeof got[0]) && !memcmp(&states[0], &states[1], 4)) continue;
        if (++failures <= 20)
            say("FAILED characters %llu, kind %u: \"%s\": %zd at %zd errno %d, Android %zd at %zd errno %d\n", static_cast<unsigned long long>(seed), what,
                shown(text).c_str(), got[0].result[0], got[0].at, got[0].error, got[1].result[0], got[1].at, got[1].error);
    }
}

// strtol and its family (libc_string.cpp) against Android's, on made-up numbers in every
// base: also without digits, too large, and in bases that there are none of.
template <class T, class Char>
void compare_parsers(const char* name, T (*android)(const Char*, Char**, int), uint64_t cases) {
    T (*runtimes)(const Char*, Char**, int);
    find(runtimes, name);
    const char* const starts[] = {"", "", "", " ", "\t\n\v\f\r ", "\x1f", "\xa0"};
    const char* const signs[] = {"", "", "-", "+", "--", "- "};
    const char* const prefixes[] = {"", "", "0", "0x", "0X", "0b", "0B", "0b0b", "0x0b", "0b0x"};
    const char* const numbers[] = {"9223372036854775807", "9223372036854775808", "9223372036854775809", "18446744073709551615", "18446744073709551616",
                                   "7fffffffffffffff", "8000000000000000", "ffffffffffffffff", "10000000000000000", "777777777777777777777",
                                   "1777777777777777777777", "2000000000000000000000"};
    const int bases[] = {0, 0, 0, 2, 2, 8, 10, 16, 16, 36};
    for (uint64_t seed = 1; seed <= cases; ++seed) {
        Random random(seed * 77);
        std::string text = std::string(random.of(starts)) + random.of(signs) + random.of(prefixes);
        const uint32_t kind = random.next(8);
        if (!kind) text += random.of(numbers);
        else if (kind == 1) text += std::string(random.next(3) ? 60 + random.next(8) : 600, '1');
        else
            for (uint32_t n = random.next(12), most = kind < 4 ? 2 : kind < 6 ? 10 : 36; n; --n) text += "0123456789abcdefghijklmnopqrstuvwxyz"[random.next(most)];
        const char* const ends[] = {"", " ", "2", "g", "/", ":", "@", "[", "`", "{", "\xb1"};
        text += random.of(ends);
        const int base = random.next(8) ? bases[random.next(10)] : static_cast<int>(random.next(41)) - 2;
        std::basic_string<Char> s;
        // Wide digits are none, whatever their last seven bits say.
        for (const char c : text) s += sizeof(Char) == 1 || !(c & 0x80) ? static_cast<Char>(c) : static_cast<Char>(0xff00 + (c & 0x7f));
        struct {
            T value;
            Char* end;
            int error;
        } got[2];
        for (int side = 0; side < 2; ++side) {
            errno = 0;
            got[side].value = (side ? android : runtimes)(s.c_str(), &got[side].end, base);
            got[side].error = errno;
        }
        if (got[0].value == got[1].value && got[0].end == got[1].end && got[0].error == got[1].error) continue;
        if (++failures <= 20)
            say("FAILED %s \"%s\" base %d: %lld at %zd errno %d, Android %lld at %zd errno %d\n", name, shown(text).c_str(), base,
                static_cast<long long>(got[0].value), got[0].end - s.c_str(), got[0].error, static_cast<long long>(got[1].value),
                got[1].end - s.c_str(), got[1].error);
    }
}
void test_parsers(uint64_t cases) {
    compare_parsers("strtol", strtol, cases), compare_parsers("strtoll", strtoll, cases), compare_parsers("strtoimax", strtoimax, cases);
    compare_parsers("strtoul", strtoul, cases), compare_parsers("strtoull", strtoull, cases), compare_parsers("strtoumax", strtoumax, cases);
    compare_parsers("wcstol", wcstol, cases), compare_parsers("wcstoll", wcstoll, cases);
    compare_parsers("wcstoul", wcstoul, cases), compare_parsers("wcstoull", wcstoull, cases);
    double (*to_double)(const wchar_t*, wchar_t**);
    find(to_double, "wcstod");
    errno = 0;
    CHECK(to_double(L"1e999", nullptr) == HUGE_VAL && errno == ERANGE);
}

// swprintf gives -1 for what is no character, for no room and for too little. What is
// expected here is what Android 16 gives.
void test_wide_printing() {
    int (*print)(wchar_t*, size_t, const wchar_t*, ...);
    find(print, "swprintf");
    wchar_t out[8];
    const wchar_t pair[] = {0xd83d, 0xde00, 0}, too_high[] = {0x110000, 0}, last[] = {0xd7ff, 0xe000, 0x10ffff, 0};
    const auto fails = [&](int error, size_t size, const wchar_t* format, auto value) {
        errno = 0;
        return print(out, size, format, value) == -1 && errno == error;
    };
    CHECK(fails(EILSEQ, 8, L"%ls", pair));
    CHECK(fails(EILSEQ, 8, L"%ls", too_high));
    CHECK(fails(EILSEQ, 8, L"%lc", 0xdfff));
    CHECK(fails(EILSEQ, 8, pair, 0));
    CHECK(fails(EILSEQ, 8, too_high, 0));
    CHECK(fails(EINVAL, 0, L"%d", 1));
    CHECK(fails(EOVERFLOW, 1, L"%d", 1));
    CHECK(fails(EOVERFLOW, 3, L"%d", 123));
    CHECK(print(out, 4, L"%d", 123) == 3 && !wcscmp(out, L"123"));
    CHECK(print(out, 1, L"%s", "") == 0 && !out[0]);
    CHECK(print(out, 8, L"%ls%d", last, 5) == 4 && !wcsncmp(out, last, 3) && !wcscmp(out + 3, L"5"));
    CHECK(print(out, 8, L"%lc\u00e9%s", 0x1f600, "\xc3\xa4") == 3 && !wcscmp(out, L"\U0001f600\u00e9\u00e4"));
    // A format of any length.
    const std::wstring text(10000, L'x');
    std::wstring copy(10001, L'?');
    CHECK(print(copy.data(), copy.size(), text.c_str()) == 10000 && copy.compare(0, 10000, text) == 0);
}

// Numbers over many lines and many on one line.
void test_numbers() {
    for (const int per_line : {1, 8, 1000, 16000}) {
        std::string text;
        for (int i = 0; i < 16000; ++i) text += std::to_string(i * 37) + (i % per_line == per_line - 1 ? '\n' : ' ');
        write_file(text);
        FILE* f = runtime.open(kPath, "r");
        int value = -1, read = 0;
        while (runtime.scan(f, "%d", &value) == 1 && value == read * 37) ++read;
        CHECK(read == 16000 && runtime.ended(f) && runtime.scan(f, "%d", &value) == -1);
        runtime.close(f);
    }
    unlink(kPath);
}

// A number is there as soon as the character after it is: whoever writes a
// line to a program that asks for one number must not have to write another.
void test_pipe() {
    int ends[2];
    CHECK(pipe(ends) == 0);
    FILE* f = runtime.open_fd(ends[0], "r");
    int value = 0;
    char word[8] = {};
    CHECK(write(ends[1], "12\n-7 abc,", 10) == 10);
    CHECK(runtime.scan(f, "%d", &value) == 1 && value == 12);
    CHECK(runtime.scan(f, "%d%7[^,]", &value, word) == 2 && value == -7 && !strcmp(word, " abc"));
    CHECK(runtime.scan(f, "%c", word) == 1 && word[0] == ',');
    close(ends[1]);
    CHECK(runtime.scan(f, "%d", &value) == -1 && runtime.ended(f) && !runtime.failed(f));
    runtime.close(f);
}

// Threads that share a stream: each number is read once and whole.
FILE* shared;
std::atomic<long> numbers, sum;
void test_threads() {
    std::string text;
    for (int i = 1; i <= 20000; ++i) text += std::to_string(i) + (i % 7 ? ' ' : '\n');
    write_file(text);
    shared = runtime.open(kPath, "r");
    pthread_t threads[4];
    for (pthread_t& t : threads)
        pthread_create(&t, nullptr, [](void*) -> void* {
            for (int value; runtime.scan(shared, "%d", &value) == 1; ++numbers) sum += value;
            return nullptr;
        }, nullptr);
    for (pthread_t& t : threads) pthread_join(t, nullptr);
    CHECK(numbers == 20000 && sum == 20000L * 20001 / 2);
    runtime.close(shared);
    unlink(kPath);
}

// The others of the family lead to the same code.
int with_list(int (*f)(FILE*, const char*, va_list), FILE* file, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int r = f(file, format, args);
    va_end(args);
    return r;
}
void test_family() {
    int (*scan_list)(FILE*, const char*, va_list);
    int (*scan_wide)(FILE*, const wchar_t*, ...);
    int (*scan_input)(const char*, ...);
    int (*scan_wide_text)(const wchar_t*, const wchar_t*, ...);
    find(scan_list, "vfscanf"), find(scan_wide, "fwscanf"), find(scan_input, "scanf"), find(scan_wide_text, "swscanf");
    write_file("1\n2 3\n4\n5");
    FILE* f = runtime.open(kPath, "r");
    int x = 0, y = 0;
    CHECK(with_list(scan_list, f, "%d%d", &x, &y) == 2 && x == 1 && y == 2);
    CHECK(scan_wide(f, L"%d %d", &x, &y) == 2 && x == 3 && y == 4);
    runtime.close(f);
    CHECK(scan_wide_text(L"6\n7", L"%d%d", &x, &y) == 2 && x == 6 && y == 7);
    wchar_t word[8] = {}, *allocated = nullptr;
    CHECK(scan_wide_text(L"h\u00e9 \u20ac,7", L"%ls %ml[^,],%d", word, &allocated, &x) == 3 && !wcscmp(word, L"h\u00e9") && x == 7);
    CHECK(allocated && !wcscmp(allocated, L"\u20ac"));
    free(allocated);
    const int file = open(kPath, O_RDONLY);
    dup2(file, 0);
    close(file);
    CHECK(scan_input("%d%d", &x, &y) == 2 && x == 1 && y == 2);
    CHECK(scan_input("%d%d%d%d", &x, &y, &x, &y) == 3 && y == 4 && x == 5);
    unlink(kPath);

    f = runtime.open("/dev/null", "w");
    CHECK(runtime.scan(f, "%d", &x) == -1 && runtime.failed(f));
    runtime.close(f);
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_scanf_test(int argc, char** argv, char**) {
    runtime = find_runtime();
    const uint64_t cases = argc > 1 ? strtoull(argv[argc - 1], nullptr, 10) : 0;
    test_texts(cases ? cases : 100000);
    test_streams(cases ? cases / 4 : 4000);
    test_allocated_characters();
    test_characters(cases ? cases : 100000);
    test_parsers(cases ? cases : 25000);
    test_wide_printing();
    test_numbers();
    test_pipe();
    test_threads();
    test_family();
    say("scanf test: %d failure%s\n", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
