// Reports the end of the process by a fault or an exception on macOS and Linux
// (crash.h): what it was, the host call stack, then the guest state of the
// thread if it is a guest thread.
//
// The handler is the first one installed, so it gets what neither the
// runtime's nor the JVM's handler took: each passes on what it does not know
// (faults_posix.cpp).

#include "crash.h"

#include "cpu.h"
#include "kernel.h"
#include "log.h"
#include "platform/os.h"

#include <execinfo.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <exception>
#include <string>

namespace axrb {

namespace {

std::atomic<bool> g_reporting{false};

void log_stack() {
    void* frames[48];
    const int n = backtrace(frames, 48);
    for (int i = 0; i < n; ++i) LOGE("crash", "  #%02d %s", i, os::describe_host_address(frames[i]).c_str());
}

// Not everything here may be called in a signal handler, strictly speaking.
// The process is lost anyway; an alarm ends it should the report get stuck.
void on_signal(int number, siginfo_t* info, void*) {
    signal(number, SIG_DFL);
    if (!g_reporting.exchange(true)) {
        alarm(10);
        LOGE("crash", "signal %d (%s) at address %p", number, strsignal(number), info ? info->si_addr : nullptr);
        log_stack();
        if (GuestThread* t = current_thread(); t && t->cpu) dump_thread_state(*t, "guest state at the host crash");
        log_flush();
    }
    // A fault happens again when the instruction is run again; others are sent.
    if (number == SIGABRT || !info || info->si_code <= 0) raise(number);
}

[[noreturn]] void terminated() {
    g_reporting = true;
    std::string what = "unknown";
    if (auto e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            what = std::string("std::exception: ") + x.what();
        } catch (const ThreadExit& x) {
            what = "ThreadExit(" + std::to_string(x.code) + ") outside a guest thread's run loop";
        } catch (...) {
            what = "a non-standard exception";
        }
    }
    LOGE("crash", "terminate: %s", what.c_str());
    log_stack();
    if (GuestThread* t = current_thread(); t && t->cpu) dump_thread_state(*t, "guest state at terminate");
    log_flush();
    os::exit_process(134);
}

}  // namespace

void install_crash_reporter() {
    // The first call loads libraries, which must not happen in the handler.
    void* frame;
    backtrace(&frame, 1);
    struct sigaction action {};
    action.sa_sigaction = on_signal;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    for (const int number : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP}) sigaction(number, &action, nullptr);
    std::set_terminate(terminated);
}

// The JVM has put its handlers in front. A first touch of guest memory by
// Java code is not its business, so the runtime's goes there again.
void reinstall_crash_filter() { install_fault_handler(); }

}  // namespace axrb
