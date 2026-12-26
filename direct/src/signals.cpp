#include "cpu.h"
#include "kernel.h"
#include "log.h"
#include "memory.h"
#include "sigmask_wait.h"


#include <bit>
#include <cstring>

namespace axrb {
using namespace linux_abi;

namespace {

constexpr uint64_t bit(int signal) { return 1ull << (signal - 1); }
constexpr uint64_t kUnblockable = bit(SIGKILL_) | bit(SIGSTOP_);

// arm64 signal frame (arch/arm64/kernel/signal.c, uapi/asm/sigcontext.h).
constexpr uint64_t kUcontextOffset = 128;            // after siginfo
constexpr uint64_t kUcStack = 16;                    // within ucontext
constexpr uint64_t kUcSigmask = 40;
constexpr uint64_t kUcMcontext = 176;                // sigcontext, 16-aligned
constexpr uint64_t kScFaultAddress = 0;
constexpr uint64_t kScRegs = 8;
constexpr uint64_t kScSp = 256;
constexpr uint64_t kScPc = 264;
constexpr uint64_t kScPstate = 272;
constexpr uint64_t kScReserved = 288;
constexpr uint32_t kFpsimdMagic = 0x46508001;
constexpr uint32_t kFpsimdSize = 528;
constexpr uint64_t kFrameSize = kUcontextOffset + kUcMcontext + kScReserved + 4096;  // 4688
constexpr uint64_t kFrameRecord = (kFrameSize + 15) & ~15ull;
constexpr uint64_t kFrameTotal = kFrameRecord + 16;

// sigmask_wait.h states the rule on what is ignored in plain numbers.
static_assert(kSignalDefault == SIG_DFL_ && kSignalIgnore == SIG_IGN_);
static_assert(ignored_by_default(SIGCHLD_) && ignored_by_default(SIGCONT_) && ignored_by_default(SIGURG_) &&
              ignored_by_default(SIGWINCH_));
static_assert(kUnblockable == kUnblockableSignals);

uint64_t sigreturn_trampoline() {
    static uint64_t address = [] {
        // mov x8, #139 ; svc #0  -- for handlers installed without SA_RESTORER
        int64_t at = address_space().mmap(0, kPageSize, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_, nullptr, 0,
                                          "[sigreturn]");
        address_space().populate(static_cast<uint64_t>(at), kPageSize);
        uint32_t code[2] = {0xd2801168u, 0xd4000001u};
        std::memcpy(reinterpret_cast<void*>(at), code, sizeof code);
        address_space().mprotect(static_cast<uint64_t>(at), kPageSize, PROT_READ_ | PROT_EXEC_);
        return static_cast<uint64_t>(at);
    }();
    return address;
}

[[noreturn]] void die_of(GuestThread& thread, int signal, const ksiginfo& info) {
    crashing();
    static const char* names[] = {"?", "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS",
                                  "SIGFPE", "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM"};
    char why[160];
    std::snprintf(why, sizeof why, "fatal signal %d (%s), code %d, fault addr %llx", signal,
                  signal < 16 ? names[signal] : "?", info.si_code, (unsigned long long)info.fields.fault.addr);
    dump_thread_state(thread, why);
    log_flush();
    process().exiting = true;
    os::exit_process(128 + signal);
}

// The handler set_crash_handler gave the process, 0 without one.
uint64_t g_crash_handler = 0;

// Whether a signal without a handler of the app's own ends the process: the
// crash handler does nothing else, and is not run for it, so that the report
// shows the thread as the signal found it.
bool ends_process(uint64_t handler) { return handler == SIG_DFL_ || handler == g_crash_handler; }

// Whether to log one more fault at `pc`. An app may handle thousands of them (a
// garbage collector's write barrier, null checks), so with a crash handler set
// each place is logged ten times and then at every power of two. Places that
// share a slot share its count, which bounds the whole.
bool log_fault(uint64_t pc, uint32_t& count) {
    if (!g_crash_handler) return true;
    static std::atomic<uint32_t> counts[256];
    count = counts[(pc * 0x9e3779b97f4a7c15ull) >> 56].fetch_add(1, std::memory_order_relaxed) + 1;
    return count <= 10 || std::has_single_bit(count);
}

// Pushes a frame for `signal` onto the thread's stack and points it at the
// handler. The cpu context is the state to resume when the handler returns.
void push_frame(GuestThread& thread, int signal, const ksiginfo& info, const ksigaction& action) {
    CpuContext c;
    save_context(thread, c);
    uint64_t sp = c.sp;
    bool on_altstack = thread.altstack.ss_flags != SS_DISABLE_ && sp > thread.altstack.ss_sp &&
                       sp <= thread.altstack.ss_sp + thread.altstack.ss_size;
    if ((action.flags & SA_ONSTACK_) && thread.altstack.ss_flags != SS_DISABLE_ && !on_altstack)
        sp = thread.altstack.ss_sp + thread.altstack.ss_size;
    uint64_t frame = (sp - kFrameTotal) & ~15ull;
    address_space().populate(frame, kFrameTotal);
    std::vector<uint8_t> bytes(kFrameTotal, 0);
    std::memcpy(bytes.data(), &info, sizeof info);
    uint8_t* uc = bytes.data() + kUcontextOffset;
    kstack_t stack = thread.altstack;
    if (on_altstack) stack.ss_flags |= SS_ONSTACK_;
    std::memcpy(uc + kUcStack, &stack, sizeof stack);
    uint64_t saved_mask = thread.restore_sigmask ? thread.saved_sigmask : thread.sigmask;
    thread.restore_sigmask = false;
    std::memcpy(uc + kUcSigmask, &saved_mask, 8);
    uint8_t* mc = uc + kUcMcontext;
    uint64_t fault = (signal == SIGSEGV_ || signal == SIGBUS_ || signal == SIGILL_ || signal == SIGTRAP_) ? info.fields.fault.addr : 0;
    std::memcpy(mc + kScFaultAddress, &fault, 8);
    std::memcpy(mc + kScRegs, c.x, sizeof c.x);
    std::memcpy(mc + kScSp, &c.sp, 8);
    std::memcpy(mc + kScPc, &c.pc, 8);
    uint64_t pstate = c.pstate;
    std::memcpy(mc + kScPstate, &pstate, 8);
    uint8_t* fp = mc + kScReserved;
    std::memcpy(fp, &kFpsimdMagic, 4);
    std::memcpy(fp + 4, &kFpsimdSize, 4);
    std::memcpy(fp + 8, &c.fpsr, 4);
    std::memcpy(fp + 12, &c.fpcr, 4);
    std::memcpy(fp + 16, c.v, 512);
    // A terminating null record follows (already zero).
    uint64_t record[2] = {c.x[29], c.pc};
    std::memcpy(bytes.data() + kFrameRecord, record, 16);
    if (!guest_write(frame, bytes.data(), bytes.size())) {
        LOGE("signal", "cannot write a signal frame at %llx (sp %llx)", (unsigned long long)frame, (unsigned long long)sp);
        die_of(thread, SIGSEGV_, info);
    }
    set_reg(thread, 0, static_cast<uint64_t>(signal));
    set_reg(thread, 1, frame);
    set_reg(thread, 2, frame + kUcontextOffset);
    set_reg(thread, 29, frame + kFrameRecord);
    set_reg(thread, 30, (action.flags & SA_RESTORER_) && action.restorer ? action.restorer : sigreturn_trampoline());
    set_sp(thread, frame);
    set_pc(thread, action.handler);
    uint64_t mask = thread.sigmask | action.mask;
    if (!(action.flags & SA_NODEFER_)) mask |= bit(signal);
    thread.sigmask = mask & ~kUnblockable;
    TRACE("signal", "thread %d: signal %d -> handler %s", thread.tid, signal, describe_address(action.handler).c_str());
}

ksigaction action_for(int signal) {
    std::lock_guard<std::mutex> held(process().sigaction_lock);
    ksigaction action = process().actions[signal];
    if ((action.flags & SA_RESETHAND_) && action.handler > SIG_IGN_) {
        process().actions[signal].handler = SIG_DFL_;
        process().actions[signal].flags &= ~SA_SIGINFO_;
    }
    return action;
}

// Sends `signal` to the thread `tid` (signal 0 with `probe`: only whether it
// exists). The caller itself needs no lookup. Another thread is signalled with
// the thread table locked: a thread leaves the table (finish_thread) before
// its translator, its event and its record go, so the target lasts until it
// has been kicked. Lock order: threads_lock, then the target's signal_lock
// (a leaf: nothing is taken under it); nothing takes threads_lock under either.
int64_t send_signal_to(GuestThread& self, int tid, int signal, const ksiginfo& info, bool probe) {
    if (tid == self.tid) return probe && !signal ? 0 : send_signal(self, signal, info);
    std::lock_guard<std::mutex> held(process().threads_lock);
    auto it = process().threads.find(tid);
    if (it == process().threads.end()) return -ESRCH_;
    if (probe && !signal) return 0;
    return send_signal(*it->second, signal, info);
}

// The signals that belong to the process (signal_process). Lock order:
// threads_lock, then this one, then a thread's signal_lock.
struct ProcessSignals {
    std::atomic<bool> used{false};
    std::mutex lock;
    std::deque<ksiginfo> info;
    std::atomic<uint64_t> pending{0};
    std::map<int, uint64_t> waited;  // what each thread in rt_sigtimedwait waits for
} g_process_signals;

// Gives each of them to the first thread that can take it.
void hand_out_process_signals() {
    ProcessSignals& p = g_process_signals;
    std::lock_guard<std::mutex> threads(process().threads_lock);  // until the targets have been kicked
    std::lock_guard<std::mutex> held(p.lock);
    uint64_t left = 0;
    for (auto it = p.info.begin(); it != p.info.end();) {
        const uint64_t signal = bit(it->si_signo);
        GuestThread* target = nullptr;
        for (auto& [tid, thread] : process().threads) {
            const auto waits = p.waited.find(tid);
            const bool waited = waits != p.waited.end() && (waits->second & signal);
            if (!waited && (thread->sigmask & signal)) continue;
            if (waited) p.waited.erase(waits);  // one signal ends its wait
            target = thread;
            break;
        }
        if (!target) {
            left |= signal;
            ++it;
        } else {
            send_signal(*target, it->si_signo, *it);
            it = p.info.erase(it);
        }
    }
    p.pending = left;
}

// The caller of rt_sigtimedwait waits for `set` (0: not any more).
void wait_for_process_signals(GuestThread& thread, uint64_t set) {
    ProcessSignals& p = g_process_signals;
    if (!p.used) return;
    {
        std::lock_guard<std::mutex> held(p.lock);
        if (set) p.waited[thread.tid] = set;
        else p.waited.erase(thread.tid);
    }
    if (p.pending & set) hand_out_process_signals();
}

}  // namespace

bool restarts_after_signal(GuestThread& thread, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a3) {
    int timeout = SO_RCVTIMEO_;
    switch (nr) {
        case 98:  // futex
            if (((a1 & 0x7f) != FUTEX_WAIT_ && (a1 & 0x7f) != FUTEX_WAIT_BITSET_) || a3) return false;
            timeout = 0;
            break;
        // read, readv, accept, recvfrom, recvmsg, accept4, recvmmsg
        case 63: case 65: case 202: case 207: case 212: case 242: case 243: break;
        // write, writev, sendto, sendmsg, sendmmsg
        case 64: case 66: case 206: case 211: case 269: timeout = SO_SNDTIMEO_; break;
        // connect (203) is missing: made again, it would find the socket busy
        // connecting instead of waiting for it. libc's function does that.
        default: return false;
    }
    if (timeout) {
        int64_t limit[2] = {};
        uint32_t size = sizeof limit;
        if (do_syscall(thread, 209 /* getsockopt */, a0, SOL_SOCKET_, static_cast<uint64_t>(timeout), reinterpret_cast<uint64_t>(limit),
                       reinterpret_cast<uint64_t>(&size), 0) == 0 && (limit[0] || limit[1]))
            return false;
    }
    // The signal that deliver_signals takes first.
    uint64_t ready;
    {
        std::lock_guard<std::mutex> held(thread.signal_lock);
        ready = thread.pending.load() & ~thread.sigmask;
    }
    if (!ready) return true;  // ignored by now
    std::lock_guard<std::mutex> held(process().sigaction_lock);
    return (process().actions[std::countr_zero(ready) + 1].flags & SA_RESTART_) != 0;
}

bool deliver_signals(GuestThread& thread) {
    for (;;) {
        int signal = 0;
        ksiginfo info{};
        {
            std::lock_guard<std::mutex> held(thread.signal_lock);
            uint64_t ready = thread.pending.load() & ~thread.sigmask;
            if (!ready) {
                // No handler runs after all (the signals a wait under a
                // temporary mask ended for are ignored by now): nothing else
                // would bring the caller's mask back.
                if (thread.restore_sigmask) {
                    thread.sigmask = thread.saved_sigmask;
                    thread.restore_sigmask = false;
                }
                return false;
            }
            signal = std::countr_zero(ready) + 1;
            bool more = false;
            bool found = false;
            for (auto it = thread.pending_info.begin(); it != thread.pending_info.end();) {
                if (it->si_signo == signal) {
                    if (!found) {
                        info = *it;
                        it = thread.pending_info.erase(it);
                        found = true;
                        continue;
                    }
                    more = true;
                }
                ++it;
            }
            if (!found) {
                info.si_signo = signal;
                info.si_code = SI_KERNEL_;
            }
            if (!more) thread.pending.fetch_and(~bit(signal));
        }
        ksigaction action = action_for(signal);
        if (!signal_delivers(action.handler, signal)) continue;
        if (ends_process(action.handler)) die_of(thread, signal, info);
        push_frame(thread, signal, info, action);
        return true;
    }
}

int64_t send_signal(GuestThread& target, int signal, const ksiginfo& info) {
    if (signal <= 0 || signal > NSIG_) return -EINVAL_;
    if (signal == SIGKILL_) {
        LOGI("signal", "SIGKILL: terminating");
        log_flush();
        os::exit_process(128 + SIGKILL_);
    }
    {
        std::lock_guard<std::mutex> held(target.signal_lock);
        bool realtime = signal >= SIGRTMIN_;
        if (realtime || !(target.pending.load() & bit(signal))) target.pending_info.push_back(info);
        target.pending.fetch_or(bit(signal));
    }
    kick_thread(target);
    return 0;
}

void use_process_signals() { g_process_signals.used = true; }

int64_t signal_process(const ksiginfo& info) {
    ProcessSignals& p = g_process_signals;
    {
        std::lock_guard<std::mutex> held(p.lock);
        if (info.si_signo < SIGRTMIN_ && (p.pending & bit(info.si_signo))) return 0;
        p.info.push_back(info);
        p.pending |= bit(info.si_signo);
    }
    // Either this sees a mask that a thread has just changed, or the thread
    // sees the signal (take_process_signals).
    std::atomic_thread_fence(std::memory_order_seq_cst);
    hand_out_process_signals();
    return 0;
}

void take_process_signals(GuestThread& thread) {
    ProcessSignals& p = g_process_signals;
    if (!p.used.load(std::memory_order_relaxed)) return;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (p.pending.load(std::memory_order_relaxed) & ~thread.sigmask) hand_out_process_signals();
}

void raise_fault(GuestThread& thread, int signal, int code, uint64_t address) {
    ksiginfo info{};
    info.si_signo = signal;
    info.si_code = code;
    info.fields.fault.addr = address;
    ksigaction action = action_for(signal);
    bool blocked = (thread.sigmask & bit(signal)) != 0;
    if (action.handler == SIG_IGN_ || ends_process(action.handler) || blocked) {
        LOGE("signal", "unhandled synchronous signal %d at %s", signal, describe_address(get_pc(thread)).c_str());
        die_of(thread, signal, info);
    }
    uint32_t count = 0;
    if (log_fault(get_pc(thread), count))
        LOGW("signal", "thread %d: signal %d (code %d, addr %llx) at %s (lr %s) -> guest handler%s", thread.tid, signal, code,
             (unsigned long long)address, describe_address(get_pc(thread)).c_str(), describe_address(get_reg(thread, 30)).c_str(),
             count > 10 ? (" (" + std::to_string(count) + " so far)").c_str() : "");
#ifdef AXRB_ARM_SERVICE_EMBEDDED
    LOGW("signal", "ARM bridge fault caller %s",describe_address(get_reg(thread,30)).c_str());
    MEMORY_BASIC_INFORMATION mbi{};VirtualQuery(reinterpret_cast<void*>(address),&mbi,sizeof mbi);
    LOGW("signal", "ARM bridge fault memory base=%p size=%llx state=%lx protection=%lx sp=%llx",mbi.BaseAddress,(unsigned long long)mbi.RegionSize,mbi.State,mbi.Protect,(unsigned long long)get_sp(thread));
#endif
    push_frame(thread, signal, info, action);
}

void set_crash_handler(uint64_t handler) {
    std::lock_guard<std::mutex> held(process().sigaction_lock);
    g_crash_handler = handler;
    for (int signal : {SIGABRT_, SIGBUS_, SIGFPE_, SIGILL_, SIGSEGV_, SIGSTKFLT_, SIGSYS_, SIGTRAP_}) {
        ksigaction& action = process().actions[signal];
        action.handler = handler;
        action.flags = SA_SIGINFO_ | SA_ONSTACK_ | SA_RESTART_;
        action.mask = ~0ull;
    }
}

void crash_handler(GuestThread& thread, int signal, uint64_t siginfo, uint64_t ucontext) {
    ksiginfo info{};
    uint8_t mc[kScReserved];
    CpuContext c;
    save_context(thread, c);
    // The report shows the thread where the signal found it, not in here. An
    // app's handler that got no siginfo has none to pass on.
    if (guest_read(siginfo, &info, sizeof info) && info.si_signo == signal && guest_read(ucontext + kUcMcontext, mc, sizeof mc)) {
        std::memcpy(c.x, mc + kScRegs, sizeof c.x);
        std::memcpy(&c.sp, mc + kScSp, 8);
        std::memcpy(&c.pc, mc + kScPc, 8);
        load_context(thread, c);
    }
    die_of(thread, signal, info);
}

// Drops the thread's ready (pending, not blocked) signals that are ignored,
// as delivering them would. True if a ready signal is left: one whose
// delivery runs a handler or ends the process.
static bool discard_ignored_signals(GuestThread& thread) {
    // The dispositions first: nothing is taken under signal_lock.
    uint64_t ignored = 0;
    {
        std::lock_guard<std::mutex> held(process().sigaction_lock);
        for (int signal = 1; signal <= NSIG_; ++signal)
            if (!signal_delivers(process().actions[signal].handler, signal)) ignored |= bit(signal);
    }
    std::lock_guard<std::mutex> held(thread.signal_lock);
    const uint64_t ready = thread.pending.load() & ~thread.sigmask;
    if (const uint64_t drop = ready & ignored) {
        for (auto it = thread.pending_info.begin(); it != thread.pending_info.end();) {
            const bool dropped = it->si_signo >= 1 && it->si_signo <= NSIG_ && (drop & bit(it->si_signo));
            it = dropped ? thread.pending_info.erase(it) : it + 1;
        }
        thread.pending.fetch_and(~drop);
    }
    return (ready & ~ignored) != 0;
}

static int64_t sigreturn(GuestThread& thread) {
    uint64_t frame = get_sp(thread);
    std::vector<uint8_t> bytes(kFrameSize);
    if (!guest_read(frame, bytes.data(), bytes.size())) {
        ksiginfo info{};
        info.si_signo = SIGSEGV_;
        die_of(thread, SIGSEGV_, info);
    }
    const uint8_t* uc = bytes.data() + kUcontextOffset;
    const uint8_t* mc = uc + kUcMcontext;
    CpuContext c;
    std::memcpy(c.x, mc + kScRegs, sizeof c.x);
    std::memcpy(&c.sp, mc + kScSp, 8);
    std::memcpy(&c.pc, mc + kScPc, 8);
    uint64_t pstate;
    std::memcpy(&pstate, mc + kScPstate, 8);
    c.pstate = static_cast<uint32_t>(pstate) & 0xf0000000u;
    const uint8_t* fp = mc + kScReserved;
    uint32_t magic;
    std::memcpy(&magic, fp, 4);
    if (magic == kFpsimdMagic) {
        std::memcpy(&c.fpsr, fp + 8, 4);
        std::memcpy(&c.fpcr, fp + 12, 4);
        std::memcpy(c.v, fp + 16, 512);
    } else {
        CpuContext now;
        save_context(thread, now);
        c.fpsr = now.fpsr;
        c.fpcr = now.fpcr;
        std::memcpy(c.v, now.v, sizeof c.v);
    }
    uint64_t mask;
    std::memcpy(&mask, uc + kUcSigmask, 8);
    thread.sigmask = mask & ~kUnblockable;
    take_process_signals(thread);
    kstack_t stack;
    std::memcpy(&stack, uc + kUcStack, sizeof stack);
    load_context(thread, c);
    return 0;
}

int64_t sys_signals(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled) {
    handled = true;
    switch (nr) {
        case 134: {  // rt_sigaction(sig, act, oact, size)
            int signal = static_cast<int>(a[0]);
            if (signal <= 0 || signal > NSIG_) return -EINVAL_;
            ksigaction old{}, next{};
            if (a[1] && !guest_read(a[1], &next, sizeof next)) return -EFAULT_;
            {
                std::lock_guard<std::mutex> held(process().sigaction_lock);
                old = process().actions[signal];
                if (a[1]) {
                    if (signal == SIGKILL_ || signal == SIGSTOP_) return -EINVAL_;
                    next.mask &= ~kUnblockable;
                    process().actions[signal] = next;
                }
            }
            if (a[1]) TRACE("signal", "sigaction(%d) handler %s flags %llx", signal, describe_address(next.handler).c_str(),
                            (unsigned long long)next.flags);
            if (a[2] && !guest_write(a[2], &old, sizeof old)) return -EFAULT_;
            return 0;
        }
        case 135: {  // rt_sigprocmask(how, set, oset, size)
            uint64_t old = t.sigmask;
            if (a[1]) {
                uint64_t set;
                if (!guest_read(a[1], &set, 8)) return -EFAULT_;
                switch (static_cast<int>(a[0])) {
                    case SIG_BLOCK_: t.sigmask |= set; break;
                    case SIG_UNBLOCK_: t.sigmask &= ~set; break;
                    case SIG_SETMASK_: t.sigmask = set; break;
                    default: return -EINVAL_;
                }
                t.sigmask &= ~kUnblockable;
                take_process_signals(t);
            }
            if (a[2] && !guest_write(a[2], &old, 8)) return -EFAULT_;
            return 0;
        }
        case 136: {  // rt_sigpending
            uint64_t pending = (t.pending.load() | g_process_signals.pending.load()) & t.sigmask;
            return guest_write(a[0], &pending, 8) ? 0 : -EFAULT_;
        }
        case 133: {  // rt_sigsuspend(mask)
            uint64_t mask;
            if (!guest_read(a[0], &mask, 8)) return -EFAULT_;
            // Only a signal whose delivery runs a handler (or ends the
            // process) ends the wait. An ignored one is consumed here, under
            // the temporary mask, and the wait goes on: left pending it would
            // end every further wait at once, and returning for it would
            // leave the temporary mask with no handler frame to restore the
            // caller's. With a handler due, the mask stays for it to run
            // under; its frame records the caller's, which sigreturn installs.
            const uint64_t old = t.sigmask;
            t.sigmask = mask & ~kUnblockable;
            take_process_signals(t);
            do {
                block_until(t, [] { return false; }, 0, "sigsuspend");
            } while (!discard_ignored_signals(t));
            t.saved_sigmask = old;
            t.restore_sigmask = true;
            return -EINTR_;
        }
        case 137: {  // rt_sigtimedwait(set, info, timeout, size)
            uint64_t set;
            if (!guest_read(a[0], &set, 8)) return -EFAULT_;
            int64_t deadline = 0;
            if (a[2]) {
                ktimespec ts;
                if (!guest_read(a[2], &ts, sizeof ts)) return -EFAULT_;
                deadline = (ts.tv_sec == 0 && ts.tv_nsec == 0) ? -1 : ticks_now() + ticks_from_timespec_relative(ts);
            }
            int got = 0;
            ksiginfo info{};
            auto take = [&] {
                std::lock_guard<std::mutex> held(t.signal_lock);
                uint64_t ready = t.pending.load() & set;
                if (!ready) return false;
                got = std::countr_zero(ready) + 1;
                bool more = false, found = false;
                for (auto it = t.pending_info.begin(); it != t.pending_info.end();) {
                    if (it->si_signo == got) {
                        if (!found) {
                            info = *it;
                            it = t.pending_info.erase(it);
                            found = true;
                            continue;
                        }
                        more = true;
                    }
                    ++it;
                }
                if (!found) info.si_signo = got;
                if (!more) t.pending.fetch_and(~bit(got));
                return true;
            };
            // Signals in `set` are blocked by the caller; only others interrupt.
            uint64_t saved = t.sigmask;
            t.sigmask |= set;
            wait_for_process_signals(t, set);
            int64_t r = block_until(t, take, deadline, "sigtimedwait");
            wait_for_process_signals(t, 0);
            if (r && g_process_signals.used && take()) r = 0;  // given to this thread at the last moment
            t.sigmask = saved;
            take_process_signals(t);
            if (r == -ETIMEDOUT_) return -EAGAIN_;
            if (r) return r;
            if (a[1]) guest_write(a[1], &info, sizeof info);
            return got;
        }
        case 139:  // rt_sigreturn
            return sigreturn(t);
        case 132: {  // sigaltstack(ss, oss)
            kstack_t old = t.altstack;
            uint64_t sp = get_sp(t);
            if (old.ss_flags != SS_DISABLE_ && sp > old.ss_sp && sp <= old.ss_sp + old.ss_size) old.ss_flags |= SS_ONSTACK_;
            if (a[0]) {
                kstack_t next;
                if (!guest_read(a[0], &next, sizeof next)) return -EFAULT_;
                if (old.ss_flags & SS_ONSTACK_) return -EPERM_;
                if (next.ss_flags & SS_DISABLE_) t.altstack = {0, SS_DISABLE_, 0, 0};
                else {
                    if (next.ss_size < 2048) return -ENOMEM_;
                    t.altstack = next;
                    t.altstack.ss_flags = 0;
                }
            }
            if (a[1] && !guest_write(a[1], &old, sizeof old)) return -EFAULT_;
            return 0;
        }
        case 129: {  // kill(pid, sig)
            int pid = static_cast<int>(a[0]), signal = static_cast<int>(a[1]);
            if (pid != process().pid && pid != 0 && pid != -1) return -ESRCH_;
            if (!signal) return 0;
            ksiginfo info{};
            info.si_signo = signal;
            info.si_code = SI_USER_;
            info.fields.kill.pid = process().pid;
            info.fields.kill.uid = process().uid;
            if (signal < 0 || signal > NSIG_) return -EINVAL_;
            if (g_process_signals.used) return signal_process(info);
            // Process-directed: the first thread not blocking it. The table
            // stays locked until the target has been kicked (send_signal_to).
            GuestThread* target = nullptr;
            std::lock_guard<std::mutex> held(process().threads_lock);
            for (auto& [tid, thread] : process().threads)
                if (!(thread->sigmask & bit(signal))) {
                    target = thread;
                    break;
                }
            if (!target && !process().threads.empty()) target = process().threads.begin()->second;
            if (!target) return -ESRCH_;
            return send_signal(*target, signal, info);
        }
        case 130:    // tkill(tid, sig)
        case 131: {  // tgkill(tgid, tid, sig)
            int tid = static_cast<int>(nr == 130 ? a[0] : a[1]);
            int signal = static_cast<int>(nr == 130 ? a[1] : a[2]);
            if (nr == 131 && static_cast<int>(a[0]) != process().pid) return -ESRCH_;
            ksiginfo info{};
            info.si_signo = signal;
            info.si_code = SI_TKILL_;
            info.fields.kill.pid = process().pid;
            info.fields.kill.uid = process().uid;
            return send_signal_to(t, tid, signal, info, true);
        }
        case 138:    // rt_sigqueueinfo(pid, sig, info)
        case 240: {  // rt_tgsigqueueinfo(tgid, tid, sig, info)
            int signal = static_cast<int>(nr == 138 ? a[1] : a[2]);
            ksiginfo info{};
            if (!guest_read(nr == 138 ? a[2] : a[3], &info, sizeof info)) return -EFAULT_;
            info.si_signo = signal;
            if (nr == 138 && g_process_signals.used) {
                if (static_cast<int>(a[0]) != process().pid) return -ESRCH_;
                if (signal < 0 || signal > NSIG_) return -EINVAL_;
                return signal ? signal_process(info) : 0;
            }
            return send_signal_to(t, nr == 240 ? static_cast<int>(a[1]) : t.tid, signal, info, false);
        }
        case 102: case 103: return -ENOSYS_;  // getitimer, setitimer
        default:
            handled = false;
            return 0;
    }
}

}  // namespace axrb
