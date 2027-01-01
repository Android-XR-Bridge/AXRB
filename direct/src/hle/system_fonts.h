#pragma once
// /system/fonts and /system/etc/fonts.xml: engines that draw their own text
// (Unity's dynamic fonts, FreeType users) read Android's fonts there. The files
// are the host's own fonts under the names Android gives fonts of that kind.

#include "../platform/host_fs.h"
#include "../platform/os.h"
#include "../sysroot.h"
#include "../vfs.h"

#include <string>

namespace axrb::hle {

inline void mount_system_fonts() {
    static constexpr struct {
        const char* android;
        const wchar_t* host;
        const char* attributes;  // in fonts.xml; null: part of the family before
        const char* font;
    } kFonts[] = {
#if defined(_WIN32)
        {"Roboto-Regular.ttf", L"segoeui.ttf", " name=\"sans-serif\"", "weight=\"400\" style=\"normal\""},
        {"Roboto-Italic.ttf", L"segoeuii.ttf", nullptr, "weight=\"400\" style=\"italic\""},
        {"Roboto-Bold.ttf", L"segoeuib.ttf", nullptr, "weight=\"700\" style=\"normal\""},
        {"Roboto-BoldItalic.ttf", L"segoeuiz.ttf", nullptr, "weight=\"700\" style=\"italic\""},
        {"NotoSerif-Regular.ttf", L"georgia.ttf", " name=\"serif\"", "weight=\"400\" style=\"normal\""},
        {"DroidSansMono.ttf", L"consola.ttf", " name=\"monospace\"", "weight=\"400\" style=\"normal\""},
        {"NotoSansCJK-Regular.ttc", L"msyh.ttc", " lang=\"zh-Hans\"", "weight=\"400\" style=\"normal\" index=\"0\""},
        {"NotoSansJP-Regular.ttc", L"YuGothM.ttc", " lang=\"ja\"", "weight=\"400\" style=\"normal\" index=\"0\""},
        {"NotoSansKR-Regular.ttf", L"malgun.ttf", " lang=\"ko\"", "weight=\"400\" style=\"normal\""},
        {"NotoSansSymbols-Regular-Subsetted.ttf", L"seguisym.ttf", " lang=\"und-Zsym\"", "weight=\"400\" style=\"normal\""},
        {"NotoColorEmoji.ttf", L"seguiemj.ttf", " lang=\"und-Zsye\"", "weight=\"400\" style=\"normal\""},
    };
    const std::wstring folder = os::environment(L"SystemRoot") + L"\\Fonts\\";
#elif defined(__APPLE__)
        {"Roboto-Regular.ttf", L"Supplemental/Arial.ttf", " name=\"sans-serif\"", "weight=\"400\" style=\"normal\""},
        {"Roboto-Italic.ttf", L"Supplemental/Arial Italic.ttf", nullptr, "weight=\"400\" style=\"italic\""},
        {"Roboto-Bold.ttf", L"Supplemental/Arial Bold.ttf", nullptr, "weight=\"700\" style=\"normal\""},
        {"Roboto-BoldItalic.ttf", L"Supplemental/Arial Bold Italic.ttf", nullptr, "weight=\"700\" style=\"italic\""},
        {"NotoSerif-Regular.ttf", L"Supplemental/Georgia.ttf", " name=\"serif\"", "weight=\"400\" style=\"normal\""},
        {"DroidSansMono.ttf", L"Supplemental/Andale Mono.ttf", " name=\"monospace\"", "weight=\"400\" style=\"normal\""},
        {"NotoSansCJK-Regular.ttc", L"Hiragino Sans GB.ttc", " lang=\"zh-Hans\"", "weight=\"400\" style=\"normal\" index=\"0\""},
        {"NotoSansJP-Regular.ttc", L"\x30d2\x30e9\x30ae\x30ce\x89d2\x30b4\x30b7\x30c3\x30af W3.ttc", " lang=\"ja\"", "weight=\"400\" style=\"normal\" index=\"0\""},
        {"NotoSansKR-Regular.ttc", L"AppleSDGothicNeo.ttc", " lang=\"ko\"", "weight=\"400\" style=\"normal\" index=\"0\""},
        {"NotoSansSymbols-Regular-Subsetted.ttf", L"Apple Symbols.ttf", " lang=\"und-Zsym\"", "weight=\"400\" style=\"normal\""},
        {"NotoColorEmoji.ttc", L"Apple Color Emoji.ttc", " lang=\"und-Zsye\"", "weight=\"400\" style=\"normal\" index=\"0\""},
    };
    const std::wstring folder = L"/System/Library/Fonts/";
#else
        {"Roboto-Regular.ttf", L"DejaVuSans.ttf", " name=\"sans-serif\"", "weight=\"400\" style=\"normal\""},
        {"Roboto-Bold.ttf", L"DejaVuSans-Bold.ttf", nullptr, "weight=\"700\" style=\"normal\""},
        {"NotoSerif-Regular.ttf", L"DejaVuSerif.ttf", " name=\"serif\"", "weight=\"400\" style=\"normal\""},
        {"DroidSansMono.ttf", L"DejaVuSansMono.ttf", " name=\"monospace\"", "weight=\"400\" style=\"normal\""},
    };
    const std::wstring folder = L"/usr/share/fonts/truetype/dejavu/";
#endif
    std::string xml = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<familyset version=\"23\">\n";
    bool open = false;
    for (const auto& f : kFonts) {
        const std::wstring path = folder + f.host;
        if (!os::path_exists(path)) continue;
        vfs().add_mount(std::string("/system/fonts/") + f.android, path, true, true);
        if (f.attributes || !open) {
            if (open) xml += "    </family>\n";
            xml += std::string("    <family") + (f.attributes ? f.attributes : "") + ">\n";
            open = true;
        }
        xml += std::string("        <font ") + f.font + ">" + f.android + "</font>\n";
    }
    if (open) xml += "    </family>\n";
    xml += "</familyset>\n";
    vfs().add_symlink("/system/fonts/DroidSans.ttf", "/system/fonts/Roboto-Regular.ttf");
    vfs().add_synthetic_dir("/system/etc", {"fonts.xml"});
    vfs().add_synthetic("/system/etc/fonts.xml", [xml] { return xml; });
}

}  // namespace axrb::hle
