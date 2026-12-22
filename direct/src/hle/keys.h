#pragma once
// Windows virtual keys as android.view.KeyEvent key codes, for a keyboard in
// the US layout's positions.

#include <string>

namespace axrb::hle {

struct KeyName {
    int virtual_key;  // 0: only reachable by name
    int key_code;
    const char* name;  // KEYCODE_<name>
};

inline constexpr KeyName kKeyNames[] = {
    {0x1b, 111, "ESCAPE"}, {0, 4, "BACK"}, {0, 82, "MENU"}, {0, 3, "HOME"}, {0, 23, "DPAD_CENTER"},
    {0x26, 19, "DPAD_UP"}, {0x28, 20, "DPAD_DOWN"}, {0x25, 21, "DPAD_LEFT"}, {0x27, 22, "DPAD_RIGHT"},
    {0x09, 61, "TAB"}, {0x20, 62, "SPACE"}, {0x0d, 66, "ENTER"}, {0x08, 67, "DEL"}, {0x2e, 112, "FORWARD_DEL"},
    {0x24, 122, "MOVE_HOME"}, {0x23, 123, "MOVE_END"}, {0x2d, 124, "INSERT"}, {0x21, 92, "PAGE_UP"}, {0x22, 93, "PAGE_DOWN"},
    {0xa0, 59, "SHIFT_LEFT"}, {0xa1, 60, "SHIFT_RIGHT"}, {0xa2, 113, "CTRL_LEFT"}, {0xa3, 114, "CTRL_RIGHT"},
    {0xa4, 57, "ALT_LEFT"}, {0xa5, 58, "ALT_RIGHT"}, {0x5b, 117, "META_LEFT"}, {0x5c, 118, "META_RIGHT"},
    {0x14, 115, "CAPS_LOCK"}, {0x90, 143, "NUM_LOCK"}, {0x91, 116, "SCROLL_LOCK"},
    {0xbc, 55, "COMMA"}, {0xbe, 56, "PERIOD"}, {0xbd, 69, "MINUS"}, {0xbb, 70, "EQUALS"}, {0xdb, 71, "LEFT_BRACKET"},
    {0xdd, 72, "RIGHT_BRACKET"}, {0xdc, 73, "BACKSLASH"}, {0xba, 74, "SEMICOLON"}, {0xde, 75, "APOSTROPHE"},
    {0xbf, 76, "SLASH"}, {0xc0, 68, "GRAVE"},
    {0x6f, 154, "NUMPAD_DIVIDE"}, {0x6a, 155, "NUMPAD_MULTIPLY"}, {0x6d, 156, "NUMPAD_SUBTRACT"}, {0x6b, 157, "NUMPAD_ADD"},
    {0x6e, 158, "NUMPAD_DOT"}, {0xb3, 85, "MEDIA_PLAY_PAUSE"}, {0xb2, 86, "MEDIA_STOP"}, {0xb0, 87, "MEDIA_NEXT"},
    {0xb1, 88, "MEDIA_PREVIOUS"}, {0xaf, 24, "VOLUME_UP"}, {0xae, 25, "VOLUME_DOWN"},
};

// 0 (KEYCODE_UNKNOWN) for a key Android has none for.
constexpr int key_code_for_virtual_key(int vk) {
    if (vk >= 'A' && vk <= 'Z') return 29 + (vk - 'A');
    if (vk >= '0' && vk <= '9') return 7 + (vk - '0');
    if (vk >= 0x60 && vk <= 0x69) return 144 + (vk - 0x60);  // numpad digits
    if (vk >= 0x70 && vk <= 0x7b) return 131 + (vk - 0x70);  // F1..F12
    for (const KeyName& k : kKeyNames)
        if (k.virtual_key == vk) return k.key_code;
    return 0;
}

// The code of a KEYCODE_ name without its prefix ("A", "ENTER"), or -1.
inline int key_code_by_name(const std::string& name) {
    if (name.size() == 1 && name[0] >= 'A' && name[0] <= 'Z') return 29 + (name[0] - 'A');
    if (name.size() == 1 && name[0] >= '0' && name[0] <= '9') return 7 + (name[0] - '0');
    for (const KeyName& k : kKeyNames)
        if (name == k.name) return k.key_code;
    // The short names desktop users expect.
    struct Alias { const char* name; int code; };
    static constexpr Alias aliases[] = {{"UP", 19}, {"DOWN", 20}, {"LEFT", 21}, {"RIGHT", 22}, {"BACKSPACE", 67}, {"DELETE", 112}, {"END", 123}};
    for (const Alias& a : aliases)
        if (name == a.name) return a.code;
    return -1;
}

// KeyEvent.META_* of the held modifier keys.
constexpr int kMetaShift = 0x1 | 0x40, kMetaAlt = 0x2 | 0x10, kMetaCtrl = 0x1000 | 0x2000, kMetaCapsLock = 0x100000;

}  // namespace axrb::hle
