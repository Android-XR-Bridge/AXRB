#pragma once
// Questions of apps that have no window of their own (a headset's): the
// dialogs they open, asked in a window of the PC's desktop.

#include <cstdint>
#include <string>
#include <vector>

namespace axrb::hle {

struct Question {
    std::string caption, title, text;
    std::vector<std::string> answers;  // none: it is only read, and closed
    bool cancelable = false;
};

// Asks on a thread of its own and returns. `answered(id, index)` runs on that
// thread, with -1 for a question that was closed without an answer. It does
// not run after question_close.
void question_ask(int64_t id, const Question& question, void (*answered)(int64_t id, int index));
void question_close(int64_t id);

}  // namespace axrb::hle
