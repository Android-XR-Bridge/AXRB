// wchar.h/wctype.h with Android's 32-bit wchar_t; multibyte strings are UTF-8.

#include "libc.h"

#include <cwctype>

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

using wc = uint32_t;

size_t wcslen_(const wc* s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}
size_t wcsnlen_(const wc* s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) ++n;
    return n;
}
int wcscmp_(const wc* a, const wc* b) {
    for (;; ++a, ++b) {
        if (*a != *b) return *a < *b ? -1 : 1;
        if (!*a) return 0;
    }
}
int wcsncmp_(const wc* a, const wc* b, size_t n) {
    for (; n; --n, ++a, ++b) {
        if (*a != *b) return *a < *b ? -1 : 1;
        if (!*a) return 0;
    }
    return 0;
}
int wcscasecmp_(const wc* a, const wc* b) {
    for (;; ++a, ++b) {
        const wc x = static_cast<wc>(std::towlower(static_cast<wint_t>(*a))), y = static_cast<wc>(std::towlower(static_cast<wint_t>(*b)));
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
}
int wcscoll_(const wc* a, const wc* b) { return wcscmp_(a, b); }
int wcscoll_l_(const wc* a, const wc* b, u64) { return wcscmp_(a, b); }
wc* wcscpy_(wc* d, const wc* s) {
    wc* r = d;
    while ((*d++ = *s++)) {}
    return r;
}
wc* wcsncpy_(wc* d, const wc* s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; ++i) d[i] = s[i];
    for (; i < n; ++i) d[i] = 0;
    return d;
}
wc* wcscat_(wc* d, const wc* s) {
    wcscpy_(d + wcslen_(d), s);
    return d;
}
wc* wcsncat_(wc* d, const wc* s, size_t n) {
    wc* end = d + wcslen_(d);
    size_t i = 0;
    for (; i < n && s[i]; ++i) end[i] = s[i];
    end[i] = 0;
    return d;
}
size_t wcslcpy_(wc* d, const wc* s, size_t n) {
    const size_t len = wcslen_(s);
    if (n) {
        const size_t copy = len < n - 1 ? len : n - 1;
        std::memcpy(d, s, copy * 4);
        d[copy] = 0;
    }
    return len;
}
wc* wcschr_(const wc* s, wc c) {
    for (;; ++s) {
        if (*s == c) return const_cast<wc*>(s);
        if (!*s) return nullptr;
    }
}
wc* wcsrchr_(const wc* s, wc c) {
    const wc* found = nullptr;
    for (;; ++s) {
        if (*s == c) found = s;
        if (!*s) return const_cast<wc*>(found);
    }
}
wc* wcsstr_(const wc* h, const wc* n) {
    const size_t len = wcslen_(n);
    if (!len) return const_cast<wc*>(h);
    for (; *h; ++h)
        if (wcsncmp_(h, n, len) == 0) return const_cast<wc*>(h);
    return nullptr;
}
size_t wcsspn_(const wc* s, const wc* accept) {
    size_t n = 0;
    for (; s[n] && wcschr_(accept, s[n]); ++n) {}
    return n;
}
size_t wcscspn_(const wc* s, const wc* reject) {
    size_t n = 0;
    for (; s[n] && !wcschr_(reject, s[n]); ++n) {}
    return n;
}
wc* wcspbrk_(const wc* s, const wc* accept) {
    for (; *s; ++s)
        if (wcschr_(accept, *s)) return const_cast<wc*>(s);
    return nullptr;
}
wc* wcstok_(wc* s, const wc* delim, wc** save) {
    if (!s) s = *save;
    if (!s) return nullptr;
    s += wcsspn_(s, delim);
    if (!*s) {
        *save = s;
        return nullptr;
    }
    wc* end = s + wcscspn_(s, delim);
    if (*end) {
        *end = 0;
        *save = end + 1;
    } else {
        *save = end;
    }
    return s;
}
wc* wcsdup_(const wc* s) {
    const size_t n = (wcslen_(s) + 1) * 4;
    auto* copy = static_cast<wc*>(gmalloc(n));
    std::memcpy(copy, s, n);
    return copy;
}
size_t wcsxfrm_(wc* d, const wc* s, size_t n) {
    const size_t len = wcslen_(s);
    if (n) wcslcpy_(d, s, n);
    return len;
}
size_t wcsxfrm_l_(wc* d, const wc* s, size_t n, u64) { return wcsxfrm_(d, s, n); }
wc* wmemcpy_(wc* d, const wc* s, size_t n) { return static_cast<wc*>(std::memcpy(d, s, n * 4)); }
wc* wmemmove_(wc* d, const wc* s, size_t n) { return static_cast<wc*>(std::memmove(d, s, n * 4)); }
wc* wmemset_(wc* d, wc c, size_t n) {
    for (size_t i = 0; i < n; ++i) d[i] = c;
    return d;
}
int wmemcmp_(const wc* a, const wc* b, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}
wc* wmemchr_(const wc* s, wc c, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (s[i] == c) return const_cast<wc*>(s + i);
    return nullptr;
}

