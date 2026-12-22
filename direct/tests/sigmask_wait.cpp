// The signal mask and deadline rules of ppoll, pselect6 and epoll_pwait
// (src/sigmask_wait.h), without the kernel around them.
#include "sigmask_wait.h"

#include <atomic>
#include <cstdio>
#include <limits>

namespace {

struct Thread {
    uint64_t sigmask = 0;
    std::atomic<uint64_t> pending{0};
    bool restore_sigmask = false;
    uint64_t saved_sigmask = 0;
};

constexpr int64_t kInterrupted = -4;  // -EINTR
constexpr uint64_t bit(int signal) { return 1ull << (signal - 1); }
constexpr int kUsr1 = 10, kUsr2 = 12, kChld = 17, kRt = 64;

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

// What signals.cpp's push_frame and sigreturn do with the mask.
void run_handler(Thread& t, int signal) {
    const uint64_t in_frame = t.restore_sigmask ? t.saved_sigmask : t.sigmask;
    t.restore_sigmask = false;
    t.pending.fetch_and(~bit(signal));
    t.sigmask |= bit(signal);  // the handler's own mask
    t.sigmask = in_frame;      // sigreturn
}

}  // namespace

int main() {
    using axrb::TemporarySigmask;
    const auto always = [](int) { return true; };
    const auto never = [](int) { return false; };

    {  // No mask argument: nothing changes, whatever the result.
        Thread t;
        t.sigmask = bit(kUsr1);
        t.pending = bit(kUsr2);
        TemporarySigmask<Thread> temporary(t);
        check(temporary.finish(kInterrupted, kInterrupted, always) == kInterrupted, "result passes through");
        check(t.sigmask == bit(kUsr1) && !t.restore_sigmask, "no mask argument leaves the thread alone");
    }
    {  // A wait that was not interrupted gets the caller's mask back.
        Thread t;
        t.sigmask = bit(kUsr1);
        TemporarySigmask<Thread> temporary(t);
        temporary.install(bit(kUsr2));
        check(t.sigmask == bit(kUsr2), "the temporary mask is installed");
        check(temporary.finish(3, kInterrupted, always) == 3, "ready count passes through");
        check(t.sigmask == bit(kUsr1) && !t.restore_sigmask, "mask restored after success");
    }
    {  // Errors (EFAULT, EINVAL, EBADF) restore too, with a signal pending.
        Thread t;
        t.sigmask = bit(kUsr1);
        t.pending = bit(kUsr1);
        TemporarySigmask<Thread> temporary(t);
        temporary.install(0);
        check(temporary.finish(-14, kInterrupted, always) == -14, "error passes through");
        check(t.sigmask == bit(kUsr1) && !t.restore_sigmask, "mask restored after an error");
    }
    {  // SIGKILL and SIGSTOP cannot be blocked.
        Thread t;
        TemporarySigmask<Thread> temporary(t);
        temporary.install(~0ull);
        check(t.sigmask == (~0ull & ~(bit(9) | bit(19))), "SIGKILL and SIGSTOP stay unblocked");
        temporary.finish(0, kInterrupted, always);
    }
    {  // The case the mask exists for: a signal blocked by the caller,
       // unblocked for the wait. Its handler runs under the temporary mask and
       // returns to the caller's.
        Thread t;
        t.sigmask = bit(kUsr1);
        t.pending = bit(kUsr1);
        TemporarySigmask<Thread> temporary(t);
        temporary.install(bit(kUsr2));
        check(temporary.finish(kInterrupted, kInterrupted, always) == kInterrupted, "EINTR passes through");
        check(t.sigmask == bit(kUsr2), "the temporary mask stays for the handler");
        check(t.restore_sigmask && t.saved_sigmask == bit(kUsr1), "the frame is to record the caller's mask");
        check((t.pending.load() & ~t.sigmask) != 0, "the signal is deliverable");
        run_handler(t, kUsr1);
        check(t.sigmask == bit(kUsr1) && !t.restore_sigmask, "sigreturn installs the caller's mask");
    }
    {  // Only ignored signals ready: no frame will be pushed, so the mask must
       // not be left for one to restore.
        Thread t;
        t.sigmask = bit(kChld);
        t.pending = bit(kChld);
        TemporarySigmask<Thread> temporary(t);
        temporary.install(0);
        check(temporary.finish(kInterrupted, kInterrupted, never) == kInterrupted, "EINTR passes through (ignored signal)");
        check(t.sigmask == bit(kChld) && !t.restore_sigmask, "mask restored when nothing will be delivered");
    }
    {  // An ignored signal below a handled one: the handled one decides.
        Thread t;
        t.sigmask = bit(kChld) | bit(kRt);
        t.pending = bit(kChld) | bit(kRt);
        int asked[2] = {0, 0}, count = 0;
        TemporarySigmask<Thread> temporary(t);
        temporary.install(0);
        temporary.finish(kInterrupted, kInterrupted, [&](int signal) {
            if (count < 2) asked[count] = signal;
            ++count;
            return signal == kRt;
        });
        check(count == 2 && asked[0] == kChld && asked[1] == kRt, "ready signals are asked about by number (17, then 64)");
        check(t.restore_sigmask && t.saved_sigmask == (bit(kChld) | bit(kRt)) && t.sigmask == 0, "kept for the handled signal");
    }
    {  // A pending signal the temporary mask blocks is not a reason to keep it.
        Thread t;
        t.pending = bit(kUsr1);
        TemporarySigmask<Thread> temporary(t);
        temporary.install(bit(kUsr1));
        temporary.finish(kInterrupted, kInterrupted, always);
        check(t.sigmask == 0 && !t.restore_sigmask, "blocked pending signal does not keep the mask");
    }

    // Deadlines.
    using axrb::relative_deadline;
    constexpr int64_t maximum = std::numeric_limits<int64_t>::max();
    constexpr int64_t f = 10000000;  // ticks per second
    int64_t d = 123;
    check(relative_deadline(0, 0, 500, f, d) && d == -1, "zero timeout does not wait");
    check(relative_deadline(1, 500000000, 500, f, d) && d == 500 + 15000000, "1.5 s");
    check(relative_deadline(0, 1, 500, f, d) && d == 500, "a nanosecond below one tick ends now, not never");
    check(relative_deadline(0, 1, 0, f, d) && d == 1, "the deadline is never 0 (no deadline)");
    check(relative_deadline(maximum, 999999999, 500, f, d) && d == maximum, "a huge timeout saturates");
    check(relative_deadline(maximum / f + 1, 0, maximum - 5, f, d) && d == maximum, "now + timeout saturates");
    d = 77;
    check(!relative_deadline(-1, 0, 500, f, d), "negative seconds are invalid");
    check(!relative_deadline(0, -1, 500, f, d), "negative nanoseconds are invalid");
    check(!relative_deadline(0, 1000000000, 500, f, d), "a full second of nanoseconds is invalid");
    check(!relative_deadline(-1, 999999999, 500, f, d) && d == 77, "invalid leaves the deadline alone");

    if (failures) return 1;
    std::puts("SIGMASK_WAIT_PASS");
}
