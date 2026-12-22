#include "log_capture.h"

#include "log.h"

#include <cstdio>
#include <mutex>

namespace {
std::mutex g_lock;
std::vector<std::string> g_lines;
}  // namespace

namespace axrb {
void log_write(LogLevel level, const char* tag, const char* format, ...) {
    char text[2048];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    std::lock_guard<std::mutex> held(g_lock);
    g_lines.push_back(text);
    std::printf("[%s %c] %s\n", tag, "EWIDT"[static_cast<int>(level)], text);
    std::fflush(stdout);
}
}  // namespace axrb

std::vector<std::string> log_lines() {
    std::lock_guard<std::mutex> held(g_lock);
    return g_lines;
}
std::string last_line_with(const std::string& text) {
    std::lock_guard<std::mutex> held(g_lock);
    for (auto it = g_lines.rbegin(); it != g_lines.rend(); ++it)
        if (it->find(text) != std::string::npos) return *it;
    return {};
}
void clear_log() {
    std::lock_guard<std::mutex> held(g_lock);
    g_lines.clear();
}
