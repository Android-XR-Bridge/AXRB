#pragma once
// UTF-8 and the host's wide strings (UTF-16 on Windows, code points elsewhere).

#include <cstring>
#include <string>

namespace axrb {

std::wstring widen(const std::string& utf8);
std::string narrow(const std::wstring& wide);
// UTF-16, as Java has text.
std::u16string to_utf16(const std::wstring& wide);
std::wstring from_utf16(const char16_t* text, size_t length);

// strcmp and strncmp without regard to the case of ASCII letters.
#ifdef _WIN32
inline int compare_no_case(const char* a, const char* b) { return _stricmp(a, b); }
inline int compare_no_case(const char* a, const char* b, size_t n) { return _strnicmp(a, b, n); }
#else
inline int compare_no_case(const char* a, const char* b, size_t n = static_cast<size_t>(-1)) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : static_cast<unsigned char>(c); };
    for (; n; --n, ++a, ++b)
        if (const int difference = lower(*a) - lower(*b); difference || !*a) return difference;
    return 0;
}
#endif

}  // namespace axrb
