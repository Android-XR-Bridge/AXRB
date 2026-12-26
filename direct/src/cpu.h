#pragma once

#include "kernel.h"

#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace axrb {

// Supervisor-call immediates used by guest code. 0 is the Linux system call.
constexpr uint32_t kSvcSyscall = 0;
constexpr uint32_t kSvcHostCall = 1;     // x16 = host function id
constexpr uint32_t kSvcReturnTrap = 2;   // end of a host -> guest call
constexpr uint32_t kSvcNamedCall = 3;    // x17 = NUL-terminated host function name

// Arguments of a host function called from guest code, in AAPCS64 terms.
// The registers are read and written where the translator keeps them.
class HostCall {
public:
    struct Registers {
        uint64_t* x;   // x0-x30
        uint64_t* sp;
        uint64_t* v;   // v0-v31, pairs of 64-bit halves
    };
    HostCall(GuestThread& thread, const Registers& registers, uint32_t id) : thread_(thread), r_(registers), id_(id) {}
    GuestThread& thread() { return thread_; }
    uint32_t id() const { return id_; }
    // General-purpose argument registers x0-x7 (and beyond: any register; 31 is sp).
    uint64_t x(int i) const { return i == 31 ? *r_.sp : r_.x[i]; }
    float s(int i) const {  // float arguments in v0-v7
        float f;
        std::memcpy(&f, &r_.v[2 * i], 4);
        return f;
    }
    double d(int i) const {
        double f;
        std::memcpy(&f, &r_.v[2 * i], 8);
        return f;
    }
    Vec128 v(int i) const { return {r_.v[2 * i], r_.v[2 * i + 1]}; }
    uint64_t sp() const { return *r_.sp; }
    uint64_t lr() const { return r_.x[30]; }
    uint64_t stack(int slot) const;  // the slot-th 8-byte stack argument
    void ret(uint64_t value) { r_.x[0] = value; }
    void ret_float(float value) {
        uint32_t bits;
        std::memcpy(&bits, &value, 4);
        set_v(0, {bits, 0});
    }
    void ret_double(double value) {
        uint64_t bits;
        std::memcpy(&bits, &value, 8);
        set_v(0, {bits, 0});
    }
    void set_x(int i, uint64_t value) { (i == 31 ? *r_.sp : r_.x[i]) = value; }
    void set_v(int i, Vec128 value) {
        r_.v[2 * i] = value[0];
        r_.v[2 * i + 1] = value[1];
    }

private:
    GuestThread& thread_;
    const Registers& r_;
    uint32_t id_;
};

using HostFunction = std::function<void(HostCall&)>;

// Where a host function runs. RunLoop: the translated code stops and the
// function runs from the thread's run loop, so it may call guest code
// (call_guest), deliver signals or end the thread. InJit: the function runs
// inside the translated code's supervisor-call callback, without leaving
// Jit::Run (much cheaper); it must not call guest code or throw. Either way
// the handlers of signals that are ready when the function returns run before
// the guest code behind the call.
enum class HostCallMode : uint8_t { RunLoop, InJit };

// Thrown by an InJit host function that finds it must block uninterruptibly
// (a contended mutex with a signal pending): the call is undone (no register
// written) and runs again from the run loop, where signals can be delivered.
// Also thrown, from either kind, for an interrupted system call that is made
// again (restarts_after_signal): the signal's handler runs before that.
struct RetryInRunLoop {};
// Whether the calling host function runs InJit.
bool host_call_in_jit();
// From a RunLoop host function: runs the handlers of the thread's pending,
// unblocked signals now (nested guest execution), as the kernel does for a
// thread interrupted in an uninterruptible wait. False if none was pending.
bool deliver_signals_now(GuestThread& thread);

// Host functions reachable from guest code through a 16-byte trampoline.
uint32_t register_host_function(const std::string& name, HostFunction fn,
                                HostCallMode mode = HostCallMode::RunLoop);
