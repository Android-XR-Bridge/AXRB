// string.h, strings.h, ctype.h, stdlib.h conversions and utilities.
// memcpy/strlen and the other hot routines also have guest versions in the
// libc companion (guest/libc/), which handles short inputs without leaving
// translated code and calls these for long ones.

#include "libc.h"

#include "../log.h"

#include <bit>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

// --- memory and strings ------------------------------------------------------

void* memcpy_(void* d, const void* s, size_t n) { return std::memcpy(d, s, n); }
void* memmove_(void* d, const void* s, size_t n) { return std::memmove(d, s, n); }
void* memset_(void* d, int c, size_t n) { return std::memset(d, c, n); }
int memcmp_(const void* a, const void* b, size_t n) { return std::memcmp(a, b, n); }
void* memchr_(const void* s, int c, size_t n) { return const_cast<void*>(std::memchr(s, c, n)); }
void* memrchr_(const void* s, int c, size_t n) {
    const auto* p = static_cast<const unsigned char*>(s);
    for (size_t i = n; i-- > 0;)
        if (p[i] == static_cast<unsigned char>(c)) return const_cast<unsigned char*>(p + i);
    return nullptr;
}
void* memmem_(const void* h, size_t hn, const void* n, size_t nn) {
    if (!nn) return const_cast<void*>(h);
    if (nn > hn) return nullptr;
    const auto* hp = static_cast<const unsigned char*>(h);
    for (size_t i = 0; i + nn <= hn; ++i)
        if (hp[i] == *static_cast<const unsigned char*>(n) && std::memcmp(hp + i, n, nn) == 0)
            return const_cast<unsigned char*>(hp + i);
    return nullptr;
}
void* mempcpy_(void* d, const void* s, size_t n) { return static_cast<char*>(std::memcpy(d, s, n)) + n; }
void* memccpy_(void* d, const void* s, int c, size_t n) {
    auto* dp = static_cast<unsigned char*>(d);
    const auto* sp = static_cast<const unsigned char*>(s);
    for (size_t i = 0; i < n; ++i) {
        dp[i] = sp[i];
        if (sp[i] == static_cast<unsigned char>(c)) return dp + i + 1;
    }
    return nullptr;
}
void* memcpy_chk_(void* d, const void* s, size_t n, size_t) { return std::memcpy(d, s, n); }
void* memmove_chk_(void* d, const void* s, size_t n, size_t) { return std::memmove(d, s, n); }
void* memset_chk_(void* d, int c, size_t n, size_t) { return std::memset(d, c, n); }
void* memchr_chk_(const void* s, int c, size_t n, size_t) { return const_cast<void*>(std::memchr(s, c, n)); }
void bzero_(void* d, size_t n) { std::memset(d, 0, n); }
void explicit_bzero_(void* d, size_t n) { std::memset(d, 0, n); }