// --- UTF-8 ---------------------------------------------------------------------

// Decodes one character; returns its length, 0 for NUL, -1 invalid, -2 incomplete.
// Invalid is, as in bionic, also what is longer than it needs to be, a surrogate or
// above U+10FFFF; `lenient` lets those pass.
int64_t decode(const uint8_t* s, size_t n, wc& out, bool lenient = false) {
    if (!n) return -2;
    const uint8_t b = s[0];
    if (b < 0x80) {
        out = b;
        return b ? 1 : 0;
    }
    int len;
    wc c;
    if ((b & 0xe0) == 0xc0) len = 2, c = b & 0x1f;
    else if ((b & 0xf0) == 0xe0) len = 3, c = b & 0x0f;
    else if ((b & 0xf8) == 0xf0) len = 4, c = b & 0x07;
    else return -1;
    for (int i = 1; i < len; ++i) {
        if (static_cast<size_t>(i) >= n) return -2;
        if ((s[i] & 0xc0) != 0x80) return -1;
        c = (c << 6) | (s[i] & 0x3f);
    }
    if (!lenient && (c < (len == 2 ? 0x80u : len == 3 ? 0x800u : 0x10000u) || (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff)) return -1;
    out = c;
    return len;
}
size_t encode(wc c, char* out) {
    if (c < 0x80) {
        out[0] = static_cast<char>(c);
        return 1;
    }
    if (c < 0x800) {
        out[0] = static_cast<char>(0xc0 | (c >> 6));
        out[1] = static_cast<char>(0x80 | (c & 0x3f));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = static_cast<char>(0xe0 | (c >> 12));
        out[1] = static_cast<char>(0x80 | ((c >> 6) & 0x3f));
        out[2] = static_cast<char>(0x80 | (c & 0x3f));
        return 3;
    }
    if (c < 0x110000) {
        out[0] = static_cast<char>(0xf0 | (c >> 18));
        out[1] = static_cast<char>(0x80 | ((c >> 12) & 0x3f));
        out[2] = static_cast<char>(0x80 | ((c >> 6) & 0x3f));
        out[3] = static_cast<char>(0x80 | (c & 0x3f));
        return 4;
    }
    return static_cast<size_t>(-1);
}

// The first bytes of a character whose rest has not come yet, in the guest's
// mbstate_t (zero: none), as in bionic.
struct MultibyteState {
    uint8_t bytes[4];
    size_t count() const { return !bytes[0] ? 0 : !bytes[1] ? 1 : !bytes[2] ? 2 : 3; }
};

size_t mbrtowc_(wc* out, const char* s, size_t n, MultibyteState* state) {
    static MultibyteState own;
    if (!state) state = &own;
    if (state->bytes[3]) {  // no state of ours
        *state = {};
        set_errno(EINVAL_);
        return static_cast<size_t>(-1);
    }
    if (!s) s = "", n = 1, out = nullptr;
    wc c = 0;
    int64_t r = -2;
    if (size_t have = state->count()) {
        size_t used = 0;
        while (r == -2 && used < n) {
            state->bytes[have++] = static_cast<uint8_t>(s[used++]);
            r = decode(state->bytes, have, c);
        }
        if (r > 0) r = static_cast<int64_t>(used);
    } else {
        r = decode(reinterpret_cast<const uint8_t*>(s), n, c);
        if (r == -2) std::memcpy(state->bytes, s, n);
    }
    if (r == -2) return static_cast<size_t>(-2);
    *state = {};
    if (r == -1) {
        set_errno(EILSEQ_);
        return static_cast<size_t>(-1);
    }
    if (out) *out = c;
    return static_cast<size_t>(r);
}
int mbtowc_(wc* out, const char* s, size_t n) {
    if (!s) return 0;
    MultibyteState state{};
    const size_t r = mbrtowc_(out, s, n, &state);
    return r >= static_cast<size_t>(-2) ? -1 : static_cast<int>(r);
}
size_t mbrlen_(const char* s, size_t n, MultibyteState* state) {
    static MultibyteState own;
    return mbrtowc_(nullptr, s, n, state ? state : &own);
}
int mblen_(const char* s, size_t n) { return mbtowc_(nullptr, s, n); }
int mbsinit_(const MultibyteState* state) { return !state || !state->count(); }
size_t wcrtomb_(char* out, wc c, u64) {
    char buffer[4];
    if (!out) return 1;
    const size_t n = encode(c, buffer);
    if (n == static_cast<size_t>(-1)) {
        set_errno(EILSEQ_);
        return n;
    }
    std::memcpy(out, buffer, n);
    return n;
}
int wctomb_(char* out, wc c) {
    if (!out) return 0;
    return static_cast<int>(wcrtomb_(out, c, 0));
}
size_t mbsnrtowcs_(wc* out, const char** src, size_t nms, size_t len, MultibyteState* state) {
    static MultibyteState own;
    if (!state) state = &own;
    const char* const s = *src;
    size_t count = 0, used = 0;
    const auto fail = [&](size_t at) {
        *state = {};
        set_errno(EILSEQ_);
        if (out) *src = s + at;
        return static_cast<size_t>(-1);
    };
    // The state may hold the beginning of the first character.
    bool begun = state->count() != 0;
    if (begun && nms && static_cast<uint8_t>(*s) < 0x80) return fail(0);
    for (; used < nms && (!out || count < len); begun = false) {
        wc c = static_cast<uint8_t>(s[used]);
        int64_t r = c != 0;
        if (begun) r = static_cast<int64_t>(mbrtowc_(&c, s + used, nms - used, state));
        else if (c >= 0x80) r = decode(reinterpret_cast<const uint8_t*>(s + used), nms - used, c);
        if (r == -1) return fail(used);
        if (r == -2) return fail(nms);  // cut off
        if (out) out[count] = c;
        if (!r) {
            if (out) *src = nullptr;
            return count;
        }
        ++count;
        used += static_cast<size_t>(r);
    }
    *state = {};
    if (out) *src = s + used;
    return count;
}
size_t mbsrtowcs_(wc* out, const char** src, size_t len, MultibyteState* state) { return mbsnrtowcs_(out, src, SIZE_MAX, len, state); }
size_t mbstowcs_(wc* out, const char* s, size_t len) {
    MultibyteState state{};
    return mbsrtowcs_(out, &s, len, &state);
}
size_t wcsnrtombs_(char* out, const wc** src, size_t nwc, size_t len, u64) {
    const wc* s = *src;
    size_t count = 0;
    char buffer[4];
    for (size_t i = 0; i < nwc; ++i) {
        if (!s[i]) {
            if (out) {
                if (count < len) out[count] = 0;
                *src = nullptr;
            }
            return count;
        }
        const size_t n = encode(s[i], buffer);
        if (n == static_cast<size_t>(-1)) {
            set_errno(EILSEQ_);
            if (out) *src = s + i;
            return n;
        }
        if (out) {
            if (count + n > len) {
                *src = s + i;
                return count;
            }
            std::memcpy(out + count, buffer, n);
        }
        count += n;
    }
    if (out) *src = s + nwc;
    return count;
}
size_t wcsrtombs_(char* out, const wc** src, size_t len, u64 state) { return wcsnrtombs_(out, src, SIZE_MAX / 2, len, state); }
size_t wcstombs_(char* out, const wc* s, size_t len) {
    const wc* p = s;
    return wcsrtombs_(out, &p, len, 0);
}
uint32_t btowc_(int c) { return c >= 0 && c < 0x80 ? static_cast<uint32_t>(c) : 0xffffffffu; }
int wctob_(wc c) { return c < 0x80 ? static_cast<int>(c) : -1; }

// wide <-> host UTF-16 for numeric parsing.
std::string narrow32(const wc* s, size_t max = 512) {
    std::string out;
    for (size_t i = 0; i < max && s[i]; ++i) {
        char b[4];
        const size_t n = encode(s[i], b);
        if (n == static_cast<size_t>(-1)) break;
        out.append(b, n);
    }
    return out;
}
template <class F>
auto parse_wide(const wc* s, wc** end, F parse) {
    const std::string text = narrow32(s);
    char* text_end = nullptr;
    errno = 0;
    auto value = parse(text.c_str(), &text_end);
    if (errno == ERANGE) set_errno(ERANGE_);
    if (end) {
        // Each parsed character is ASCII, so byte count == character count.
        *end = const_cast<wc*>(s + (text_end - text.c_str()));
    }
    return value;
}
double wcstod_(const wc* s, wc** end) { return parse_wide(s, end, [](const char* t, char** e) { return std::strtod(t, e); }); }
float wcstof_(const wc* s, wc** end) { return parse_wide(s, end, [](const char* t, char** e) { return std::strtof(t, e); }); }
Quad wcstold_(const wc* s, wc** end) { return double_to_quad(wcstod_(s, end)); }

// --- wctype --------------------------------------------------------------------

int isw(wc c, int which) {
    const wint_t w = static_cast<wint_t>(c);
    if (c > 0xffff) return which == 0 || which == 6;  // alpha, print for supplementary planes
    switch (which) {
        case 0: return std::iswalpha(w) != 0;
        case 1: return std::iswdigit(w) != 0;
        case 2: return std::iswspace(w) != 0;
        case 3: return std::iswupper(w) != 0;
        case 4: return std::iswlower(w) != 0;
        case 5: return std::iswpunct(w) != 0;
        case 6: return std::iswprint(w) != 0;
        case 7: return std::iswcntrl(w) != 0;
        case 8: return std::iswxdigit(w) != 0;
        case 9: return std::iswalnum(w) != 0;
        case 10: return std::iswgraph(w) != 0;
        case 11: return c == ' ' || c == '\t';
        default: return 0;
    }
}
int iswalpha_(wc c) { return isw(c, 0); }
int iswdigit_(wc c) { return isw(c, 1); }
int iswspace_(wc c) { return isw(c, 2); }
int iswupper_(wc c) { return isw(c, 3); }
int iswlower_(wc c) { return isw(c, 4); }
int iswpunct_(wc c) { return isw(c, 5); }
int iswprint_(wc c) { return isw(c, 6); }
int iswcntrl_(wc c) { return isw(c, 7); }
int iswxdigit_(wc c) { return isw(c, 8); }
int iswalnum_(wc c) { return isw(c, 9); }
int iswgraph_(wc c) { return isw(c, 10); }
int iswblank_(wc c) { return isw(c, 11); }
int iswalpha_l_(wc c, u64) { return isw(c, 0); }
int iswdigit_l_(wc c, u64) { return isw(c, 1); }
int iswspace_l_(wc c, u64) { return isw(c, 2); }
int iswupper_l_(wc c, u64) { return isw(c, 3); }
int iswlower_l_(wc c, u64) { return isw(c, 4); }
int iswpunct_l_(wc c, u64) { return isw(c, 5); }
int iswprint_l_(wc c, u64) { return isw(c, 6); }
int iswcntrl_l_(wc c, u64) { return isw(c, 7); }
int iswxdigit_l_(wc c, u64) { return isw(c, 8); }
int iswalnum_l_(wc c, u64) { return isw(c, 9); }
int iswgraph_l_(wc c, u64) { return isw(c, 10); }
int iswblank_l_(wc c, u64) { return isw(c, 11); }
wc towlower_(wc c) { return c > 0xffff ? c : static_cast<wc>(std::towlower(static_cast<wint_t>(c))); }
wc towupper_(wc c) { return c > 0xffff ? c : static_cast<wc>(std::towupper(static_cast<wint_t>(c))); }
wc towlower_l_(wc c, u64) { return towlower_(c); }
wc towupper_l_(wc c, u64) { return towupper_(c); }
uint64_t wctype_(const char* name) {
    static const char* const names[] = {"alpha", "digit", "space", "upper", "lower", "punct", "print", "cntrl", "xdigit", "alnum", "graph", "blank"};
    for (int i = 0; i < 12; ++i)
        if (std::strcmp(name, names[i]) == 0) return static_cast<uint64_t>(i + 1);
    return 0;
}
int iswctype_(wc c, uint64_t type) { return type ? isw(c, static_cast<int>(type - 1)) : 0; }
int wcwidth_(wc c) {
    if (!c) return 0;
    if (c < 32 || (c >= 0x7f && c < 0xa0)) return -1;
    if ((c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0xa4cf) || (c >= 0xac00 && c <= 0xd7a3) ||
        (c >= 0xf900 && c <= 0xfaff) || (c >= 0xff00 && c <= 0xff60) || (c >= 0x20000 && c <= 0x3fffd))
        return 2;
    return 1;
}

// --- wide stdio (formatting into wide buffers) -----------------------------------

// The characters of `text`, of which `out` gets as many as it has room for; SIZE_MAX
// if one is none, as the halves of a UTF-16 pair are.
size_t widen_into(wc* out, size_t size, const std::string& text) {
    size_t count = 0;
    const auto* s = reinterpret_cast<const uint8_t*>(text.data());
    size_t i = 0;
    while (i < text.size()) {
        wc c;
        int64_t r = decode(s + i, text.size() - i, c, true);
        if (r <= 0) {
            c = s[i];
            r = 1;
        }
        if ((c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) return SIZE_MAX;
        if (count + 1 < size) out[count] = c;
        ++count;
        i += static_cast<size_t>(r);
    }
    if (size) out[count < size ? count : size - 1] = 0;
    return count;
}
int print_wide(wc* out, size_t size, const wc* fmt, ArgSource& args) {
    if (!size) {
        set_errno(EINVAL_);
        return -1;
    }
    const size_t length = wcsrtombs_(nullptr, &fmt, 0, 0);
    if (length == SIZE_MAX) return -1;
    std::string format_text(length, '\0');
    wcsrtombs_(format_text.data(), &fmt, length, 0);
    const size_t n = widen_into(out, size, format(format_text.c_str(), args));
    if (n < size) return static_cast<int>(n);
    set_errno(n == SIZE_MAX ? EILSEQ_ : EOVERFLOW_);
    return -1;
}
int swprintf_(wc* out, size_t size, const wc* fmt, VarArgs& args) { return print_wide(out, size, fmt, args); }
int vswprintf_(wc* out, size_t size, const wc* fmt, va_list_arg list) {
    GuestVaList args(list.address);
    return print_wide(out, size, fmt, args);
}
size_t wcsftime_(wc* out, size_t max, const wc* fmt, u64 tm) {
    // strftime through the narrow implementation.
    const std::string f = narrow32(fmt, 1024);
    char buffer[1024];
    const size_t n = strftime_for_wide(buffer, sizeof buffer, f.c_str(), tm);
    if (!n && !f.empty()) return 0;
    const size_t count = widen_into(out, max, std::string(buffer, n));
    return count >= max ? 0 : count;
}

}  // namespace

int64_t decode_utf8(const uint8_t* s, size_t n, uint32_t& out) { return decode(s, n, out); }
bool is_wide_space(uint32_t c) { return iswspace_(c) != 0; }

void register_libc_wchar(HostLibrary& lib) {
    lib.fn<&wcslen_>("wcslen");
    lib.fn<&wcsnlen_>("wcsnlen");
    lib.fn<&wcscmp_>("wcscmp");
    lib.fn<&wcsncmp_>("wcsncmp");
    lib.fn<&wcscasecmp_>("wcscasecmp");
    lib.fn<&wcscoll_>("wcscoll");
    lib.fn<&wcscoll_l_>("wcscoll_l");
    lib.fn<&wcscpy_>("wcscpy");
    lib.fn<&wcsncpy_>("wcsncpy");
    lib.fn<&wcscat_>("wcscat");
    lib.fn<&wcsncat_>("wcsncat");
    lib.fn<&wcslcpy_>("wcslcpy");
    lib.fn<&wcschr_>("wcschr");
    lib.fn<&wcsrchr_>("wcsrchr");
    lib.fn<&wcsstr_>("wcsstr");
    lib.fn<&wcsspn_>("wcsspn");
    lib.fn<&wcscspn_>("wcscspn");
    lib.fn<&wcspbrk_>("wcspbrk");
    lib.fn<&wcstok_>("wcstok");
    lib.fn<&wcsdup_>("wcsdup");
    lib.fn<&wcsxfrm_>("wcsxfrm");
    lib.fn<&wcsxfrm_l_>("wcsxfrm_l");
    lib.fn<&wmemcpy_>("wmemcpy");
    lib.fn<&wmemmove_>("wmemmove");
    lib.fn<&wmemset_>("wmemset");
    lib.fn<&wmemcmp_>("wmemcmp");
    lib.fn<&wmemchr_>("wmemchr");
    lib.fn<&mbrtowc_>("mbrtowc");
    lib.fn<&mbtowc_>("mbtowc");
    lib.fn<&mbrlen_>("mbrlen");
    lib.fn<&mblen_>("mblen");
    lib.fn<&mbsinit_>("mbsinit");
    lib.fn<&wcrtomb_>("wcrtomb");
    lib.fn<&wctomb_>("wctomb");
    lib.fn<&mbsnrtowcs_>("mbsnrtowcs");
    lib.fn<&mbsrtowcs_>("mbsrtowcs");
    lib.fn<&mbstowcs_>("mbstowcs");
    lib.fn<&wcsnrtombs_>("wcsnrtombs");
    lib.fn<&wcsrtombs_>("wcsrtombs");
    lib.fn<&wcstombs_>("wcstombs");
    lib.fn<&btowc_>("btowc");
    lib.fn<&wctob_>("wctob");
    lib.fn<&wcstol_>("wcstol");
    lib.fn<&wcstol_>("wcstoll");
    lib.fn<&wcstoul_>("wcstoul");
    lib.fn<&wcstoul_>("wcstoull");
    lib.fn<&wcstod_>("wcstod");
    lib.fn<&wcstof_>("wcstof");
    lib.fn<&wcstold_>("wcstold");
    lib.fn<&iswalpha_>("iswalpha");
    lib.fn<&iswdigit_>("iswdigit");
    lib.fn<&iswspace_>("iswspace");
    lib.fn<&iswupper_>("iswupper");
    lib.fn<&iswlower_>("iswlower");
    lib.fn<&iswpunct_>("iswpunct");
    lib.fn<&iswprint_>("iswprint");
    lib.fn<&iswcntrl_>("iswcntrl");
    lib.fn<&iswxdigit_>("iswxdigit");
    lib.fn<&iswalnum_>("iswalnum");
    lib.fn<&iswgraph_>("iswgraph");
    lib.fn<&iswblank_>("iswblank");
    lib.fn<&iswalpha_l_>("iswalpha_l");
    lib.fn<&iswdigit_l_>("iswdigit_l");
    lib.fn<&iswspace_l_>("iswspace_l");
    lib.fn<&iswupper_l_>("iswupper_l");
    lib.fn<&iswlower_l_>("iswlower_l");
    lib.fn<&iswpunct_l_>("iswpunct_l");
    lib.fn<&iswprint_l_>("iswprint_l");
    lib.fn<&iswcntrl_l_>("iswcntrl_l");
    lib.fn<&iswxdigit_l_>("iswxdigit_l");
    lib.fn<&iswalnum_l_>("iswalnum_l");
    lib.fn<&iswgraph_l_>("iswgraph_l");
    lib.fn<&iswblank_l_>("iswblank_l");
    lib.fn<&towlower_>("towlower");
    lib.fn<&towupper_>("towupper");
    lib.fn<&towlower_l_>("towlower_l");
    lib.fn<&towupper_l_>("towupper_l");
    lib.fn<&wctype_>("wctype");
    lib.fn<&iswctype_>("iswctype");
    lib.fn<&wcwidth_>("wcwidth");
    lib.fn<&swprintf_>("swprintf");
    lib.fn<&vswprintf_>("vswprintf");
    lib.fn<&wcsftime_>("wcsftime");
}

}  // namespace axrb::hle::libc
