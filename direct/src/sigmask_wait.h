#pragma once

// The pieces ppoll, pselect6 and epoll_pwait share: the signal mask a wait
// runs under, and the deadline of a relative timeout. Free of the kernel's
// headers so they can be tested alone (tests/sigmask_wait.cpp).

#include "time_math.h"

#include <cstdint>

namespace axrb {

// The only sigset_t size the arm64 kernel ABI has.
constexpr uint64_t kSigsetBytes = 8;
// SIGKILL (9) and SIGSTOP (19) cannot be blocked.
constexpr uint64_t kUnblockableSignals = (1ull << 8) | (1ull << 18);

// The dispositions of rt_sigaction that are not a handler's address.
constexpr uint64_t kSignalDefault = 0;  // SIG_DFL
constexpr uint64_t kSignalIgnore = 1;   // SIG_IGN

// The signals whose default action is to be ignored: SIGCHLD (17), SIGCONT
// (18), SIGURG (23) and SIGWINCH (28). Every other default ends the process
// (stopping is not implemented).
constexpr bool ignored_by_default(int signal) { return signal == 17 || signal == 18 || signal == 23 || signal == 28; }

// Whether delivering `signal` under the disposition `handler` runs a handler
// or ends the process, i.e. the signal is not dropped as ignored. The one
// rule of deliver_signals, rt_sigsuspend and the waits below.
constexpr bool signal_delivers(uint64_t handler, int signal) {
    if (handler == kSignalIgnore) return false;
    if (handler == kSignalDefault) return !ignored_by_default(signal);
    return true;
}

// A wait under a temporary signal mask. Like Linux, the caller's mask comes
// back when the wait ends, except when a signal interrupted it and a handler
// is about to run: the handler must run under the temporary mask (the signal
// may be blocked in the caller's), so the mask stays and the thread is marked
// for the handler's frame to record the caller's mask (saved_sigmask,
// restore_sigmask), which sigreturn then installs.
//
// Thread needs sigmask, saved_sigmask, restore_sigmask and an atomic pending.
template <class Thread>
class TemporarySigmask {
public:
    explicit TemporarySigmask(Thread& thread) : thread_(thread), old_(thread.sigmask) {}
    TemporarySigmask(const TemporarySigmask&) = delete;
    TemporarySigmask& operator=(const TemporarySigmask&) = delete;

    void install(uint64_t mask) {
        thread_.sigmask = mask & ~kUnblockableSignals;
        installed_ = true;
    }

    // Ends the wait that returned `result`; `interrupted` is its value for a
    // signal's interruption (-EINTR). `delivers(signal)` tells whether
    // delivering the signal (1-based) pushes a handler frame or ends the
    // process; an ignored signal does neither, and with only such signals
    // ready nothing would ever restore the mask, so it is restored here.
    template <class Delivers>
    int64_t finish(int64_t result, int64_t interrupted, Delivers&& delivers) {
        if (!installed_) return result;
        installed_ = false;
        if (result == interrupted) {
            for (uint64_t ready = thread_.pending.load() & ~thread_.sigmask; ready; ready &= ready - 1) {
                int signal = 1;
                for (uint64_t bit = ready & (~ready + 1); bit > 1; bit >>= 1) ++signal;
                if (!delivers(signal)) continue;
                thread_.saved_sigmask = old_;
                thread_.restore_sigmask = true;
                return result;
            }
        }
        thread_.sigmask = old_;
        return result;
    }

private:
    Thread& thread_;
    uint64_t old_;
    bool installed_ = false;
};

// The deadline of a relative timespec timeout for block_until: -1 for a zero
// timeout (do not wait), otherwise the tick it ends at (saturating; never 0,
// which means no deadline). False for a timespec Linux rejects with EINVAL.
inline bool relative_deadline(int64_t seconds, int64_t nanoseconds, int64_t now, int64_t ticks_per_second, int64_t& deadline) {
    if (seconds < 0 || nanoseconds < 0 || nanoseconds >= 1000000000) return false;
    if (seconds == 0 && nanoseconds == 0) {
        deadline = -1;
        return true;
    }
    const int64_t ticks = add_time(scale_time(seconds, ticks_per_second, 1), scale_time(nanoseconds, ticks_per_second, 1000000000));
    deadline = add_time(now, ticks);
    if (deadline <= 0) deadline = 1;
    return true;
}

}  // namespace axrb