uint64_t host_trampoline(uint32_t id);
uint64_t host_trampoline(const std::string& name, HostFunction fn, HostCallMode mode = HostCallMode::RunLoop);
const std::string& host_function_name(uint32_t id);
// For an InJit host function that some calls cannot run inside translated
// code: asked before each call, with the call's registers and nothing else
// done yet (no argument read, no register written). False sends that call to
// the run loop like a RunLoop function's, without the exception and the second
// supervisor call RetryInRunLoop costs. It must be cheap, must not throw, and
// decides on the registers alone. `trampoline` is the function's
// host_trampoline; set once, right after registration.
using HostCallGate = bool (*)(const HostCall&);
void set_host_call_gate(uint64_t trampoline, HostCallGate gate);
// Host functions guest libraries reach by name (svc #3 stubs, see
// direct/guest/axrb_guest.h). Registering a name again replaces it.
void register_named_function(const std::string& name, HostFunction fn);
uint64_t return_trap_address();
// With AXRB_DIRECT_CALL_STATS=1: the `top` most called host functions since the
// last call (counts divided by `divisor`, e.g. frames); empty otherwise.
std::string host_call_stats(size_t top, uint64_t divisor);

// Top Byte Ignore for threads created from now on (default on): whether
// translated code clears bits 56-63 of every data address. Android's allocator
// tags its pointers; a runtime with its own allocator (the HLE runtime) turns
// this off, and a tagged address then takes the slower memory callbacks.
void set_top_byte_ignore(bool enabled);
// The HLE runtime's CPU configuration for threads created from now on, called
// once before its first thread: the global exclusive monitor (exclusive stores
// notice ABA) and the guest call stack by default, where the ART-based mode
// defaults to neither, plus Top Byte Ignore as given. The defaults do not
// depend on Top Byte Ignore; AXRB_DIRECT_STRICT_EXCLUSIVE and
// AXRB_DIRECT_CALL_STACK still override each one.
void configure_hle_cpu(bool top_byte_ignore);

// Dynarmic takes the signals of faults when it makes its first Jit. This makes
// one, so that install_fault_handler comes in front of it.
void install_translator_fault_handler();

// The HLE runtime: takes the processor a new thread needs before it runs, so
// that whoever starts it can be told there is none (attach_cpu ends the
// process then). False if as many threads run as can, or, for a Java thread
// that calls native code, a few more. In the ART-based mode it does nothing.
bool reserve_cpu(GuestThread& thread, bool for_java = false);
// Gives it back when the thread was not started after all.
void unreserve_cpu(GuestThread& thread);
// Creates the Jit for a thread (on the host thread that will run it).
void attach_cpu(GuestThread& thread);
void detach_cpu(GuestThread& thread);
// For threads that come and go (the HLE runtime's pthreads): a thread that ends
// leaves its translator behind, and a new one goes on with the code in it
// instead of translating the same functions again. A translator is part of its
// thread (translated code holds the addresses of both), so the new GuestThread
// is made where the old one was.
// AXRB_DIRECT_KEEP_TRANSLATORS=<n>: up to n are kept (default 8), 0: none.
//
bool keeps_translators();
// Instead of `new GuestThread`, for a thread that starts at `routine`:
GuestThread* new_guest_thread(uint64_t routine);
// Instead of attach_cpu:
void attach_guest_thread(GuestThread& thread);
// Instead of detach_cpu and delete, on the thread itself, after its last guest
// code and finish_thread; or for one that never attached.
void end_guest_thread(GuestThread& thread, uint64_t routine);

// Register access for the current state of a thread's cpu.
void load_context(GuestThread& thread, const CpuContext& context);
void save_context(GuestThread& thread, CpuContext& context);
uint64_t get_reg(GuestThread& thread, int index);
void set_reg(GuestThread& thread, int index, uint64_t value);
uint64_t get_pc(GuestThread& thread);
// Guest block address of translated host code (~0 if none); thread must be stopped.
uint64_t guest_pc_for_host_code(GuestThread& thread, uint64_t host_ip);
// The same with the block's host code (Dynarmic; false otherwise), for an
// instruction-level profile.
bool host_code_block(GuestThread& thread, uint64_t host_ip, uint64_t& guest_pc, uint64_t& start, uint32_t& bytes);
// The same for a translator whose lookup needs no stopped thread but may allocate
// (so the thread must be running again); ~0 otherwise.
uint64_t guest_pc_for_host_code_resumed(GuestThread& thread, uint64_t host_ip, bool* optimized = nullptr,
                                        uint64_t* region_start = nullptr, uint32_t* region_bytes = nullptr);
