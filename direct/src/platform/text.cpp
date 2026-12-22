#include "text.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdint>

namespace axrb {

#ifdef _WIN32

std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string narrow(const std::wstring& wide) {
    if (wide.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::u16string to_utf16(const std::wstring& wide) { return {wide.begin(), wide.end()}; }
std::wstring from_utf16(const char16_t* text, size_t length) { return {text, text + length}; }

#else

// A wide character is a code point here. Malformed input becomes U+FFFD, as
// Windows makes it; a surrogate (from Java) is written as three bytes, or as
// one character with its other half.
std::wstring widen(const std::string& utf8) {
    std::wstring out;
    out.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size();) {
        const uint8_t c = static_cast<uint8_t>(utf8[i++]);
        const int more = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (more <= 0) {
            out.push_back(more ? 0xfffd : c);
            continue;
        }
        uint32_t code = c & (0x3f >> more);
        int got = 0;
        for (; got < more && i < utf8.size() && (static_cast<uint8_t>(utf8[i]) & 0xc0) == 0x80; ++got)
            code = (code << 6) | (static_cast<uint8_t>(utf8[i++]) & 0x3f);
        out.push_back(got == more && code <= 0x10ffff ? static_cast<wchar_t>(code) : 0xfffd);
    }
    return out;
}

std::string narrow(const std::wstring& wide) {
    std::string out;
    out.reserve(wide.size());
    for (size_t i = 0; i < wide.size(); ++i) {
        uint32_t c = static_cast<uint32_t>(wide[i]);
        if ((c >> 10) == 0x36 && i + 1 < wide.size() && (static_cast<uint32_t>(wide[i + 1]) >> 10) == 0x37)
            c = 0x10000 + ((c & 0x3ff) << 10) + (static_cast<uint32_t>(wide[++i]) & 0x3ff);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0x800) {
            out.push_back(static_cast<char>(0xc0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
        } else if (c < 0x10000) {
            out.push_back(static_cast<char>(0xe0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
        } else {
            out.push_back(static_cast<char>(0xf0 | (c >> 18)));
            out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
        }
    }
    return out;
}

std::u16string to_utf16(const std::wstring& wide) {
    std::u16string out;
    out.reserve(wide.size());
    for (const wchar_t w : wide) {
        const uint32_t c = static_cast<uint32_t>(w);
        if (c < 0x10000) {
            out.push_back(static_cast<char16_t>(c));
        } else {
            out.push_back(static_cast<char16_t>(0xd7c0 + (c >> 10)));
            out.push_back(static_cast<char16_t>(0xdc00 | (c & 0x3ff)));
        }
    }
    return out;
}

std::wstring from_utf16(const char16_t* text, size_t length) {
    std::wstring out;
    out.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        uint32_t c = text[i];
        if ((c >> 10) == 0x36 && i + 1 < length && (text[i + 1] >> 10) == 0x37) c = 0x10000 + ((c & 0x3ff) << 10) + (text[++i] & 0x3ff);
        out.push_back(static_cast<wchar_t>(c));
    }
    return out;
}

#endif

}  // namespace axrb
