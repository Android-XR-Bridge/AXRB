// Questions of apps without a window (question.h) on macOS: an NSAlert's
// window, shown beside everything else instead of holding up the process, so
// that several can be open and the app can take one back.

#include "question.h"

#include "../log.h"

#import <AppKit/AppKit.h>

#include <map>
#include <mutex>

namespace {

struct Asked {
    NSAlert* alert = nil;
    id target = nil;  // buttons do not keep theirs
    void (*answered)(int64_t, int) = nullptr;
};

std::mutex g_lock;  // the numbers of the open questions, for any thread
std::map<int64_t, bool> g_open;

// The main thread's.
std::map<int64_t, Asked>& asked() {
    static auto* all = new std::map<int64_t, Asked>();
    return *all;
}

bool still_open(int64_t id, bool take) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = g_open.find(id);
    if (it == g_open.end()) return false;
    if (take) g_open.erase(it);
    return true;
}

void take_away(int64_t id) {
    const auto it = asked().find(id);
    if (it == asked().end()) return;
    [it->second.alert.window orderOut:nil];
    asked().erase(it);
}

NSString* string_of(const std::string& utf8) {
    NSString* text = [NSString stringWithUTF8String:utf8.c_str()];
    return text ? text : @"";
}

}  // namespace

@interface AXRBAnswer : NSObject
@property(nonatomic) int64_t question;
- (void)answer:(NSButton*)button;
@end

@implementation AXRBAnswer
- (void)answer:(NSButton*)button {
    const int64_t id = self.question;
    const int index = static_cast<int>(button.tag);
    const auto it = asked().find(id);
    if (it == asked().end()) return;
    void (*const answered)(int64_t, int) = it->second.answered;
    const bool open = still_open(id, true);
    take_away(id);
    if (open) answered(id, index);
}
@end

namespace axrb::hle {

void question_ask(int64_t id, const Question& question, void (*answered)(int64_t id, int index)) {
    {
        std::lock_guard<std::mutex> held(g_lock);
        g_open[id] = true;
    }
    const Question q = question;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!still_open(id, false)) return;
        if (!NSApp) {
            LOGW("dialog", "nobody to ask: %s", q.title.empty() ? q.text.c_str() : q.title.c_str());
            return;
        }
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = string_of(q.title.empty() ? q.caption : q.title);
        alert.informativeText = string_of(q.text);
        AXRBAnswer* target = [[AXRBAnswer alloc] init];
        target.question = id;
        const auto add = [&](NSString* label, int index) {
            NSButton* button = [alert addButtonWithTitle:label];
            button.tag = index;
            return button;
        };
        for (size_t i = 0; i < q.answers.size(); ++i) add(string_of(q.answers[i]), static_cast<int>(i));
        if (q.answers.empty() || q.cancelable) add(@"Close", -1).keyEquivalent = q.answers.empty() ? @"\r" : @"\e";
        [alert layout];
        // Its buttons end a modal session; there is none.
        for (NSButton* button in alert.buttons) {
            button.target = target;
            button.action = @selector(answer:);
        }
        asked()[id] = {alert, target, answered};
        alert.window.title = string_of(q.caption);
        alert.window.level = NSFloatingWindowLevel;
        [alert.window center];
        [alert.window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    });
}

void question_close(int64_t id) {
    if (!still_open(id, true)) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        take_away(id);
    });
}

}  // namespace axrb::hle