void set_pc(GuestThread& thread, uint64_t pc);
uint64_t get_sp(GuestThread& thread);
void set_sp(GuestThread& thread, uint64_t sp);
Vec128 get_vec(GuestThread& thread, int index);
void set_vec(GuestThread& thread, int index, Vec128 value);

// Runs the thread's guest code from its current state until it exits (throws
// ThreadExit) or, for a nested call, until the return trap is reached.
void run_guest(GuestThread& thread, bool nested);

// Calls a guest function on the current thread, preserving its state.
struct GuestArgs {
    std::vector<uint64_t> ints;   // x0.. (beyond 8 they spill to `stack` — the caller lays it out)
    std::vector<Vec128> fps;      // v0..v7: a float in the low 32 bits, a double in the low 64
    std::vector<uint64_t> stack;  // stack argument words, lowest address first
};
uint64_t call_guest(GuestThread& thread, uint64_t function, std::initializer_list<uint64_t> args);
uint64_t call_guest_args(GuestThread& thread, uint64_t function, const GuestArgs& args, Vec128* fp_result = nullptr);

// Interrupts the thread's guest execution so pending work (signals) is seen.
void kick_thread(GuestThread& thread);
// Discards translations of [addr, addr+len) in every thread.
void invalidate_code(uint64_t addr, uint64_t len);
// Diagnostic breakpoints of AXRB_DIRECT_HOOK in a library just mapped at `base`.
void arm_guest_hooks(const std::string& library, uint64_t base);

// The fallback interpreter for instructions Dynarmic does not implement (LSE
// atomics, RCPC loads, ID register reads). Returns false for an undefined one.
bool interpret_instruction(GuestThread& thread, uint64_t pc, uint32_t instruction);
// The LSE atomics on guest memory at `address` (untagged), `bytes` wide, with
// host atomic instructions: what the translator's own cannot do (the access
// faulted). `old` is the value that was in memory; false when the access faults.
bool atomic_compare_swap(uint64_t address, uint64_t expected, uint64_t desired, int bytes, uint64_t& old);
// `op`: 0 swap, 1 add, 2 clear, 3 eor, 4 set, 5 smax, 6 smin, 7 umax, 8 umin
// (Dynarmic::A64::AtomicOp).
bool atomic_fetch_op(uint64_t address, uint64_t operand, int op, int bytes, uint64_t& old);
// Stops the thread's current Run with a synchronous signal at `pc`.
void cpu_raise(GuestThread& thread, int signal, int code, uint64_t address, uint64_t pc);

// Translation ahead of execution (jit_warm.cpp) into the translator of a
// thread, from another thread, while the thread runs or waits.
class AheadCompiler {
public:
    virtual ~AheadCompiler() = default;
    enum Result { Compiled, Skipped, Busy };
    // Compiles the block at pc for fpcr unless it is compiled already, the code
    // is not mapped executable or the cache is too full for speculation
    // (Skipped), or the thread needs its translator now (Busy: try later).
    virtual Result compile(uint64_t pc, uint32_t fpcr) = 0;
};
// Calls `visit` for one thread for which `wanted` (called with the CPU registry
// locked: keep it cheap) is true, taking the threads in turn; the thread's
// translator stays valid during the call, and no other caller visits it.
// Returns false when there was none.
bool visit_cpu(const std::function<bool(GuestThread&)>& wanted,
               const std::function<void(GuestThread&, AheadCompiler&)>& visit);
// Calls `visit` for every thread with a translator (the registry is locked).
void for_each_cpu_thread(const std::function<void(GuestThread&)>& visit);
// Totals for diagnostics: blocks compiled during execution, their compile time
// and blocks compiled ahead of execution.
struct JitTotals {
    uint64_t compiled = 0, compile_ns = 0, precompiled = 0, cache_clears = 0;
    uint64_t code_bytes = 0;  // translated code of all threads
    uint64_t threads = 0;     // with a translator
};
JitTotals jit_totals();

std::string describe_address(uint64_t address);
void set_address_describer(std::function<std::string(uint64_t)> describer);
void dump_thread_state(GuestThread& thread, const char* why);

uint64_t cntfrq();
uint64_t cntpct();

}  // namespace axrb
