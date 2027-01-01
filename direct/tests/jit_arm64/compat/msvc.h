// The C runtime calls direct/tests/jit_block_jumps.cpp makes, for Linux and
// macOS. Its child processes run under $JIT_EMULATOR, if that is set, as the
// test itself does.
#pragma once
#if defined(__cplusplus) && !defined(_WIN32)

#include <cstdio>
#include <cstdlib>
#include <string>

// An empty value removes the variable, as on Windows.
inline int _putenv_s(const char* name, const char* value) { return *value ? setenv(name, value, 1) : unsetenv(name); }

// (cmd.exe wants the whole command in quotes of its own.)
inline FILE* _popen(const char* command, const char* mode) {
    std::string text = command;
    if (text.size() > 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
    const char* emulator = std::getenv("JIT_EMULATOR");
    return popen((emulator ? std::string(emulator) + " " + text : text).c_str(), mode);
}
inline int _pclose(FILE* pipe) { return pclose(pipe); }

#endif
