#include "question.h"

#include "../log.h"

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace axrb::hle {
namespace {

constexpr int kFirstAnswer = 1000;  // above the ids of Windows' own buttons

struct Asked {
    std::atomic<bool> closed{false};
};
std::mutex g_lock;
std::map<int64_t, std::shared_ptr<Asked>> g_asked;

std::wstring wide(const std::string& s) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

HRESULT CALLBACK on_event(HWND window, UINT message, WPARAM, LPARAM, LONG_PTR data) {
    if (message == TDN_CREATED) {
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        // Windows may refuse the focus to a process in the background: then it asks for it.
        if (!SetForegroundWindow(window)) FlashWindow(window, TRUE);
    } else if (message == TDN_TIMER && reinterpret_cast<Asked*>(data)->closed) {
        EndDialog(window, IDABORT);
    }
    return S_OK;
}

int ask(const Question& q, Asked& asked) {
    // Version 6 of the library, by the program's manifest.
    using Indirect = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
    static const auto indirect = reinterpret_cast<Indirect>(GetProcAddress(LoadLibraryW(L"comctl32.dll"), "TaskDialogIndirect"));
    if (!indirect) {
        LOGE("dialog", "Windows has no task dialogs here");
        return -1;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const std::wstring caption = wide(q.caption), title = wide(q.title), text = wide(q.text);
    std::vector<std::wstring> labels;
    size_t longest = 0;
    for (const std::string& a : q.answers) {
        // A line break would start a link's second, smaller line.
        labels.push_back(wide(a));
        for (wchar_t& c : labels.back())
            if (c == L'\n') c = L' ';
        longest = std::max(longest, labels.back().size());
    }
    std::vector<TASKDIALOG_BUTTON> buttons;
    for (size_t i = 0; i < labels.size(); ++i) buttons.push_back({kFirstAnswer + static_cast<int>(i), labels[i].c_str()});
    TASKDIALOGCONFIG config{sizeof config};
    config.dwFlags = TDF_CALLBACK_TIMER | TDF_SIZE_TO_CONTENT;
    if (q.cancelable || labels.empty()) config.dwFlags |= TDF_ALLOW_DIALOG_CANCELLATION;
    if (labels.size() > 3 || longest > 30) config.dwFlags |= TDF_USE_COMMAND_LINKS_NO_ICON;
    if (labels.empty()) config.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    config.pszWindowTitle = caption.c_str();
    config.pszMainInstruction = title.empty() ? nullptr : title.c_str();
    config.pszContent = text.empty() ? nullptr : text.c_str();
    config.cButtons = static_cast<UINT>(buttons.size());
    config.pButtons = buttons.empty() ? nullptr : buttons.data();
    config.pfCallback = on_event;
    config.lpCallbackData = reinterpret_cast<LONG_PTR>(&asked);
    int pressed = 0;
    const HRESULT result = indirect(&config, &pressed, nullptr, nullptr);
    if (FAILED(result)) LOGE("dialog", "cannot show the dialog (0x%08lx)", static_cast<unsigned long>(result));
    return pressed >= kFirstAnswer ? pressed - kFirstAnswer : -1;
}

}  // namespace

void question_ask(int64_t id, const Question& question, void (*answered)(int64_t, int)) {
    auto asked = std::make_shared<Asked>();
    {
        std::lock_guard<std::mutex> held(g_lock);
        g_asked[id] = asked;
    }
    std::thread([id, question, answered, asked] {
        const int answer = ask(question, *asked);
        {
            std::lock_guard<std::mutex> held(g_lock);
            if (asked->closed) return;
            g_asked.erase(id);
        }
        answered(id, answer);
    }).detach();
}

void question_close(int64_t id) {
    std::lock_guard<std::mutex> held(g_lock);
    auto it = g_asked.find(id);
    if (it == g_asked.end()) return;
    it->second->closed = true;
    g_asked.erase(it);
}

}  // namespace axrb::hle
