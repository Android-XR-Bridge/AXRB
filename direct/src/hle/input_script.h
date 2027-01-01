#pragma once
// The commands of an input script (--input-script FILE, one per line, '#'
// starts a comment), for apps without a person in front of them:
//
//   tap X Y              longpress X Y        swipe X0 Y0 X1 Y1 [MS]
//   scroll X Y LINES     type TEXT            key NAME (ENTER, BACK, A, ...)
//   wait MS              resize W H           screenshot PATH.png
//   back                 close                answer TEXT
//
// `answer` presses that button of a dialog of an app without a display.
// Coordinates are display pixels. Pure parsing, tested on its own; display.cpp
// carries the commands out.

#include "keys.h"

#include <charconv>
#include <cerrno>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__)
#include <xlocale.h>
#endif

namespace axrb::hle {

struct ScriptCommand {
    enum Kind { kTap, kLongPress, kSwipe, kScroll, kType, kKey, kWait, kResize, kScreenshot, kBack, kClose, kAnswer } kind = kWait;
    std::vector<float> numbers;
    std::string text;
    int key_code = 0;
};

// Whole-token float parse. Apple's libc++ marks floating std::from_chars
// unavailable before macOS 26, so Darwin uses strtof_l in the C locale and
// still requires that the entire token is a number.
inline bool parse_script_float(std::string_view text, float& value) {
    if (text.empty()) return false;
#if defined(__APPLE__)
    if (text.front() == ' ' || text.front() == '\t' || text.front() == '\n' || text.front() == '\r' || text.front() == '+')
        return false;
    const std::string owned(text);
    char* end = nullptr;
    errno = 0;
    const float parsed = strtof_l(owned.c_str(), &end, LC_C_LOCALE);
    if (end != owned.c_str() + owned.size()) return false;
    value = parsed;
    return true;
#else
    const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc() && p == text.data() + text.size();
#endif
}

// False for a line that is no command; `empty` for one without any.
inline bool parse_script_line(const std::string& line, ScriptCommand& out, bool& empty, std::string& error) {
    std::vector<std::string> words;
    std::vector<size_t> starts;
    for (size_t i = 0; i < line.size();) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r') ++j;
        if (j > i) {
            words.push_back(line.substr(i, j - i));
            starts.push_back(i);
        }
        i = j;
    }
    empty = words.empty() || words[0][0] == '#';
    if (empty) return true;
    struct Form {
        const char* name;
        ScriptCommand::Kind kind;
        size_t least, most;  // numbers
        bool text;
    };
    static constexpr Form forms[] = {
        {"tap", ScriptCommand::kTap, 2, 2, false},        {"longpress", ScriptCommand::kLongPress, 2, 2, false},
        {"swipe", ScriptCommand::kSwipe, 4, 5, false},    {"scroll", ScriptCommand::kScroll, 3, 3, false},
        {"type", ScriptCommand::kType, 0, 0, true},       {"key", ScriptCommand::kKey, 0, 0, true},
        {"wait", ScriptCommand::kWait, 1, 1, false},      {"resize", ScriptCommand::kResize, 2, 2, false},
        {"screenshot", ScriptCommand::kScreenshot, 0, 0, true},
        {"answer", ScriptCommand::kAnswer, 0, 0, true},
        {"back", ScriptCommand::kBack, 0, 0, false},      {"close", ScriptCommand::kClose, 0, 0, false},
    };
    for (const Form& form : forms) {
        if (words[0] != form.name) continue;
        ScriptCommand c;
        c.kind = form.kind;
        if (form.text) {
            if (words.size() < 2) {
                error = words[0] + " needs an argument";
                return false;
            }
            c.text = line.substr(starts[1]);
            while (!c.text.empty() && (c.text.back() == '\r' || (form.kind != ScriptCommand::kType && c.text.back() == ' '))) c.text.pop_back();
            if (form.kind == ScriptCommand::kKey) {
                c.key_code = key_code_by_name(c.text);
                if (c.key_code < 0) {
                    error = "unknown key " + c.text;
                    return false;
                }
            }
        } else {
            for (size_t i = 1; i < words.size(); ++i) {
                float value = 0;
                if (!parse_script_float(words[i], value)) {
                    error = "not a number: " + words[i];
                    return false;
                }
                c.numbers.push_back(value);
            }
            if (c.numbers.size() < form.least || c.numbers.size() > form.most) {
                error = words[0] + " takes " + std::to_string(form.least) + " number(s)";
                return false;
            }
            if (form.kind == ScriptCommand::kWait && c.numbers[0] < 0) {
                error = "cannot wait " + words[1] + " ms";
                return false;
            }
        }
        out = std::move(c);
        return true;
    }
    error = "unknown command " + words[0];
    return false;
}

}  // namespace axrb::hle