size_t strlen_(const char* s) { return std::strlen(s); }
size_t strlen_chk_(const char* s, size_t) { return std::strlen(s); }
size_t strnlen_(const char* s, size_t n) { return strnlen(s, n); }
int strcmp_(const char* a, const char* b) { return std::strcmp(a, b); }
int strncmp_(const char* a, const char* b, size_t n) { return std::strncmp(a, b, n); }
int strcoll_(const char* a, const char* b) { return std::strcmp(a, b); }
int strcoll_l_(const char* a, const char* b, u64) { return std::strcmp(a, b); }
size_t strxfrm_(char* d, const char* s, size_t n) {
    const size_t len = std::strlen(s);
    if (n) {
        const size_t copy = std::min(len, n - 1);
        std::memcpy(d, s, copy);
        d[copy] = 0;
    }
    return len;
}
size_t strxfrm_l_(char* d, const char* s, size_t n, u64) { return strxfrm_(d, s, n); }
int strcasecmp_(const char* a, const char* b) { return compare_no_case(a, b); }
int strncasecmp_(const char* a, const char* b, size_t n) { return compare_no_case(a, b, n); }
int strcasecmp_l_(const char* a, const char* b, u64) { return compare_no_case(a, b); }
int strncasecmp_l_(const char* a, const char* b, size_t n, u64) { return compare_no_case(a, b, n); }
char* strcpy_(char* d, const char* s) { return std::strcpy(d, s); }
char* strcpy_chk_(char* d, const char* s, size_t) { return std::strcpy(d, s); }
char* strncpy_(char* d, const char* s, size_t n) { return std::strncpy(d, s, n); }
char* strncpy_chk_(char* d, const char* s, size_t n, size_t) { return std::strncpy(d, s, n); }
char* strncpy_chk2_(char* d, const char* s, size_t n, size_t, size_t) { return std::strncpy(d, s, n); }
char* stpcpy_(char* d, const char* s) {
    const size_t n = std::strlen(s);
    std::memcpy(d, s, n + 1);
    return d + n;
}
char* stpncpy_(char* d, const char* s, size_t n) {
    const size_t len = strnlen(s, n);
    std::memcpy(d, s, len);
    std::memset(d + len, 0, n - len);
    return d + len;
}
char* strcat_(char* d, const char* s) { return std::strcat(d, s); }
char* strcat_chk_(char* d, const char* s, size_t) { return std::strcat(d, s); }
char* strncat_(char* d, const char* s, size_t n) { return std::strncat(d, s, n); }
char* strncat_chk_(char* d, const char* s, size_t n, size_t) { return std::strncat(d, s, n); }
size_t strlcpy_(char* d, const char* s, size_t n) {
    const size_t len = std::strlen(s);
    if (n) {
        const size_t copy = std::min(len, n - 1);
        std::memcpy(d, s, copy);
        d[copy] = 0;
    }
    return len;
}
size_t strlcat_(char* d, const char* s, size_t n) {
    const size_t dl = strnlen(d, n);
    if (dl == n) return n + std::strlen(s);
    return dl + strlcpy_(d + dl, s, n - dl);
}
char* strchr_(const char* s, int c) { return const_cast<char*>(std::strchr(s, c)); }
char* strchr_chk_(const char* s, int c, size_t) { return const_cast<char*>(std::strchr(s, c)); }
char* strchrnul_(const char* s, int c) {
    while (*s && *s != static_cast<char>(c)) ++s;
    return const_cast<char*>(s);
}
char* strrchr_(const char* s, int c) { return const_cast<char*>(std::strrchr(s, c)); }
char* strrchr_chk_(const char* s, int c, size_t) { return const_cast<char*>(std::strrchr(s, c)); }
char* strstr_(const char* h, const char* n) { return const_cast<char*>(std::strstr(h, n)); }
char* strcasestr_(const char* h, const char* n) {
    const size_t len = std::strlen(n);
    for (; *h; ++h)
        if (compare_no_case(h, n, len) == 0) return const_cast<char*>(h);
    return len ? nullptr : const_cast<char*>(h);
}
char* strpbrk_(const char* s, const char* a) { return const_cast<char*>(std::strpbrk(s, a)); }
size_t strspn_(const char* s, const char* a) { return std::strspn(s, a); }
size_t strcspn_(const char* s, const char* a) { return std::strcspn(s, a); }
char* strtok_r_(char* s, const char* delim, char** save) {
    if (!s) s = *save;
    if (!s) return nullptr;
    s += std::strspn(s, delim);
    if (!*s) {
        *save = s;
        return nullptr;
    }
    char* end = s + std::strcspn(s, delim);
    if (*end) {
        *end = 0;
        *save = end + 1;
    } else {
        *save = end;
    }
    return s;
}
char* strtok_(char* s, const char* delim) {
    thread_local char* save = nullptr;
    return strtok_r_(s, delim, &save);
}
char* strsep_(char** sp, const char* delim) {
    char* s = *sp;
    if (!s) return nullptr;
    char* end = s + std::strcspn(s, delim);
    if (*end) {
        *end = 0;
        *sp = end + 1;
    } else {
        *sp = nullptr;
    }
    return s;
}
char* strdup_(const char* s) { return gstrdup(s); }
char* strndup_(const char* s, size_t n) {
    const size_t len = strnlen(s, n);
    char* copy = static_cast<char*>(gmalloc(len + 1));
    if (!copy) return nullptr;
    std::memcpy(copy, s, len);
    copy[len] = 0;
    return copy;
}
char* index_(const char* s, int c) { return strchr_(s, c); }
char* rindex_(const char* s, int c) { return strrchr_(s, c); }
int ffs_(int v) { return v ? std::countr_zero(static_cast<uint32_t>(v)) + 1 : 0; }
int ffsl_(int64_t v) { return v ? std::countr_zero(static_cast<uint64_t>(v)) + 1 : 0; }

// --- errors --------------------------------------------------------------------

