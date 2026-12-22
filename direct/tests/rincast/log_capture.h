#pragma once
// The backend's log (log.h) in tests: printed, and kept for them to look at.

#include <string>
#include <vector>

std::vector<std::string> log_lines();
// The last line with `text` in it; empty: none.
std::string last_line_with(const std::string& text);
void clear_log();
