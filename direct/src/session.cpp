#include "session.h"

#include "code_store.h"
#include "log.h"

#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#endif

#include <atomic>
#include <thread>

namespace axrb {

os::Event session_stop_event() {
#ifdef _WIN32
    static HANDLE event = [] {
        wchar_t name[256];
        DWORD n = GetEnvironmentVariableW(L"AXRB_DIRECT_STOP_EVENT", name, static_cast<DWORD>(std::size(name)));
        return CreateEventW(nullptr, TRUE, FALSE, n && n < std::size(name) ? name : nullptr);
    }();
#else
    static os::Event event = os::event_create(true);
#endif
    return event;
}

bool session_stop_requested() {
    os::Event event = session_stop_event();
    return event && os::event_wait(event, 0);
}

void request_session_end(const char* why) {
    static std::atomic<bool> requested{false};
    if (os::Event event = session_stop_event()) os::event_set(event);
    if (requested.exchange(true)) return;
    LOGI("app", "ending the session (%s)", why);
    code_store_ended();
    // The activity finishes on its main thread and the process exits when
    // ActivityThread.main returns; a game that hangs on the way is cut off.
    std::thread([] {
        os::sleep_ms(20000);
        LOGW("app", "the application did not finish within 20 s; terminating");
        log_flush();
        os::exit_process(0);
    }).detach();
}

void session_watch_signals() {
#ifndef _WIN32
    // Blocked everywhere (threads inherit the mask) and waited for by one
    // thread. The Java VM leaves them alone with -Xrs.
    sigset_t set;
    sigemptyset(&set);
    for (int signal : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&set, signal);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    std::thread([set] {
        os::set_this_thread_name("AXRB signals");
        for (int count = 0;; ++count) {
            int signal = 0;
            if (sigwait(&set, &signal) != 0) continue;
            if (count) os::exit_process(128 + signal);  // asked twice: now
            request_session_end(signal == SIGINT ? "interrupted" : signal == SIGHUP ? "terminal closed" : "stop requested");
        }
    }).detach();
#endif
}

}  // namespace axrb