const char* const kErrors[] = {
    "Success", "Operation not permitted", "No such file or directory", "No such process", "Interrupted system call",
    "I/O error", "No such device or address", "Argument list too long", "Exec format error", "Bad file descriptor",
    "No child processes", "Try again", "Out of memory", "Permission denied", "Bad address", "Block device required",
    "Device or resource busy", "File exists", "Cross-device link", "No such device", "Not a directory", "Is a directory",
    "Invalid argument", "File table overflow", "Too many open files", "Not a typewriter", "Text file busy",
    "File too large", "No space left on device", "Illegal seek", "Read-only file system", "Too many links",
    "Broken pipe", "Math argument out of domain of func", "Math result not representable",
    "Resource deadlock would occur", "File name too long", "No record locks available", "Function not implemented",
    "Directory not empty", "Too many symbolic links encountered"};

}  // namespace

std::string error_string(int e) {
    if (e >= 0 && e < static_cast<int>(std::size(kErrors))) return kErrors[e];
    switch (e) {
        case ETIMEDOUT_: return "Connection timed out";
        case ECONNREFUSED_: return "Connection refused";
        case ECONNRESET_: return "Connection reset by peer";
        case EADDRINUSE_: return "Address already in use";
        case EINPROGRESS_: return "Operation now in progress";
        case ENOTSOCK_: return "Socket operation on non-socket";
        case EAFNOSUPPORT_: return "Address family not supported by protocol";
        case ENOTCONN_: return "Transport endpoint is not connected";
        case EOVERFLOW_: return "Value too large for defined data type";
        case EILSEQ_: return "Illegal byte sequence";
        case ENODATA_: return "No data available";
        case EOPNOTSUPP_: return "Operation not supported on transport endpoint";
        default: return "Unknown error " + std::to_string(e);
    }
}

namespace {

char* strerror_(int e) {
    thread_local char* buffer = nullptr;
    if (!buffer) buffer = static_cast<char*>(gmalloc(128));
    const std::string text = error_string(e);
    std::snprintf(buffer, 128, "%s", text.c_str());
    return buffer;
}
int strerror_r_(int e, char* buf, size_t n) {
    const std::string text = error_string(e);
    if (!n) return ERANGE_;
    std::snprintf(buf, n, "%s", text.c_str());
    return text.size() >= n ? ERANGE_ : 0;
}
char* gnu_strerror_r_(int e, char* buf, size_t n) {
    strerror_r_(e, buf, n);
    return buf;
}
char* strsignal_(int sig) {
    thread_local char* buffer = nullptr;
    if (!buffer) buffer = static_cast<char*>(gmalloc(64));
    static const char* const names[] = {"Unknown signal 0", "Hangup", "Interrupt", "Quit", "Illegal instruction",
                                        "Trace/breakpoint trap", "Aborted", "Bus error", "Floating point exception",
                                        "Killed", "User signal 1", "Segmentation fault", "User signal 2", "Broken pipe",
                                        "Alarm clock", "Terminated"};
    if (sig >= 0 && sig < static_cast<int>(std::size(names))) std::snprintf(buffer, 64, "%s", names[sig]);
    else std::snprintf(buffer, 64, "Signal %d", sig);
    return buffer;
}

// --- conversions -----------------------------------------------------------

// Text of char or of Android's wchar_t; both have the same rules (bionic's strtol.cpp).
template <class Char>
uint64_t parse_unsigned(const Char* s, Char** end, int base, uint64_t limit, bool& negative, bool& overflow) {
    const Char* p = s;
    while (*p == ' ' || (*p >= '\t' && *p <= '\r')) ++p;
    negative = false;
    overflow = false;
    if (*p == '+' || *p == '-') negative = *p++ == '-';
    const auto hex_digit = [](Char c) { return c < 0x80 && std::isxdigit(static_cast<unsigned char>(c)); };
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && hex_digit(p[2])) {
        p += 2;
        base = 16;
    } else if ((base == 0 || base == 2) && p[0] == '0' && (p[1] == 'b' || p[1] == 'B') && p[2] >= '0' && p[2] <= '9') {
        p += 2;
        base = 2;
    } else if (base == 0) {
        base = p[0] == '0' ? 8 : 10;
    }
    if (base < 2 || base > 36) {
        if (end) *end = const_cast<Char*>(s);
        set_errno(EINVAL_);
        return 0;
    }
    uint64_t value = 0;
    const Char* digits = p;
    for (;; ++p) {
        int d;
        const Char c = *p;
        if (c >= '0' && c <= '9') d = static_cast<int>(c - '0');
        else if (c >= 'a' && c <= 'z') d = static_cast<int>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'Z') d = static_cast<int>(c - 'A' + 10);
        else break;
        if (d >= base) break;
        if (value > (limit - static_cast<uint64_t>(d)) / static_cast<uint64_t>(base)) overflow = true;
        else value = value * static_cast<uint64_t>(base) + static_cast<uint64_t>(d);
    }
    if (end) *end = const_cast<Char*>(p == digits ? s : p);
    return value;
}

