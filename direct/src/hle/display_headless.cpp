// A host without a desktop (display_desktop.h): Linux, where the port is
// tested. Apps run with the headless display, whose pictures are screenshots.

#include "display_desktop.h"
#include "question.h"

#include "../log.h"
#include "../platform/os.h"
#include "../window.h"

namespace axrb {

void* host_window_for(uint64_t, int32_t, int32_t) { return nullptr; }

namespace hle {

void display_wait_for_thread(os::Thread thread) { os::thread_wait(thread); }

void desktop_fit(DisplayOptions&) {}
bool desktop_open(const std::string&, int*, std::string& error) {
    error = "this build has no windows; use --display headless";
    return false;
}
bool desktop_is_open() { return false; }
bool desktop_is_minimized() { return false; }
void desktop_show(bool) {}
void desktop_resize(int, int) {}
void desktop_set_title(const std::string&) {}
void desktop_set_icon(const std::vector<uint32_t>&, int, int) {}
void desktop_repaint(const Rect*) {}
void desktop_update_overlay() {}
void desktop_close() {}
void* desktop_layer_open(const Rect&) { return nullptr; }
void desktop_layer_place(void*, const Rect&, bool, bool) {}
void desktop_layer_close(void*) {}
bool desktop_capture(void*, std::vector<uint32_t>&, int&, int&) { return false; }
void desktop_show_keyboard(const TextEntry&, bool) {}
void desktop_hide_keyboard() {}

void question_ask(int64_t, const Question& question, void (*)(int64_t, int)) {
    LOGW("dialog", "nobody to ask: %s", question.title.empty() ? question.text.c_str() : question.title.c_str());
}
void question_close(int64_t) {}

}  // namespace hle
}  // namespace axrb
