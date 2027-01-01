// faults.h on macOS and Linux: the signal handler.
//
// It runs on the stack of the thread that faulted (no SA_ONSTACK): the code
// that faults for a first touch is the translator's or the runtime's, whose
// stack is a host stack, and leaving an alternate stack with longjmp confuses
// macOS. The signals are not blocked while it runs (SA_NODEFER), because it
// may be left with longjmp.

#include "faults.h"

#include "../log.h"
#include "os.h"

#include <errno.h>
#include <execinfo.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/thread_status.h>
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

#include <atomic>

extern "C" {
// faults_copy.S
int axrb_guarded_copy(void* to, const void* from, size_t bytes);
int axrb_guarded_strnlen(const char* text, size_t max, size_t* length);
extern const char axrb_guarded_begin[], axrb_guarded_end[], axrb_guarded_fault[];
}

namespace axrb::faults {

namespace detail {
Guard*& current() {
    static thread_local Guard* guard = nullptr;
    return guard;
}
}  // namespace detail

namespace {

FirstTouch g_first_touch = nullptr;
struct Previous {
    struct sigaction segv, bus;
};
// install() may be called twice: each handler has its own predecessor, since
// the JVM's handler (in front of the first, behind the second) calls the first.
Previous g_previous[2];
std::atomic<int> g_installed{0};

struct Fault {
    uint64_t address;
    uint64_t pc;
    bool write;
};

Fault fault_of(const siginfo_t* info, ucontext_t* context) {
    Fault fault{reinterpret_cast<uint64_t>(info->si_addr), 0, false};
#if defined(__APPLE__) && defined(__aarch64__)
    fault.pc = reinterpret_cast<uint64_t>(arm_thread_state64_get_pc_fptr(context->uc_mcontext->__ss));
    // Exception class 0x24: a data abort; bit 6: by a write.
    const uint32_t esr = context->uc_mcontext->__es.__esr;
    fault.write = (esr >> 26) == 0x24 && (esr & 0x40);
#elif defined(__APPLE__)
    fault.pc = context->uc_mcontext->__ss.__rip;
    fault.write = (context->uc_mcontext->__es.__err & 2) != 0;
#elif defined(__aarch64__)
    fault.pc = context->uc_mcontext.pc;
    auto* record = reinterpret_cast<_aarch64_ctx*>(context->uc_mcontext.__reserved);
    while (record->magic) {
        if (record->magic == ESR_MAGIC) {
            const uint64_t esr = reinterpret_cast<esr_context*>(record)->esr;
            fault.write = (esr >> 26) == 0x24 && (esr & 0x40);
            break;
        }
        record = reinterpret_cast<_aarch64_ctx*>(reinterpret_cast<char*>(record) + record->size);
    }
#else
    fault.pc = static_cast<uint64_t>(context->uc_mcontext.gregs[REG_RIP]);
    fault.write = (context->uc_mcontext.gregs[REG_ERR] & 2) != 0;
#endif
    return fault;
}

void set_pc(ucontext_t* context, const char* pc) {
#if defined(__APPLE__) && defined(__aarch64__)
    arm_thread_state64_set_pc_fptr(context->uc_mcontext->__ss, reinterpret_cast<void (*)()>(const_cast<char*>(pc)));
#elif defined(__APPLE__)
    context->uc_mcontext->__ss.__rip = reinterpret_cast<uint64_t>(pc);
#elif defined(__aarch64__)
    context->uc_mcontext.pc = reinterpret_cast<uint64_t>(pc);
#else
    context->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(reinterpret_cast<uint64_t>(pc));
#endif
}

// Nobody wants the fault: a report, then the system's own handling.
void unhandled(int signal, const Fault& fault) {
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true)) {
        LOGE("host-fault", "%s at %s: %s %llx", signal == SIGBUS ? "SIGBUS" : "SIGSEGV",
             os::describe_host_address(reinterpret_cast<const void*>(fault.pc)).c_str(), fault.write ? "writing" : "reading",
             static_cast<unsigned long long>(fault.address));
        void* frames[48];
        const int count = backtrace(frames, 48);
        for (int i = 0; i < count; ++i) LOGE("host-fault", "  %s", os::describe_host_address(frames[i]).c_str());
        log_flush();
    }
    // Back to the instruction, which faults again without a handler.
    struct sigaction none {};
    none.sa_handler = SIG_DFL;
    sigaction(signal, &none, nullptr);
}

template <int Level>
void handler(int signal, siginfo_t* info, void* raw) {
    const int saved_errno = errno;
    auto* context = static_cast<ucontext_t*>(raw);
    const Fault fault = fault_of(info, context);
    if (g_first_touch && g_first_touch(fault.address, fault.write)) {
        errno = saved_errno;
        return;
    }
    if (fault.pc >= reinterpret_cast<uint64_t>(axrb_guarded_begin) && fault.pc < reinterpret_cast<uint64_t>(axrb_guarded_end)) {
        set_pc(context, axrb_guarded_fault);
        errno = saved_errno;
        return;
    }
    if (detail::Guard* guard = detail::current()) {
        guard->address = fault.address;
        _longjmp(guard->back, 1);
    }
    const struct sigaction& previous = signal == SIGBUS ? g_previous[Level].bus : g_previous[Level].segv;
    if (previous.sa_flags & SA_SIGINFO) previous.sa_sigaction(signal, info, raw);
    else if (previous.sa_handler == SIG_DFL) unhandled(signal, fault);
    else if (previous.sa_handler != SIG_IGN) previous.sa_handler(signal);
    errno = saved_errno;
}

}  // namespace

void install(FirstTouch first_touch) {
    g_first_touch = first_touch;
    const int level = g_installed.fetch_add(1);
    if (level > 1) fatal("the fault handler is installed for the third time");
    struct sigaction action {};
    action.sa_sigaction = level ? handler<1> : handler<0>;
    action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, &g_previous[level].segv);
    sigaction(SIGBUS, &action, &g_previous[level].bus);
}

bool copy(void* to, const void* from, size_t bytes) { return axrb_guarded_copy(to, from, bytes) != 0; }

bool touch(uint64_t start, uint64_t end, uint64_t step) {
    uint8_t byte;
    for (uint64_t at = start; at < end; at += step)
        if (!axrb_guarded_copy(&byte, reinterpret_cast<const void*>(at), 1)) return false;
    return true;
}

bool string_length(const char* text, size_t max, size_t* length) { return axrb_guarded_strnlen(text, max, length) != 0; }

}  // namespace axrb::faults