template <class Char>
int64_t parse_signed(const Char* s, Char** end, int base) {
    constexpr int64_t lo = INT64_MIN, hi = INT64_MAX;
    bool negative, overflow;
    const uint64_t limit = static_cast<uint64_t>(hi) + 1;  // magnitude of lo
    uint64_t value = parse_unsigned(s, end, base, limit, negative, overflow);
    if (!negative && value > static_cast<uint64_t>(hi)) overflow = true;
    if (overflow) {
        set_errno(ERANGE_);
        return negative ? lo : hi;
    }
    return negative ? static_cast<int64_t>(0 - value) : static_cast<int64_t>(value);
}

template <class Char>
uint64_t parse_unsigned(const Char* s, Char** end, int base) {
    bool negative, overflow;
    uint64_t value = parse_unsigned(s, end, base, UINT64_MAX, negative, overflow);
    if (overflow) {
        set_errno(ERANGE_);
        return UINT64_MAX;
    }
    return negative ? 0 - value : value;
}

int64_t strtol_(const char* s, char** end, int base) { return parse_signed(s, end, base); }
int64_t strtol_l_(const char* s, char** end, int base, u64) { return strtol_(s, end, base); }
uint64_t strtoul_(const char* s, char** end, int base) { return parse_unsigned(s, end, base); }
uint64_t strtoul_l_(const char* s, char** end, int base, u64) { return strtoul_(s, end, base); }
int64_t strtoimax_(const char* s, char** end, int base) { return strtol_(s, end, base); }
uint64_t strtoumax_(const char* s, char** end, int base) { return strtoul_(s, end, base); }
int atoi_(const char* s) { return static_cast<int>(strtol_(s, nullptr, 10)); }
int64_t atol_(const char* s) { return strtol_(s, nullptr, 10); }

// Host strtod in the "C" locale handles decimal, hex floats, inf and nan.
double strtod_(const char* s, char** end) {
    errno = 0;
    double value = std::strtod(s, end);
    if (errno == ERANGE) set_errno(ERANGE_);
    return value;
}
double strtod_l_(const char* s, char** end, u64) { return strtod_(s, end); }
float strtof_(const char* s, char** end) {
    errno = 0;
    float value = std::strtof(s, end);
    if (errno == ERANGE) set_errno(ERANGE_);
    return value;
}
float strtof_l_(const char* s, char** end, u64) { return strtof_(s, end); }
Quad strtold_(const char* s, char** end) { return double_to_quad(strtod_(s, end)); }
Quad strtold_l_(const char* s, char** end, u64) { return strtold_(s, end); }
double atof_(const char* s) { return std::strtod(s, nullptr); }

int abs_(int v) { return v < 0 ? -v : v; }
int64_t labs_(int64_t v) { return v < 0 ? -v : v; }
struct DivResult {
    int quot, rem;
};
struct LDivResult {
    int64_t quot, rem;
};
DivResult div_(int a, int b) { return {a / b, a % b}; }
LDivResult ldiv_(int64_t a, int64_t b) { return {a / b, a % b}; }

// --- qsort/bsearch (host fallback; the companion's guest versions are used) --

struct SortContext {
    HostCall* call;
    uint64_t compare;
};

void insertion_sort(SortContext& c, uint8_t* base, size_t count, size_t size, uint8_t* scratch) {
    for (size_t i = 1; i < count; ++i) {
        std::memcpy(scratch, base + i * size, size);
        size_t j = i;
        while (j > 0 && static_cast<int>(call_guest(c.call->thread(), c.compare,
                                                    {reinterpret_cast<u64>(base + (j - 1) * size), reinterpret_cast<u64>(scratch)})) > 0) {
            std::memcpy(base + j * size, base + (j - 1) * size, size);
            --j;
        }
        std::memcpy(base + j * size, scratch, size);
    }
}

void qsort_(CallArg call, void* base, size_t count, size_t size, uint64_t compare) {
    if (count < 2 || !size) return;
    SortContext c{call.call, compare};
    std::vector<uint8_t> scratch(size);
    insertion_sort(c, static_cast<uint8_t*>(base), count, size, scratch.data());
}

void* bsearch_(CallArg call, const void* key, const void* base, size_t count, size_t size, uint64_t compare) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const auto* item = static_cast<const uint8_t*>(base) + mid * size;
        const int r = static_cast<int>(call_guest(call->thread(), compare, {reinterpret_cast<u64>(key), reinterpret_cast<u64>(item)}));
        if (r == 0) return const_cast<uint8_t*>(item);
        if (r < 0) hi = mid;
        else lo = mid + 1;
    }
    return nullptr;
}

