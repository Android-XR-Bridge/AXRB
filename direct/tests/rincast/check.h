#pragma once
// The tests' only tool: a check that tells where it failed and goes on.

#include <cstdio>

inline int g_failed = 0, g_checked = 0;
// What was printed is there after a crash too.
inline const int g_unbuffered = std::setvbuf(stdout, nullptr, _IONBF, 0);

#define CHECK(...)                                                          \
    do {                                                                    \
        ++g_checked;                                                        \
        if (!(__VA_ARGS__)) {                                               \
            ++g_failed;                                                     \
            std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
            std::fflush(stdout);                                            \
        }                                                                   \
    } while (0)

inline int checks_done(const char* what) {
    std::printf("%s: %d checks, %d failed\n", what, g_checked, g_failed);
    return g_failed ? 1 : 0;
}