// --- ctype -----------------------------------------------------------------

// OpenBSD/bionic table flags.
constexpr uint8_t U = 0x01, L = 0x02, N = 0x04, S = 0x08, P = 0x10, C = 0x20, X = 0x40, B = 0x80;

uint8_t ctype_bits(int c) {
    if (c < 0 || c > 127) return 0;
    uint8_t v = 0;
    if (c >= 'A' && c <= 'Z') v |= U;
    if (c >= 'a' && c <= 'z') v |= L;
    if (c >= '0' && c <= '9') v |= N;
    if (c == ' ' || (c >= '\t' && c <= '\r')) v |= S;
    if (c > ' ' && c < 127 && !(v & (U | L | N))) v |= P;
    if (c < ' ' || c == 127) v |= C;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) v |= X;
    if (c == ' ' || c == '\t') v |= B;
    return v;
}

int isalnum_(int c) { return (ctype_bits(c) & (U | L | N)) != 0; }
int isalpha_(int c) { return (ctype_bits(c) & (U | L)) != 0; }
int isblank_(int c) { return c == ' ' || c == '\t'; }
int iscntrl_(int c) { return (ctype_bits(c) & C) != 0; }
int isdigit_(int c) { return c >= '0' && c <= '9'; }
int isgraph_(int c) { return c > ' ' && c < 127; }
int islower_(int c) { return c >= 'a' && c <= 'z'; }
int isprint_(int c) { return c >= ' ' && c < 127; }
int ispunct_(int c) { return (ctype_bits(c) & P) != 0; }
int isspace_(int c) { return (ctype_bits(c) & S) != 0; }
int isupper_(int c) { return c >= 'A' && c <= 'Z'; }
int isxdigit_(int c) { return (ctype_bits(c) & X) != 0; }
int isascii_(int c) { return c >= 0 && c < 128; }
int toascii_(int c) { return c & 0x7f; }
int tolower_(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int toupper_(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
int isalnum_l_(int c, u64) { return isalnum_(c); }
int isalpha_l_(int c, u64) { return isalpha_(c); }
int isblank_l_(int c, u64) { return isblank_(c); }
int iscntrl_l_(int c, u64) { return iscntrl_(c); }
int isdigit_l_(int c, u64) { return isdigit_(c); }
int isgraph_l_(int c, u64) { return isgraph_(c); }
int islower_l_(int c, u64) { return islower_(c); }
int isprint_l_(int c, u64) { return isprint_(c); }
int ispunct_l_(int c, u64) { return ispunct_(c); }
int isspace_l_(int c, u64) { return isspace_(c); }
int isupper_l_(int c, u64) { return isupper_(c); }
int isxdigit_l_(int c, u64) { return isxdigit_(c); }
int tolower_l_(int c, u64) { return tolower_(c); }
int toupper_l_(int c, u64) { return toupper_(c); }

// --- paths -----------------------------------------------------------------

char* basename_(const char* path) {
    thread_local char* buffer = nullptr;
    if (!buffer) buffer = static_cast<char*>(gmalloc(4096));
    if (!path || !*path) {
        std::strcpy(buffer, ".");
        return buffer;
    }
    std::string p = path;
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const size_t slash = p.rfind('/');
    std::string base = slash == std::string::npos ? p : (p == "/" ? "/" : p.substr(slash + 1));
    std::snprintf(buffer, 4096, "%s", base.c_str());
    return buffer;
}
char* dirname_(const char* path) {
    thread_local char* buffer = nullptr;
    if (!buffer) buffer = static_cast<char*>(gmalloc(4096));
    std::string p = path ? path : "";
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const size_t slash = p.rfind('/');
    std::string dir;
    if (slash == std::string::npos) dir = ".";
    else if (slash == 0) dir = "/";
    else {
        dir = p.substr(0, slash);
        while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    }
    std::snprintf(buffer, 4096, "%s", dir.c_str());
    return buffer;
}

bool match(const char* pattern, const char* s, int flags) {
    constexpr int FNM_NOESCAPE = 2, FNM_PATHNAME = 1, FNM_PERIOD = 4, FNM_CASEFOLD = 16;
    const bool fold = flags & FNM_CASEFOLD;
    auto eq = [&](char a, char b) { return fold ? std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)) : a == b; };
    (void)FNM_PERIOD;
    for (; *pattern; ++pattern, ++s) {
        switch (*pattern) {
            case '?':
                if (!*s || ((flags & FNM_PATHNAME) && *s == '/')) return false;
                break;
            case '*': {
                while (pattern[1] == '*') ++pattern;
                if (!pattern[1]) return !(flags & FNM_PATHNAME) || !std::strchr(s, '/');
                for (; *s; ++s) {
                    if (match(pattern + 1, s, flags)) return true;
                    if ((flags & FNM_PATHNAME) && *s == '/') return false;
                }
                return match(pattern + 1, s, flags);
            }
            case '[': {
                if (!*s) return false;
                const char* p = pattern + 1;
                bool negate = *p == '!' || *p == '^';
                if (negate) ++p;
                bool found = false;
                for (bool first = true; *p && (first || *p != ']'); first = false, ++p) {
                    if (p[1] == '-' && p[2] && p[2] != ']') {
                        if (*s >= p[0] && *s <= p[2]) found = true;
                        p += 2;
                    } else if (eq(*p, *s)) {
                        found = true;
                    }
                }
                if (!*p || found == negate) return false;
                pattern = p;
                break;
            }
            case '\\':
                if (!(flags & FNM_NOESCAPE) && pattern[1]) ++pattern;
                [[fallthrough]];
            default:
                if (!eq(*pattern, *s)) return false;
        }
    }
    return !*s;
}
int fnmatch_(const char* pattern, const char* s, int flags) { return match(pattern, s, flags) ? 0 : 1; }

// --- random ------------------------------------------------------------------

uint64_t g_rand48 = 0x1234abcd330eull;
uint64_t g_rand_state = 1;
int rand_() {
    g_rand_state = g_rand_state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<int>((g_rand_state >> 33) & 0x7fffffff);
}
void srand_(unsigned seed) { g_rand_state = seed; }
int64_t random_() { return rand_(); }
void srandom_(unsigned seed) { g_rand_state = seed; }
int rand_r_(unsigned* seed) {
    *seed = *seed * 1103515245u + 12345u;
    return static_cast<int>((*seed >> 1) & 0x7fffffff);
}
uint64_t next48(uint16_t* x) {
    uint64_t state = x ? (static_cast<uint64_t>(x[0]) | static_cast<uint64_t>(x[1]) << 16 | static_cast<uint64_t>(x[2]) << 32) : g_rand48;
    state = (state * 0x5deece66dull + 0xb) & 0xffffffffffffull;
    if (x) {
        x[0] = static_cast<uint16_t>(state);
        x[1] = static_cast<uint16_t>(state >> 16);
        x[2] = static_cast<uint16_t>(state >> 32);
    } else {
        g_rand48 = state;
    }
    return state;
}
int64_t lrand48_() { return static_cast<int64_t>(next48(nullptr) >> 17); }
int64_t mrand48_() { return static_cast<int32_t>(next48(nullptr) >> 16); }
int64_t jrand48_(uint16_t* x) { return static_cast<int32_t>(next48(x) >> 16); }
int64_t nrand48_(uint16_t* x) { return static_cast<int64_t>(next48(x) >> 17); }
double drand48_() { return static_cast<double>(next48(nullptr)) / 281474976710656.0; }
double erand48_(uint16_t* x) { return static_cast<double>(next48(x)) / 281474976710656.0; }
void srand48_(int64_t seed) { g_rand48 = (static_cast<uint64_t>(seed) << 16 | 0x330e) & 0xffffffffffffull; }
uint32_t arc4random_() {
    uint32_t v;
    os::random_bytes(&v, 4);
    return v;
}
void arc4random_buf_(void* buf, size_t n) {
    os::random_bytes(buf, n);
}
uint32_t arc4random_uniform_(uint32_t bound) {
    if (bound < 2) return 0;
    const uint32_t min = (0u - bound) % bound;
    for (;;) {
        const uint32_t r = arc4random_();
        if (r >= min) return r % bound;
    }
}

}  // namespace

int64_t wcstol_(const uint32_t* s, uint32_t** end, int base) { return parse_signed(s, end, base); }
uint64_t wcstoul_(const uint32_t* s, uint32_t** end, int base) { return parse_unsigned(s, end, base); }

void register_libc_string(HostLibrary& lib) {
    lib.fn<&memcpy_>("memcpy");
    lib.fn<&memmove_>("memmove");
    lib.fn<&memset_>("memset");
    lib.fn<&memcmp_>("memcmp");
    lib.fn<&memcmp_>("bcmp");
    lib.fn<&memchr_>("memchr");
    lib.fn<&memrchr_>("memrchr");
    lib.fn<&memmem_>("memmem");
    lib.fn<&mempcpy_>("mempcpy");
    lib.fn<&memccpy_>("memccpy");
    lib.fn<&memcpy_chk_>("__memcpy_chk");
    lib.fn<&memmove_chk_>("__memmove_chk");
    lib.fn<&memset_chk_>("__memset_chk");
    lib.fn<&memchr_chk_>("__memchr_chk");
    lib.fn<&memchr_chk_>("__memrchr_chk");
    lib.fn<&bzero_>("bzero");
    lib.fn<&explicit_bzero_>("explicit_bzero");
    lib.fn<&strlen_>("strlen");
    lib.fn<&strlen_chk_>("__strlen_chk");
    lib.fn<&strnlen_>("strnlen");
    lib.fn<&strcmp_>("strcmp");
    lib.fn<&strncmp_>("strncmp");
    lib.fn<&strcoll_>("strcoll");
    lib.fn<&strcoll_l_>("strcoll_l");
    lib.fn<&strxfrm_>("strxfrm");
    lib.fn<&strxfrm_l_>("strxfrm_l");
    lib.fn<&strcasecmp_>("strcasecmp");
    lib.fn<&strncasecmp_>("strncasecmp");
    lib.fn<&strcasecmp_l_>("strcasecmp_l");
    lib.fn<&strncasecmp_l_>("strncasecmp_l");
    lib.fn<&strcpy_>("strcpy");
    lib.fn<&strcpy_chk_>("__strcpy_chk");
    lib.fn<&strncpy_>("strncpy");
    lib.fn<&strncpy_chk_>("__strncpy_chk");
    lib.fn<&strncpy_chk2_>("__strncpy_chk2");
    lib.fn<&stpcpy_>("stpcpy");
    lib.fn<&stpncpy_>("stpncpy");
    lib.fn<&strcat_>("strcat");
    lib.fn<&strcat_chk_>("__strcat_chk");
    lib.fn<&strncat_>("strncat");
    lib.fn<&strncat_chk_>("__strncat_chk");
    lib.fn<&strlcpy_>("strlcpy");
    lib.fn<&strlcat_>("strlcat");
    lib.fn<&strchr_>("strchr");
    lib.fn<&strchr_chk_>("__strchr_chk");
    lib.fn<&strchrnul_>("strchrnul");
    lib.fn<&strrchr_>("strrchr");
    lib.fn<&strrchr_chk_>("__strrchr_chk");
    lib.fn<&strstr_>("strstr");
    lib.fn<&strcasestr_>("strcasestr");
    lib.fn<&strpbrk_>("strpbrk");
    lib.fn<&strspn_>("strspn");
    lib.fn<&strcspn_>("strcspn");
    lib.fn<&strtok_>("strtok");
    lib.fn<&strtok_r_>("strtok_r");
    lib.fn<&strsep_>("strsep");
    lib.fn<&strdup_>("strdup");
    lib.fn<&strndup_>("strndup");
    lib.fn<&index_>("index");
    lib.fn<&rindex_>("rindex");
    lib.fn<&ffs_>("ffs");
    lib.fn<&ffsl_>("ffsl");
    lib.fn<&ffsl_>("ffsll");
    lib.fn<&strerror_>("strerror");
    lib.fn<&strerror_r_>("strerror_r");
    lib.fn<&strerror_r_>("__xpg_strerror_r");
    lib.fn<&gnu_strerror_r_>("__gnu_strerror_r");
    lib.fn<&strsignal_>("strsignal");
    lib.fn<&strtol_>("strtol");
    lib.fn<&strtol_>("strtoll");
    lib.fn<&strtol_l_>("strtol_l");
    lib.fn<&strtol_l_>("strtoll_l");
    lib.fn<&strtoul_>("strtoul");
    lib.fn<&strtoul_>("strtoull");
    lib.fn<&strtoul_l_>("strtoul_l");
    lib.fn<&strtoul_l_>("strtoull_l");
    lib.fn<&strtoimax_>("strtoimax");
    lib.fn<&strtoumax_>("strtoumax");
    lib.fn<&strtoul_>("strtouq");
    lib.fn<&strtol_>("strtoq");
    lib.fn<&atoi_>("atoi");
    lib.fn<&atol_>("atol");
    lib.fn<&atol_>("atoll");
    lib.fn<&strtod_>("strtod");
    lib.fn<&strtod_l_>("strtod_l");
    lib.fn<&strtof_>("strtof");
    lib.fn<&strtof_l_>("strtof_l");
    lib.fn<&strtold_>("strtold");
    lib.fn<&strtold_l_>("strtold_l");
    lib.fn<&atof_>("atof");
    lib.fn<&abs_>("abs");
    lib.fn<&labs_>("labs");
    lib.fn<&labs_>("llabs");
    lib.fn<&labs_>("imaxabs");
    lib.fn<&div_>("div");
    lib.fn<&ldiv_>("ldiv");
    lib.fn<&ldiv_>("lldiv");
    lib.fn<&ldiv_>("imaxdiv");
    lib.fn<&qsort_>("qsort", HostCallMode::RunLoop);
    lib.fn<&bsearch_>("bsearch", HostCallMode::RunLoop);
    lib.fn<&isalnum_>("isalnum");
    lib.fn<&isalpha_>("isalpha");
    lib.fn<&isblank_>("isblank");
    lib.fn<&iscntrl_>("iscntrl");
    lib.fn<&isdigit_>("isdigit");
    lib.fn<&isgraph_>("isgraph");
    lib.fn<&islower_>("islower");
    lib.fn<&isprint_>("isprint");
    lib.fn<&ispunct_>("ispunct");
    lib.fn<&isspace_>("isspace");
    lib.fn<&isupper_>("isupper");
    lib.fn<&isxdigit_>("isxdigit");
    lib.fn<&isascii_>("isascii");
    lib.fn<&toascii_>("toascii");
    lib.fn<&tolower_>("tolower");
    lib.fn<&toupper_>("toupper");
    lib.fn<&tolower_>("_tolower");
    lib.fn<&toupper_>("_toupper");
    lib.fn<&isalnum_l_>("isalnum_l");
    lib.fn<&isalpha_l_>("isalpha_l");
    lib.fn<&isblank_l_>("isblank_l");
    lib.fn<&iscntrl_l_>("iscntrl_l");
    lib.fn<&isdigit_l_>("isdigit_l");
    lib.fn<&isgraph_l_>("isgraph_l");
    lib.fn<&islower_l_>("islower_l");
    lib.fn<&isprint_l_>("isprint_l");
    lib.fn<&ispunct_l_>("ispunct_l");
    lib.fn<&isspace_l_>("isspace_l");
    lib.fn<&isupper_l_>("isupper_l");
    lib.fn<&isxdigit_l_>("isxdigit_l");
    lib.fn<&tolower_l_>("tolower_l");
    lib.fn<&toupper_l_>("toupper_l");
    // bionic's _ctype_ (a pointer to 1 + 256 flag bytes, index -1 for EOF) and
    // the tolower/toupper tables (1 + 256 shorts).
    {
        const uint64_t table = guest_static(257, 16);
        auto* bytes = reinterpret_cast<uint8_t*>(table);
        for (int c = 0; c < 256; ++c) bytes[c + 1] = ctype_bits(c);
        const uint64_t pointer = lib.data("_ctype_", 8, 8);
        *reinterpret_cast<uint64_t*>(pointer) = table + 1;
        const uint64_t lower = guest_static(257 * 2, 16), upper = guest_static(257 * 2, 16);
        auto* lo = reinterpret_cast<int16_t*>(lower);
        auto* up = reinterpret_cast<int16_t*>(upper);
        lo[0] = up[0] = -1;
        for (int c = 0; c < 256; ++c) {
            lo[c + 1] = static_cast<int16_t>(tolower_(c));
            up[c + 1] = static_cast<int16_t>(toupper_(c));
        }
        *reinterpret_cast<uint64_t*>(lib.data("_tolower_tab_", 8, 8)) = lower;
        *reinterpret_cast<uint64_t*>(lib.data("_toupper_tab_", 8, 8)) = upper;
    }
    lib.fn<&basename_>("basename");
    lib.fn<&basename_>("__gnu_basename");
    lib.fn<&dirname_>("dirname");
    lib.fn<&fnmatch_>("fnmatch");
    lib.fn<&rand_>("rand");
    lib.fn<&srand_>("srand");
    lib.fn<&random_>("random");
    lib.fn<&srandom_>("srandom");
    lib.fn<&rand_r_>("rand_r");
    lib.fn<&lrand48_>("lrand48");
    lib.fn<&mrand48_>("mrand48");
    lib.fn<&jrand48_>("jrand48");
    lib.fn<&nrand48_>("nrand48");
    lib.fn<&drand48_>("drand48");
    lib.fn<&erand48_>("erand48");
    lib.fn<&srand48_>("srand48");
    lib.fn<&arc4random_>("arc4random");
    lib.fn<&arc4random_buf_>("arc4random_buf");
    lib.fn<&arc4random_uniform_>("arc4random_uniform");
}

}  // namespace axrb::hle::libc
