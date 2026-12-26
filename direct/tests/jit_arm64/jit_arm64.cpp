// What AXRB relies on in Dynarmic beyond translating instructions, on Linux and
// macOS: the calls into the host, interruptions and changes of the code from
// other threads, faults, translation ahead of execution and full code caches.
// Written for the arm64 host backend; the x64 one has to pass as well.
//
//   jit_arm64                   all tests; prints JIT_ARM64_PASS
//   jit_arm64 NAME...           these
//   jit_arm64 ops [SEED [COUNT [PART]]]
//                               every instruction of the decoder table on its
//                               own (those with PART in their name, or slice i
//                               of n if PART is "i/n"), COUNT times with
//                               random fields and registers: a line
//                               each with a hash of what it did, to be compared
//                               with an x64 build's. On arm64 Linux the
//                               processor also executes the ones that compute
//                               in registers, and a different result is
//                               printed and counted.
//
// direct/tests/jit_arm64/run.sh builds and runs it all.

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <oaknut/oaknut.hpp>

#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace Dynarmic;
using namespace oaknut::util;
using A64::Vector;
using Clock = std::chrono::steady_clock;

// Guest addresses are host addresses, as in AXRB.
constexpr uint64_t kArena = 0x200000000ull, kArenaSize = 0x100000;
constexpr uint64_t kCode = 0x300000000ull, kCodeSize = 0x8000000;
constexpr uint64_t kUnmapped = 0x400000000ull;  // nothing is there

constexpr HaltReason kDone = HaltReason::UserDefined1;   // svc #0
constexpr HaltReason kKick = HaltReason::UserDefined2;   // from another thread
constexpr HaltReason kStop = HaltReason::UserDefined3;   // an exception

#ifdef __aarch64__
constexpr bool kArm64Host = true;
#else
constexpr bool kArm64Host = false;
#endif

int g_failures = 0;
const char* g_test = "";
#define CHECK(condition, ...)                                              \
    do {                                                                   \
        if (!(condition)) {                                                \
            ++g_failures;                                                  \
            std::printf("%s: line %d: %s: ", g_test, __LINE__, #condition); \
            std::printf("" __VA_ARGS__);                                   \
            std::printf("\n");                                             \
        }                                                                  \
    } while (0)

unsigned long long ull(uint64_t v) { return v; }

uint64_t mix(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ x >> 33;
}

struct Rng {
    uint64_t s;
    uint64_t next() { return mix(s += 0x9e3779b97f4a7c15ull); }
    uint32_t below(uint32_t n) { return static_cast<uint32_t>((next() >> 32) % n); }
    bool chance(uint32_t percent) { return below(100) < percent; }
};

bool map_at(uint64_t address, uint64_t size, int protection) {
#ifdef MAP_FIXED_NOREPLACE
    const int fixed = MAP_FIXED_NOREPLACE;
#else
    const int fixed = 0;
#endif
    void* p = mmap(reinterpret_cast<void*>(address), size, protection, MAP_PRIVATE | MAP_ANONYMOUS | fixed, -1, 0);
    return p == reinterpret_cast<void*>(address);
}

bool in(uint64_t address, uint64_t begin, uint64_t size) { return address >= begin && address - begin < size; }

struct Env final : A64::UserCallbacks {
    A64::Jit* jit = nullptr;

    // What was accessed through the callbacks, and what the unmapped addresses
    // got and gave.
    unsigned reads = 0, writes = 0, exclusives = 0, atomics = 0;
    uint64_t last_address = 0;
    uint64_t device = 0;
    // A page that faults in the translated code and that the callbacks can
    // access all the same.
    uint64_t hidden = 0;
    uint8_t hidden_data[4096] = {};

    unsigned svcs = 0, interpreted = 0;
    uint64_t exception_pc = 0;
    int exception = -1;
    std::function<void(uint32_t)> on_svc;
    std::function<void(uint64_t)> on_interpret;
    std::function<SupervisorCallTarget(uint64_t, uint32_t)> direct;
    std::function<void(uint64_t)> on_icache;

    std::atomic<uint64_t> compiled{0}, cleared{0};
    std::map<uint64_t, unsigned> precompiled_used;

    uint8_t* at(uint64_t vaddr, size_t size) {
        vaddr &= 0x00ffffffffffffffull;
        last_address = vaddr;
        if (hidden && in(vaddr, hidden, 4096 + 1 - size)) return hidden_data + (vaddr - hidden);
        if (in(vaddr, kArena, kArenaSize + 1 - size) || in(vaddr, kCode, kCodeSize + 1 - size)) return reinterpret_cast<uint8_t*>(vaddr);
        return nullptr;
    }
    template<class T>
    T read(uint64_t vaddr) {
        ++reads;
        T value;
        if (const uint8_t* p = at(vaddr, sizeof(T))) {
            std::memcpy(&value, p, sizeof(T));
        } else {
            const uint64_t words[2] = {mix(last_address), mix(last_address + 8)};
            std::memcpy(&value, words, sizeof(T));
        }
        return value;
    }
    template<class T>
    void write(uint64_t vaddr, const T& value) {
        ++writes;
        if (uint8_t* p = at(vaddr, sizeof(T))) {
            std::memcpy(p, &value, sizeof(T));
        } else {
            uint64_t words[2] = {};
            std::memcpy(words, &value, sizeof(T));
            device = mix(device ^ last_address) ^ mix(words[0] + sizeof(T)) ^ mix(words[1] + 1);
        }
    }
    template<class T>
    bool exclusive(uint64_t vaddr, const T& value, const T& expected) {
        ++exclusives;
        const T now = read<T>(vaddr);
        if (std::memcmp(&now, &expected, sizeof(T)) != 0) return false;
        write(vaddr, value);
        return true;
    }

    // Zeros are instructions left to the interpreter, and the megabytes of them
    // behind a test's code would become one block: a brk instead.
    std::optional<uint32_t> MemoryReadCode(uint64_t vaddr) override {
        if (!in(vaddr, kCode, kCodeSize - 3)) return std::nullopt;
        const uint32_t word = __atomic_load_n(reinterpret_cast<const uint32_t*>(vaddr), __ATOMIC_RELAXED);
        return word ? word : 0xd4200000;
    }
    uint8_t MemoryRead8(uint64_t a) override { return read<uint8_t>(a); }
    uint16_t MemoryRead16(uint64_t a) override { return read<uint16_t>(a); }
    uint32_t MemoryRead32(uint64_t a) override { return read<uint32_t>(a); }
    uint64_t MemoryRead64(uint64_t a) override { return read<uint64_t>(a); }
    Vector MemoryRead128(uint64_t a) override { return read<Vector>(a); }
    void MemoryWrite8(uint64_t a, uint8_t v) override { write(a, v); }
    void MemoryWrite16(uint64_t a, uint16_t v) override { write(a, v); }
    void MemoryWrite32(uint64_t a, uint32_t v) override { write(a, v); }
    void MemoryWrite64(uint64_t a, uint64_t v) override { write(a, v); }
    void MemoryWrite128(uint64_t a, Vector v) override { write(a, v); }
    bool MemoryWriteExclusive8(uint64_t a, uint8_t v, uint8_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive16(uint64_t a, uint16_t v, uint16_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive32(uint64_t a, uint32_t v, uint32_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive64(uint64_t a, uint64_t v, uint64_t e) override { return exclusive(a, v, e); }
    bool MemoryWriteExclusive128(uint64_t a, Vector v, Vector e) override { return exclusive(a, v, e); }
    uint64_t MemoryAtomicCompareSwap8(uint64_t a, uint64_t e, uint64_t d) override { return ++atomics, UserCallbacks::MemoryAtomicCompareSwap8(a, e, d); }
    uint64_t MemoryAtomicCompareSwap16(uint64_t a, uint64_t e, uint64_t d) override { return ++atomics, UserCallbacks::MemoryAtomicCompareSwap16(a, e, d); }
    uint64_t MemoryAtomicCompareSwap32(uint64_t a, uint64_t e, uint64_t d) override { return ++atomics, UserCallbacks::MemoryAtomicCompareSwap32(a, e, d); }
    uint64_t MemoryAtomicCompareSwap64(uint64_t a, uint64_t e, uint64_t d) override { return ++atomics, UserCallbacks::MemoryAtomicCompareSwap64(a, e, d); }
    uint64_t MemoryAtomicFetchOp(uint64_t a, uint64_t v, uint32_t kind) override { return ++atomics, UserCallbacks::MemoryAtomicFetchOp(a, v, kind); }

    void InterpreterFallback(uint64_t pc, size_t) override {
        ++interpreted;
        if (on_interpret) return on_interpret(pc);
        ExceptionRaised(pc, static_cast<A64::Exception>(0x100));
    }
    void CallSVC(uint32_t swi) override {
        ++svcs;
        if (swi == 0) return jit->HaltExecution(kDone);
        if (on_svc) on_svc(swi);
    }
    SupervisorCallTarget DirectSupervisorCall(uint64_t pc, uint32_t swi) override { return direct ? direct(pc, swi) : SupervisorCallTarget{}; }
    void ExceptionRaised(uint64_t pc, A64::Exception kind) override {
        exception_pc = pc;
        exception = static_cast<int>(kind);
        jit->HaltExecution(kStop);
    }
    void DataCacheOperationRaised(A64::DataCacheOperation op, uint64_t value) override { device = mix(device ^ value) + static_cast<uint64_t>(op); }
    void InstructionCacheOperationRaised(A64::InstructionCacheOperation op, uint64_t value) override {
        device = mix(device ^ value) + 100 + static_cast<uint64_t>(op);
        if (on_icache) on_icache(value);
    }
    void BlockCompiled(uint64_t, uint32_t, uint64_t) override { ++compiled; }
    void CodeCacheCleared() override { ++cleared; }
    void PrecompiledBlockUsed(uint64_t pc, uint32_t) override { ++precompiled_used[pc]; }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return ~0ull >> 2; }
    uint64_t GetCNTPCT() override { return 0x123456789ull; }
};

constexpr size_t kProcessors = 512;
ExclusiveMonitor& monitor() {
    static ExclusiveMonitor instance(kProcessors);
    return instance;
}

// As GuestCpu's constructor in direct/src/cpu.cpp fills it for the HLE runtime.
A64::UserConfig make_config(Env& env, size_t processor) {
    static uint64_t tpidr[kProcessors];
    static const uint64_t tpidrro = 0;
    A64::UserConfig config;
    config.callbacks = &env;
    config.processor_id = processor;
    config.global_monitor = &monitor();
    config.fastmem_pointer = 0;
    config.fastmem_address_space_bits = 64;
    config.silently_mirror_fastmem = false;
    config.recompile_on_fastmem_failure = true;
    config.fastmem_exclusive_access = true;
    config.recompile_on_exclusive_fastmem_failure = true;
    if (const char* tbi = std::getenv("JIT_TBI")) config.top_byte_ignore = tbi[0] != '0';
    config.guest_call_stack = true;
    config.omit_dead_flags = true;
    config.forget_dead_links = true;
    config.exclusive_loops_as_atomics = true;
    config.tpidr_el0 = &tpidr[processor];
    config.tpidrro_el0 = &tpidrro;
    config.cntfrq_el0 = 19200000;
    config.ctr_el0 = 0x8444c004;
    config.dczid_el0 = 0x14;
    config.hook_data_cache_operations = true;
    config.hook_hint_instructions = false;
    config.enable_cycle_counting = false;
    config.wall_clock_cntpct = true;
    config.define_unpredictable_behaviour = true;
    config.code_cache_size = 256 << 20;
    return config;
}

struct Guest {
    Env env;
    A64::UserConfig config;
    std::unique_ptr<A64::Jit> jit;

    explicit Guest(size_t processor = 0, const std::function<void(A64::UserConfig&)>& change = {}) : config(make_config(env, processor)) {
        if (change) change(config);
        jit = std::make_unique<A64::Jit>(config);
        env.jit = jit.get();
        jit->SetSP(kArena + kArenaSize - 0x1000 * (processor % 64 + 1));
    }
    A64::Jit* operator->() { return jit.get(); }

    HaltReason run(uint64_t pc) {
        env.exception = -1;
        jit->SetPC(pc);
        return go();
    }
    // On until the guest is done or stopped; kicks and invalidations are handled as AXRB's run loop does.
    HaltReason go() {
        for (;;) {
            const HaltReason reason = jit->Run();
            jit->ClearHalt(kDone | kKick | kStop);
            if (Has(reason, kDone) || Has(reason, kStop)) return reason;
        }
    }
};

using Assembler = oaknut::VectorCodeGenerator;

// Assembles `body` to guest address `at`; returns the address behind it.
template<class Body>
uint64_t assemble(uint64_t at, Body body) {
    std::vector<uint32_t> words;
    Assembler code(words, reinterpret_cast<uint32_t*>(at));
    body(code);
    std::memcpy(reinterpret_cast<void*>(at), words.data(), words.size() * 4);
    return at + words.size() * 4;
}

double seconds_since(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

// --- registers and calls into the host -------------------------------------------

void registers_test() {
    Guest guest;
    uint64_t* const x = guest->RegisterFile();
    uint64_t* const v = guest->VectorFile();
    for (size_t i = 0; i < 31; ++i) guest->SetRegister(i, 0x1000 + i);
    for (size_t i = 0; i < 32; ++i) guest->SetVector(i, {0x2000 + i, 0x3000 + i});
    guest->SetSP(kArena + 0x100);
    for (size_t i = 0; i < 31; ++i) CHECK(x[i] == 0x1000 + i, "x%zu", i);
    for (size_t i = 0; i < 32; ++i) CHECK(v[2 * i] == 0x2000 + i && v[2 * i + 1] == 0x3000 + i, "v%zu", i);
    CHECK(x[31] == kArena + 0x100);

    assemble(kCode, [](Assembler& code) {
        code.ADD(X0, X1, X2);
        code.ADD(SP, SP, 16);
        code.ADD(V0.D2(), V1.D2(), V2.D2());
        code.SVC(0);
    });
    guest.run(kCode);
    CHECK(x[0] == 0x2003 && guest->GetRegister(0) == 0x2003);
    CHECK(x[31] == kArena + 0x110 && guest->GetSP() == kArena + 0x110);
    CHECK(v[0] == 0x4003 && v[1] == 0x6003);
    CHECK(guest->GetPC() == kCode + 16, "pc +%llx", ull(guest->GetPC() - kCode));
    CHECK(guest->RegisterFile() == x && guest->VectorFile() == v);
    CHECK(!guest->IsExecuting());
}

struct DirectCall {
    Guest* guest = nullptr;
    unsigned calls = 0;
    int mode = 0;
};

void direct_function(void* first, void* second) {
    DirectCall& call = *static_cast<DirectCall*>(first);
    uint64_t* const x = (*call.guest)->RegisterFile();
    ++call.calls;
    CHECK((*call.guest)->GetPC() == kCode + 0x1000c, "pc +%llx", ull((*call.guest)->GetPC() - kCode));
    CHECK((*call.guest)->IsExecuting());
    x[0] += reinterpret_cast<uintptr_t>(second);
    (*call.guest)->VectorFile()[2 * 8] += 1;
    switch (call.mode) {
    case 1:  // the run loop has to look at something
        (*call.guest)->HaltExecution(kKick);
        break;
    case 2:  // again from the start, once
        call.mode = 0;
        (*call.guest)->SetPC(kCode + 0x10000);
        (*call.guest)->HaltExecution(kKick);
        break;
    }
}

void supervisor_test() {
    Guest guest;
    DirectCall call{&guest};
    // A trampoline as AXRB's, and callers in a loop with values in registers.
    const uint64_t trampoline = kCode + 0x10000;
    assemble(trampoline, [](Assembler& code) {
        code.MOVZ(X16, 5);
        code.dw(0xf2a00010);  // movk x16, #0, lsl #16
        code.SVC(1);
        code.RET();
    });
    assemble(kCode, [](Assembler& code) {
        oaknut::Label loop;
        code.l(loop);
        code.MOV(X20, X30);
        code.ADD(X21, X21, 3);
        code.FADD(D9, D9, D10);
        code.BLR(X19);
        code.ADD(X22, X22, X0);
        code.SUBS(X23, X23, 1);
        code.B(NE, loop);
        code.SVC(0);
    });
    unsigned asked = 0;
    const auto reset = [&](int mode) {
        call.calls = 0;
        call.mode = mode;
        asked = 0;
        guest.env.svcs = 0;
        for (size_t i = 0; i < 31; ++i) guest->SetRegister(i, 0);
        guest->SetRegister(19, trampoline);
        guest->SetRegister(23, 1000);
        guest->SetVector(8, {0, 0});
        guest->SetVector(9, {0, 0});
        guest->SetVector(10, {0x3ff0000000000000ull, 0});
        guest->ClearCache();
    };
    guest.env.direct = [&](uint64_t pc, uint32_t swi) -> A64::UserCallbacks::SupervisorCallTarget {
        ++asked;
        if (swi != 1) return {};
        CHECK(pc == trampoline + 8);
        return {&direct_function, &call, reinterpret_cast<void*>(uintptr_t{7})};
    };
    for (int mode : {0, 1, 2}) {
        reset(mode);
        guest.run(kCode);
        const unsigned calls = mode == 2 ? 1001 : 1000;
        CHECK(call.calls == calls, "mode %d: %u calls", mode, call.calls);
        CHECK(guest.env.svcs == 1, "mode %d: %u svcs", mode, guest.env.svcs);
        CHECK(asked == 2, "mode %d: asked %u times", mode, asked);
        CHECK(guest->GetRegister(0) == 7 * calls, "mode %d: x0 %llu", mode, ull(guest->GetRegister(0)));
        CHECK(guest->GetRegister(21) == 3000);
        CHECK(guest->GetRegister(22) == 7ull * (1000 * 1001 / 2) + (mode == 2 ? 7000 : 0), "mode %d: x22 %llu", mode, ull(guest->GetRegister(22)));
        CHECK(guest->GetVector(8)[0] == calls);
        CHECK(guest->GetVector(9)[0] == 0x408f400000000000ull);  // 1000.0
    }
    // Without an answer: CallSVC.
    guest.env.direct = {};
    reset(0);
    guest.env.on_svc = [&](uint32_t swi) {
        CHECK(swi == 1);
        guest->SetRegister(0, guest->GetRegister(0) + 7);
    };
    guest.run(kCode);
    CHECK(guest.env.svcs == 1001 && guest->GetRegister(0) == 7000);
}

void interpreter_test() {
    Guest guest;
    assemble(kCode, [](Assembler& code) {
        code.MOV(X0, 5);
        code.CMP(X0, 5);
        code.ADD(X1, X0, X0);
        code.FADD(D1, D1, D1);
        code.dw(0x2e40c420);  // fcmla v0.4h, v1.4h, v0.4h, #0: left to the interpreter
        code.ADD(X2, X1, X0);
        code.CSET(X3, EQ);
        code.MRS(X4, oaknut::SystemReg::FPCR);
        code.SVC(0);
    });
    guest->SetVector(1, {0x3ff0000000000000ull, 0});
    guest->SetFpcr(1u << 22);
    guest.env.on_interpret = [&](uint64_t pc) {
        CHECK(pc == kCode + 16 && guest->GetPC() == pc);
        CHECK(guest->GetRegister(1) == 10 && guest->GetVector(1)[0] == 0x4000000000000000ull);
        CHECK((guest->GetPstate() >> 28) == 6, "nzcv %x", guest->GetPstate() >> 28);
        // Host code, with the host's rounding: up would give the next number.
        volatile double one = 1.0, tiny = 1e-30;
        CHECK(one + tiny == 1.0);
        guest->SetRegister(1, 100);
        guest->SetPstate(0);
        guest->SetFpcr(2u << 22);
        guest->SetPC(pc + 4);
    };
    guest.run(kCode);
    CHECK(guest.env.interpreted == 1);
    CHECK(guest->GetRegister(2) == 105 && guest->GetRegister(3) == 0 && guest->GetRegister(4) == 2u << 22);

    // One that gives up stops the guest there.
    guest.env.on_interpret = [&](uint64_t) { guest->HaltExecution(kStop); };
    CHECK(Has(guest.run(kCode), kStop));
    CHECK(guest->GetPC() == kCode + 16);

    assemble(kCode, [](Assembler& code) {
        code.MOV(X0, 6);
        code.BRK(3);
        code.MOV(X0, 7);
        code.SVC(0);
    });
    guest->InvalidateCacheRange(kCode, 64);
    CHECK(Has(guest.run(kCode), kStop));
    CHECK(guest.env.exception == static_cast<int>(A64::Exception::Breakpoint) && guest.env.exception_pc == kCode + 4 && guest->GetRegister(0) == 6);
}

// The control registers: what the guest writes and reads back, and that nothing
// of it reaches the host's.
void control_registers_test() {
    Guest guest;
    assemble(kCode, [](Assembler& code) {
        code.MOV(W0, 0xffffffff);
        code.MSR(oaknut::SystemReg::FPCR, X0);
        code.MRS(X1, oaknut::SystemReg::FPCR);
        code.MOV(X2, 0x07000000);
        code.MSR(oaknut::SystemReg::FPCR, X2);
        code.MOV(X0, 0x9f00);  // the trap enables
        code.MSR(oaknut::SystemReg::FPCR, X0);
        code.MSR(oaknut::SystemReg::FPSR, XZR);
        code.FDIV(D2, D0, D1);  // 1 / 0
        code.FDIV(D3, D1, D1);  // 0 / 0
        code.MRS(X3, oaknut::SystemReg::FPSR);
        code.MSR(oaknut::SystemReg::FPCR, XZR);
        code.SVC(0);
    });
    guest->SetVector(0, {0x3ff0000000000000ull, 0});
    guest->SetVector(1, {0, 0});
    guest.run(kCode);
    // (The x64 backend returns the trap enables as written, but has none either.)
    CHECK((guest->GetRegister(1) & ~0x9f00ull) == 0x07c80000, "fpcr %llx", ull(guest->GetRegister(1)));
    CHECK((guest->GetRegister(3) & 0x9f) == 3, "fpsr %llx", ull(guest->GetRegister(3)));
    CHECK(guest->GetVector(2)[0] == 0x7ff0000000000000ull && guest->GetVector(3)[0] == 0x7ff8000000000000ull);
    // What a host call sees and leaves of FPSR. (The x64 backend adds the
    // exceptions when the guest stops.)
    assemble(kCode, [](Assembler& code) {
        code.FDIV(D2, D0, D1);
        code.SVC(2);
        code.FADD(D2, D0, D0);
        code.SVC(0);
    });
    guest->InvalidateCacheRange(kCode, 64);
    guest->SetFpsr(1u << 27);
#if defined(__aarch64__)
    guest.env.on_svc = [&](uint32_t) { CHECK((guest->GetFpsr() & 0x0800009f) == 0x08000002, "fpsr %x", guest->GetFpsr()); };
#endif
    guest.run(kCode);
    CHECK((guest->GetFpsr() & 0x0800009f) == 0x08000002, "fpsr %x", guest->GetFpsr());
}

// --- other threads --------------------------------------------------------------

void halt_test() {
    // Endless loops of every kind of jump between blocks; x0 counts.
    struct Loop {
        const char* name;
        std::function<void(Assembler&)> body;
        unsigned side_exits;
    };
    const Loop loops[] = {
        {"b .", [](Assembler& code) { oaknut::Label l; code.l(l); code.B(l); }, 0},
        {"one block", [](Assembler& code) { oaknut::Label l; code.l(l); code.ADD(X0, X0, 1); code.B(l); }, 0},
        {"conditional", [](Assembler& code) {
             oaknut::Label l, m;
             code.l(l); code.ADD(X0, X0, 1); code.TBZ(X0, 0, m); code.ADD(X1, X1, 1); code.l(m); code.CBNZ(X0, l); code.BRK(0);
         }, 0},
        {"flags", [](Assembler& code) { oaknut::Label l; code.l(l); code.ADDS(X0, X0, 1); code.B(NE, l); code.BRK(0); }, 0},
        {"side exits", [](Assembler& code) {
             oaknut::Label l, m, n;
             code.l(l); code.ADDS(X0, X0, 1); code.TBZ(X0, 0, m); code.ADD(X1, X1, 1); code.l(m); code.CBZ(X0, n); code.B(l); code.l(n); code.BRK(0);
         }, 4},
        {"br", [](Assembler& code) { oaknut::Label l; code.ADR(X2, l); code.l(l); code.ADD(X0, X0, 1); code.BR(X2); }, 0},
        {"bl and ret", [](Assembler& code) {
             oaknut::Label l, f;
             code.l(l); code.BL(f); code.B(l); code.l(f); code.ADD(X0, X0, 1); code.RET();
         }, 0},
        {"ret to ret", [](Assembler& code) {
             oaknut::Label l, f;
             code.ADR(X30, l); code.MOV(X3, X30); code.l(l); code.ADD(X0, X0, 1); code.MOV(X30, X3); code.RET();
         }, 0},
        {"recursion", [](Assembler& code) {
             oaknut::Label l, f;
             code.l(l); code.MOV(X4, SP); code.BL(f); code.BRK(0);
             code.l(f); code.ADD(X0, X0, 1); code.BL(f); code.BRK(0);
         }, 0},
        {"exclusives", [](Assembler& code) {
             oaknut::Label l;
             code.MOV(X5, kArena); code.l(l); code.LDXR(X6, X5); code.ADD(X0, X0, 1); code.STXR(W7, X6, X5); code.B(l);
         }, 0},
    };
    for (const Loop& loop : loops) {
        Guest guest(0, [&](A64::UserConfig& config) { config.block_side_exits = loop.side_exits; });
        assemble(kCode, loop.body);
        guest->SetRegister(0, 0);
        guest->SetPC(kCode);
        std::atomic<int> state{0};  // 1: running, 2: asked to stop
        std::atomic<bool> stopped{false};
        double worst = 0;
        uint64_t before = 0;
        for (int round = 0; round < 12; ++round) {
            state = 0;
            stopped = false;
            Clock::time_point asked;
            std::thread other([&] {
                while (state != 1) std::this_thread::yield();
                if (round % 3) std::this_thread::sleep_for(std::chrono::microseconds(500 * round));
                asked = Clock::now();
                guest->HaltExecution(kKick);
                for (int ms = 0; !stopped; ++ms) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    if (ms > 10000) {
                        std::printf("halt: a loop of \"%s\" does not stop\n", loop.name);
                        std::fflush(stdout);
                        std::_Exit(4);
                    }
                }
            });
            state = 1;
            const HaltReason reason = guest->Run();
            if (round) worst = std::max(worst, seconds_since(asked));  // the first translates
            stopped = true;
            other.join();
            CHECK(Has(reason, kKick) && !Has(reason, kStop), "%s: reason %x, exception at +%llx", loop.name, static_cast<unsigned>(reason), ull(guest.env.exception_pc - kCode));
            guest->ClearHalt(kKick);
            CHECK(guest->GetRegister(0) >= before);
            before = guest->GetRegister(0);
        }
        CHECK(worst < 2, "%s: %.3f s", loop.name, worst);
        CHECK(before > 0 || loop.name[0] == 'b', "%s", loop.name);
    }
}

void write_constant(uint64_t at, uint32_t value) {
    __atomic_store_n(reinterpret_cast<uint32_t*>(at), 0x52800000u | value << 5, __ATOMIC_RELEASE);  // movz w0, #value
}

void invalidate_test() {
    // A loop calls f, which returns a constant, and publishes it.
    const uint64_t f = kCode + 0x20000;
    auto* const published = reinterpret_cast<uint32_t*>(kArena + 0x100);
    auto* const stop = reinterpret_cast<uint32_t*>(kArena + 0x200);
    const auto setup = [&](Guest& guest) {
        assemble(kCode, [&](Assembler& code) {
            oaknut::Label loop;
            code.l(loop);
            code.MOV(X9, f);
            code.BLR(X9);
            code.STR(W0, X1);
            code.LDR(W3, X2);
            code.ADD(X4, X4, 1);
            code.CBZ(W3, loop);
            code.SVC(0);
        });
        assemble(f, [](Assembler& code) {
            code.MOVZ(W0, 1);
            code.RET();
        });
        *published = 0;
        *stop = 0;
        guest->SetRegister(1, kArena + 0x100);
        guest->SetRegister(2, kArena + 0x200);
    };
    {  // Between runs, on the guest's own thread; code elsewhere stays.
        Guest guest;
        setup(guest);
        *stop = 1;
        guest.run(kCode);
        CHECK(*published == 1);
        const uint64_t blocks = guest.env.compiled;
        write_constant(f, 2);
        guest.run(kCode);
        CHECK(*published == 1 && guest.env.compiled == blocks);
        guest->InvalidateCacheRange(f + 4, 4);  // of the block's second instruction
        guest.run(kCode);
        CHECK(*published == 2 && guest.env.compiled == blocks + 1, "%u, %llu blocks more", *published, ull(guest.env.compiled - blocks));
        write_constant(f, 3);
        guest->ClearCache();
        guest.run(kCode);
        CHECK(*published == 3 && guest.env.compiled > blocks + 1);
    }
    {  // By the guest itself: IC IVAU, applied by the run loop as AXRB's.
        Guest guest;
        assemble(kCode, [&](Assembler& code) {
            oaknut::Label loop;
            code.MOV(X5, 0);
            code.MOV(W6, 0x52800000);  // movz w0, #0
            code.MOV(X9, f);
            code.l(loop);
            code.ADD(X5, X5, 1);
            code.ADD(W7, W6, W5, LSL, 5);
            code.STR(W7, X9);
            code.dw(0xd50b7529);  // ic ivau, x9
            code.DSB(oaknut::BarrierOp::ISH);
            code.ISB();
            code.BLR(X9);
            code.CMP(X0, X5);
            code.CINC(X8, X8, NE);
            code.CMP(X5, 300);
            code.B(NE, loop);
            code.SVC(0);
        });
        guest->SetRegister(8, 0);
        guest.env.on_icache = [&](uint64_t address) { guest->InvalidateCacheRange(address & ~63ull, 64); };
        guest.run(kCode);
        CHECK(guest->GetRegister(5) == 300 && guest->GetRegister(8) == 0, "%llu stale", ull(guest->GetRegister(8)));
    }
    {  // By another thread, while the guest runs.
        Guest guest;
        setup(guest);
        std::atomic<bool> hang{false};
        std::thread other([&] {
            Rng rng{7};
            for (uint32_t k = 2; k < 400 && !hang; ++k) {
                write_constant(f, k);
                if (k % 16 == 0) {
                    guest->ClearCache();
                } else {
                    guest->InvalidateCacheRange(f, 8);
                }
                const auto start = Clock::now();
                while (__atomic_load_n(published, __ATOMIC_ACQUIRE) != k && !hang)
                    if (seconds_since(start) > 5) hang = true;
                if (rng.chance(30)) std::this_thread::sleep_for(std::chrono::microseconds(rng.below(200)));
            }
            __atomic_store_n(stop, 1u, __ATOMIC_RELEASE);
        });
        guest.run(kCode);
        other.join();
        CHECK(!hang, "the guest kept running the old code");
        CHECK(*published == 399, "%u", *published);
    }
}

// --- faults -----------------------------------------------------------------------

struct FaultProbe {
    Guest* guest;
    uint64_t lazy = 0;        // a page to make accessible at the first touch, as AXRB does
    unsigned forwarded = 0, committed = 0;
    // Of the first fault since `seen` was cleared. After it the block is
    // invalidated, and the code that still runs belongs to no guest address.
    bool seen = false;
    uint64_t pc = 0, block_pc = 0, address = 0;
    bool block_found = false, inside = false;
};
thread_local FaultProbe* t_probe = nullptr;
struct sigaction g_previous[2];

// AXRB's handler: it runs before Dynarmic's, which was there first, and gives
// it what is not its own.
void on_fault(int signal, siginfo_t* info, void* context) {
    struct sigaction& previous = g_previous[signal == SIGBUS];
#if defined(__APPLE__) && defined(__aarch64__)
    const uint64_t host = static_cast<ucontext_t*>(context)->uc_mcontext->__ss.__pc;
#elif defined(__APPLE__)
    const uint64_t host = static_cast<ucontext_t*>(context)->uc_mcontext->__ss.__rip;
#elif defined(__aarch64__)
    const uint64_t host = static_cast<ucontext_t*>(context)->uc_mcontext.pc;
#else
    const uint64_t host = static_cast<uint64_t>(static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP]);
#endif
    if (FaultProbe* probe = t_probe) {
        const void* start = nullptr;
        size_t size = 0;
        const uint64_t address = reinterpret_cast<uint64_t>(info->si_addr);
        if (!probe->seen) {
            probe->seen = true;
            probe->address = address;
            probe->pc = (*probe->guest)->GuestPCForHostCode(reinterpret_cast<const void*>(host));
            probe->block_found = (*probe->guest)->HostCodeBlock(reinterpret_cast<const void*>(host), probe->block_pc, start, size);
            probe->inside = in(host, reinterpret_cast<uint64_t>(start), size);
        }
        if (probe->lazy && in(address, probe->lazy, 4096)) {
            ++probe->committed;
            mprotect(reinterpret_cast<void*>(probe->lazy & ~0x3fffull), 0x4000, PROT_READ | PROT_WRITE);
            return;
        }
        ++probe->forwarded;
    }
    if (previous.sa_flags & SA_SIGINFO) return previous.sa_sigaction(signal, info, context);
    ::signal(signal, SIG_DFL);
}

// After the first Jit, whose handler it goes in front of.
void install_handler() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    struct sigaction action {};
    action.sa_sigaction = &on_fault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, &g_previous[0]);
    sigaction(SIGBUS, &action, &g_previous[1]);
}

struct Access {
    const char* name;
    std::function<void(Assembler&)> body;  // accesses [x1], with w2/x2/q2 to store and results in x0/q0
    bool loads, stores;
    bool callbacks = false;  // always through the memory callbacks: 128-bit exclusives on an arm64 host
};
const std::vector<Access>& accesses() {
    static const std::vector<Access> list = {
        {"ldrb", [](Assembler& code) { code.LDRB(W0, X1); }, true, false},
        {"ldrh", [](Assembler& code) { code.LDRH(W0, X1); }, true, false},
        {"ldrsh", [](Assembler& code) { code.LDRSH(X0, X1); }, true, false},
        {"ldr w", [](Assembler& code) { code.LDR(W0, X1); }, true, false},
        {"ldr x", [](Assembler& code) { code.LDR(X0, X1); }, true, false},
        {"ldr q", [](Assembler& code) { code.LDR(Q0, X1); }, true, false},
        {"ldar", [](Assembler& code) { code.LDAR(X0, X1); }, true, false},
        {"ldp", [](Assembler& code) { code.LDP(X0, X3, X1); }, true, false},
        {"ldp q", [](Assembler& code) { code.LDP(Q0, Q3, X1); }, true, false},
        {"strb", [](Assembler& code) { code.STRB(W2, X1); }, false, true},
        {"strh", [](Assembler& code) { code.STRH(W2, X1); }, false, true},
        {"str w", [](Assembler& code) { code.STR(W2, X1); }, false, true},
        {"str x", [](Assembler& code) { code.STR(X2, X1); }, false, true},
        {"str q", [](Assembler& code) { code.STR(Q2, X1); }, false, true},
        {"stlr", [](Assembler& code) { code.STLR(X2, X1); }, false, true},
        {"stp", [](Assembler& code) { code.STP(X2, X3, X1); }, false, true},
        {"stp q", [](Assembler& code) { code.STP(Q2, Q3, X1); }, false, true},
        {"st1", [](Assembler& code) { code.dw(0x4c002022); }, false, true},  // st1 {v2.16b-v5.16b}, [x1]
        {"ldxrb/stxrb", [](Assembler& code) { code.LDXRB(W0, X1); code.ADD(W4, W0, W2); code.STXRB(W5, W4, X1); code.NOP(); }, true, true},
        {"ldaxrh/stlxrh", [](Assembler& code) { code.LDAXRH(W0, X1); code.ADD(W4, W0, W2); code.STLXRH(W5, W4, X1); code.NOP(); }, true, true},
        {"ldxr/stxr w", [](Assembler& code) { code.LDXR(W0, X1); code.ADD(W4, W0, W2); code.STXR(W5, W4, X1); code.NOP(); }, true, true},
        {"ldaxr/stlxr x", [](Assembler& code) { code.LDAXR(X0, X1); code.ADD(X4, X0, X2); code.STLXR(W5, X4, X1); code.NOP(); }, true, true},
        {"ldaxp/stlxp", [](Assembler& code) { code.LDAXP(X0, X3, X1); code.ADD(X4, X0, X2); code.STLXP(W5, X4, X3, X1); code.NOP(); }, true, true, kArm64Host},
        {"casalb", [](Assembler& code) { code.dw(0x08e0fc22); }, true, true},   // casalb w0, w2, [x1]
        {"casalh", [](Assembler& code) { code.dw(0x48e0fc22); }, true, true},
        {"casal w", [](Assembler& code) { code.dw(0x88e0fc22); }, true, true},
        {"cas x", [](Assembler& code) { code.dw(0xc8a07c22); }, true, true},
        {"ldaddal", [](Assembler& code) { code.dw(0xf8e20020); }, true, true},  // ldaddal x2, x0, [x1]
        {"ldclrb", [](Assembler& code) { code.dw(0x38221020); }, true, true},
        {"ldeorh", [](Assembler& code) { code.dw(0x78222020); }, true, true},
        {"ldset w", [](Assembler& code) { code.dw(0xb8223020); }, true, true},
        {"ldsmaxalb", [](Assembler& code) { code.dw(0x38e24020); }, true, true},
        {"ldumin x", [](Assembler& code) { code.dw(0xf8227020); }, true, true},
        {"swpalh", [](Assembler& code) { code.dw(0x78e28020); }, true, true},
        {"loop as atomic", [](Assembler& code) {
             oaknut::Label l;
             code.l(l); code.LDAXR(W0, X1); code.ADD(W4, W0, W2); code.STLXR(W5, W4, X1); code.CBNZ(W5, l);
         }, true, true},
    };
    return list;
}

// The same accesses in a page of the arena, in one the translated code cannot
// reach but the callbacks can, and in one that is committed at the first touch.
void faults_test() {
    Guest guest;
    install_handler();
    FaultProbe probe{&guest};
    t_probe = &probe;

    const uint64_t plain = kArena + 0x40000, hidden = kArena + 0x50000, lazy = kArena + 0x60000;
    guest.env.hidden = hidden;
    size_t index = 0;
    for (const Access& access : accesses()) {
        // Values in registers across the access, and flags; all are folded up
        // behind it. Two copies: where an access has faulted, the translator
        // keeps to the callbacks from then on.
        const uint64_t body = kCode + 0x1000 + 0x1000 * index, lazy_body = body + 0x800;
        for (const uint64_t at : {body, lazy_body}) assemble(at, [&](Assembler& code) {
            for (int i = 10; i < 29; ++i) code.ADD(oaknut::XReg{i}, oaknut::XReg{i}, i);
            for (int i = 8; i < 32; ++i) code.ADD(oaknut::QReg{i}.D2(), oaknut::QReg{i}.D2(), oaknut::QReg{i}.D2());
            code.FDIV(D6, D6, D7);
            code.SUBS(XZR, X10, X11);
            access.body(code);
            code.CSET(X6, LO);
            code.MRS(X7, oaknut::SystemReg::FPSR);
            for (int i = 10; i < 29; ++i) code.EOR(X8, X8, oaknut::XReg{i}, ROR, i);
            for (int i = 8; i < 32; ++i) code.EOR(Q7.B16(), Q7.B16(), oaknut::QReg{i}.B16());
            code.SVC(0);
        });

        struct Outcome {
            std::array<uint64_t, 31> x;
            std::array<Vector, 32> v;
            std::array<uint8_t, 64> memory;
        };
        const auto run = [&](uint64_t page, bool lazy_now = false) {
            const uint64_t address = page + 0x340;
            uint8_t* const memory = page == hidden ? guest.env.hidden_data + 0x340 : reinterpret_cast<uint8_t*>(address);
            if (!lazy_now)
                for (int i = 0; i < 64; ++i) memory[i] = static_cast<uint8_t>(17 * i + 3);
            for (size_t i = 0; i < 31; ++i) guest->SetRegister(i, mix(i));
            for (size_t i = 0; i < 32; ++i) guest->SetVector(i, {mix(i + 100), mix(i + 200)});
            guest->SetVector(6, {0x3ff0000000000000ull, 0});
            guest->SetVector(7, {0, 0});
            guest->SetRegister(1, address);
            guest->SetFpsr(0);
            uint64_t zero[4] = {};
            if (!lazy_now) std::memcpy(zero, memory, 8);
            guest->SetRegister(0, zero[0]);  // what a compare-and-swap expects
            CHECK(Has(guest.run(lazy_now ? lazy_body : body), kDone), "%s: exception %x", access.name, guest.env.exception);
            Outcome o{guest->GetRegisters(), guest->GetVectors(), {}};
            std::memcpy(o.memory.data(), memory, 64);
            o.x[1] = 0;
            return o;
        };
        const auto same = [](const Outcome& a, const Outcome& b) { return a.x == b.x && a.v == b.v && a.memory == b.memory; };

        const unsigned before = probe.forwarded + probe.committed;
        const Outcome expected = run(plain);
        CHECK(probe.forwarded + probe.committed == before, "%s: a fault without a reason", access.name);
        CHECK(expected.x[7] == 2, "%s: fpsr %llx", access.name, ull(expected.x[7]));

        // Through the callbacks, and the second time without a fault.
        mprotect(reinterpret_cast<void*>(hidden), 0x4000, access.loads || index % 2 ? PROT_NONE : PROT_READ);
        guest.env.reads = guest.env.writes = 0;
        probe.seen = false;
        const Outcome first = run(hidden);
        const unsigned faults = probe.forwarded;
        CHECK(same(first, expected), "%s: result behind a fault", access.name);
        CHECK(guest.env.reads + guest.env.writes > 0, "%s: no callback", access.name);
        CHECK(probe.seen != access.callbacks, "%s: %s", access.name, probe.seen ? "a fault" : "no fault");
        if (probe.seen) {
            CHECK(probe.pc == body && probe.block_found && probe.block_pc == body && probe.inside,
                  "%s: fault at guest +%llx, block +%llx", access.name, ull(probe.pc - kCode), ull(probe.block_pc - kCode));
            CHECK(in(probe.address, hidden, 4096), "%s: address %llx", access.name, ull(probe.address));
        }
        for (int again = 0; again < 3; ++again) CHECK(same(run(hidden), expected), "%s: result of the recompiled block", access.name);
        const unsigned later = probe.forwarded;
        run(hidden);
        CHECK(probe.forwarded == later && later - faults <= 3, "%s: %u faults more", access.name, probe.forwarded - faults);
        mprotect(reinterpret_cast<void*>(hidden), 0x4000, PROT_READ | PROT_WRITE);

        // Made accessible by the first handler: retried in place, no callback.
        std::memset(reinterpret_cast<void*>(lazy), 0, 0x4000);
        const Outcome fresh = run(lazy, true);
        std::memset(reinterpret_cast<void*>(lazy), 0, 0x4000);
        mprotect(reinterpret_cast<void*>(lazy), 0x4000, PROT_NONE);
        probe.lazy = lazy;
        guest.env.reads = guest.env.writes = 0;
        const unsigned forwarded = probe.forwarded, committed = probe.committed;
        const uint64_t blocks = guest.env.compiled;
        const Outcome o = run(lazy, true);
        probe.lazy = 0;
        CHECK(probe.committed == committed + 1 && probe.forwarded == forwarded, "%s: %u and %u", access.name, probe.committed - committed, probe.forwarded - forwarded);
        CHECK((access.callbacks || guest.env.reads + guest.env.writes == 0) && guest.env.compiled == blocks, "%s: went through the callbacks", access.name);
        CHECK(same(o, fresh), "%s: result behind a first touch", access.name);
        ++index;
    }
    t_probe = nullptr;

    // Addresses that are no code.
    int local = 0;
    CHECK(guest->GuestPCForHostCode(&local) == ~0ull);
    uint64_t pc = 0;
    const void* start = nullptr;
    size_t size = 0;
    CHECK(!guest->HostCodeBlock(&local, pc, start, size));
}

// --- translation ahead of execution ---------------------------------------------

constexpr uint64_t kFunctions = kCode + 0x100000;
constexpr uint64_t function_at(uint32_t i) { return kFunctions + 64ull * i; }

// f(x0) = x0 * 3 + i, in two blocks; the constant is one instruction.
void write_function(uint32_t i, uint32_t constant) {
    assemble(function_at(i), [&](Assembler& code) {
        oaknut::Label odd, end;
        code.ADD(X0, X0, X0, LSL, 1);
        code.MOVZ(W9, static_cast<uint16_t>(constant));
        code.TBNZ(X0, 0, odd);
        code.ADD(X0, X0, X9);
        code.RET();
        code.l(odd);
        code.ADD(X0, X0, X9);
        code.RET();
    });
}

// Calls the functions [x20, x21) in turn, x22 times; the sum is in x23.
void write_caller() {
    assemble(kCode, [](Assembler& code) {
        oaknut::Label rounds, loop;
        code.MOV(X23, 0);
        code.l(rounds);
        code.MOV(X24, X20);
        code.l(loop);
        code.MOV(X0, X24);
        code.LSL(X9, X24, 6);
        code.ADD(X9, X9, X19);
        code.BLR(X9);
        code.ADD(X23, X23, X0);
        code.ADD(X24, X24, 1);
        code.CMP(X24, X21);
        code.B(NE, loop);
        code.SUBS(X22, X22, 1);
        code.B(NE, rounds);
        code.SVC(0);
    });
}

uint64_t call_functions(Guest& guest, uint32_t begin, uint32_t end, uint32_t rounds) {
    guest->SetRegister(19, kFunctions);
    guest->SetRegister(20, begin);
    guest->SetRegister(21, end);
    guest->SetRegister(22, rounds);
    CHECK(Has(guest.run(kCode), kDone), "exception %x at %llx", guest.env.exception, ull(guest.env.exception_pc));
    return guest->GetRegister(23);
}

void precompile_test() {
    using Result = A64::Jit::PrecompileResult;
    write_caller();
    constexpr uint32_t kCount = 600;
    for (uint32_t i = 0; i < kCount; ++i) write_function(i, i);
    const auto expected = [](uint32_t begin, uint32_t end, uint32_t rounds) {
        uint64_t sum = 0;
        for (uint64_t i = begin; i < end; ++i) sum += 4 * i;
        return sum * rounds;
    };
    {
        Guest guest;
        const size_t used = guest->CodeCacheUsed();
        std::thread([&] {
            for (uint32_t i = 0; i < kCount; ++i) CHECK(guest->Precompile(function_at(i), 0, 1 << 20) == Result::Compiled, "%u", i);
        }).join();
        CHECK(guest->CodeCacheUsed() > used);
        CHECK(guest->Precompile(function_at(5), 0, 1 << 20) == Result::Present);
        CHECK(guest->Precompile(function_at(kCount), 0, size_t{1} << 40) == Result::Full);
        CHECK(guest->Precompile(function_at(5), 3u << 22, 1 << 20) == Result::Compiled);  // for another FPCR
        CHECK(guest.env.compiled == 0 && guest.env.precompiled_used.empty());
        CHECK(call_functions(guest, 0, kCount, 3) == expected(0, kCount, 3));
        CHECK(guest.env.precompiled_used.size() == kCount, "%zu", guest.env.precompiled_used.size());
        for (const auto& [pc, times] : guest.env.precompiled_used) CHECK(times == 1, "+%llx: %u", ull(pc - kCode), times);
        CHECK(guest->Precompile(function_at(5), 0, 1 << 20) == Result::Present);
        // Invalidated ones are compiled again, used or not.
        write_function(5, 1005);
        guest->InvalidateCacheRange(function_at(5), 64);
        CHECK(call_functions(guest, 0, kCount, 1) == expected(0, kCount, 1) + 1000);
        write_function(5, 5);
        guest->InvalidateCacheRange(function_at(5), 64);  // carried out by the next Run
        CHECK(call_functions(guest, 0, 1, 1) == 0);
        CHECK(guest->Precompile(function_at(5), 0, 1 << 20) == Result::Compiled);
        write_function(5, 2005);
        guest->InvalidateCacheRange(function_at(5), 64);
        CHECK(call_functions(guest, 0, kCount, 1) == expected(0, kCount, 1) + 2000);
        write_function(5, 5);
    }
    // At the same time as the guest runs, and a third thread that invalidates.
    // What the functions compute does not change; in half of the rounds the
    // cache is so small that it fills up.
    for (int round = 0; round < 4; ++round) {
        Guest guest(0, [&](A64::UserConfig& config) {
            if (round % 2) config.code_cache_size = 6 << 20;
        });
        std::atomic<bool> stop{false};
        std::atomic<unsigned> compiled{0}, busy{0};
        std::thread translator([&] {
            Rng rng{static_cast<uint64_t>(round) + 1};
            while (!stop) {
                const Result result = guest->Precompile(function_at(rng.below(kCount)) + (rng.chance(30) ? 12 : 0), 0, 1 << 20);
                if (result == Result::Compiled) ++compiled;
                if (result == Result::Busy) {
                    ++busy;
                    std::this_thread::yield();
                }
            }
        });
        std::thread invalidator([&] {
            Rng rng{static_cast<uint64_t>(round) + 99};
            while (!stop) {
                guest->InvalidateCacheRange(function_at(rng.below(kCount)), 64 * (1 + rng.below(20)));
                std::this_thread::sleep_for(std::chrono::microseconds(rng.below(400)));
            }
        });
        const auto start = Clock::now();
        Rng rng{static_cast<uint64_t>(round) + 1234};
        unsigned runs = 0;
        while (seconds_since(start) < 1.5) {
            const uint32_t begin = rng.below(kCount - 1), end = begin + 1 + rng.below(kCount - begin - 1), rounds = 1 + rng.below(4);
            const uint64_t sum = call_functions(guest, begin, end, rounds);
            CHECK(sum == expected(begin, end, rounds), "round %d: %llu for %u-%u", round, ull(sum), begin, end);
            ++runs;
            if (g_failures > 20) break;
        }
        stop = true;
        translator.join();
        invalidator.join();
        CHECK(round % 2 || (compiled > 0 && !guest.env.precompiled_used.empty()), "%u compiled ahead, %u busy", compiled.load(), busy.load());
        if (std::getenv("JIT_VERBOSE"))
            std::printf("precompile: round %d: %u runs, %u blocks ahead (%zu used), %u busy, %llu cleared\n", round, runs, compiled.load(),
                        guest.env.precompiled_used.size(), busy.load(), ull(guest.env.cleared));
    }
}

// --- the code cache -----------------------------------------------------------------

// Functions with much host code for few instructions.
constexpr uint64_t kBig = kCode + 0x400000;
constexpr uint64_t big_at(uint32_t i) { return kBig + 256ull * i; }
void write_big_functions(uint32_t count) {
    std::vector<uint32_t> words;
    for (uint32_t i = 0; i < count; ++i) {
        words.clear();
        words.push_back(0xb4000000u | 31 << 5 | 10);  // cbz x10, a side exit past the next 30: they are only translated
        for (uint32_t k = 0; k < 30; ++k) words.push_back(0x4e400c00u | k << 16);  // fmla v0.8h, v0.8h, vk.8h: a call into the host
        words.push_back(0x91000000u | (i & 0xfff) << 10 | 25 << 5 | 25);  // add x25, x25, #(i & 0xfff)
        words.push_back(0xd65f03c0u);
        std::memcpy(reinterpret_cast<void*>(big_at(i)), words.data(), words.size() * 4);
    }
}
void write_big_caller() {
    assemble(kCode, [](Assembler& code) {
        oaknut::Label loop;
        code.MOV(X25, 0);
        code.l(loop);
        code.LSL(X9, X20, 8);
        code.ADD(X9, X9, X19);
        code.BLR(X9);
        code.ADD(X20, X20, 1);
        code.CMP(X20, X21);
        code.B(NE, loop);
        code.SVC(0);
    });
}
uint64_t call_big(Guest& guest, uint32_t begin, uint32_t end) {
    guest->SetRegister(10, 0);
    guest->SetRegister(19, kBig);
    guest->SetRegister(20, begin);
    guest->SetRegister(21, end);
    CHECK(Has(guest.run(kCode), kDone), "exception %x at %llx", guest.env.exception, ull(guest.env.exception_pc));
    return guest->GetRegister(25);
}
uint64_t big_sum(uint32_t begin, uint32_t end) {
    uint64_t sum = 0;
    for (uint32_t i = begin; i < end; ++i) sum += i & 0xfff;
    return sum;
}

void cache_test() {
    write_big_caller();
    write_big_functions(1500);
    Guest guest(0, [](A64::UserConfig& config) { config.code_cache_size = 8 << 20, config.block_side_exits = 1; });
    for (int round = 0; round < 3; ++round) CHECK(call_big(guest, 0, 1500) == big_sum(0, 1500), "round %d", round);
    CHECK(guest.env.cleared > 0, "%zu bytes used", guest->CodeCacheUsed());
    CHECK(guest->CodeCacheUsed() <= 8 << 20);
}

// More code than a branch reaches (128 MiB), so blocks far apart that call each
// other, and old blocks whose links are changed.
void large_cache_test() {
    write_big_caller();
    Guest guest(0, [](A64::UserConfig& config) { config.code_cache_size = size_t{1} << 30, config.block_side_exits = 1; });
    write_big_functions(100);
    const size_t none = guest->CodeCacheUsed();
    CHECK(call_big(guest, 0, 100) == big_sum(0, 100));
    const size_t each = (guest->CodeCacheUsed() - none) / 100;
    const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>((210ull << 20) / each, (kCodeSize - 0x400000) / 256));
    write_big_functions(count);
    const auto start = Clock::now();
    CHECK(call_big(guest, 100, count) == big_sum(100, count));
    const size_t used = guest->CodeCacheUsed();
    if (std::getenv("JIT_VERBOSE")) std::printf("large-cache: %u functions of %zu bytes, %zu MiB in %.1f s\n", count, each, used >> 20, seconds_since(start));
    CHECK(used > 200 << 20 && guest.env.cleared == 0, "%zu MiB", used >> 20);
    const uint64_t blocks = guest.env.compiled;
    // All of them linked by now, from one caller at the cache's start.
    CHECK(call_big(guest, 0, count) == big_sum(0, count));
    CHECK(guest.env.compiled - blocks <= 2);
    // A direct branch from the newest code to the oldest and back, with the
    // target invalidated and compiled again far away from its old place.
    const uint64_t far = kCode + 0x2000, target = big_at(3);
    assemble(far, [&](Assembler& code) {
        oaknut::Label loop;
        code.MOV(X25, 0);
        code.l(loop);
        code.BL(reinterpret_cast<const void*>(target));
        code.SUBS(X26, X26, 1);
        code.B(NE, loop);
        code.SVC(0);
    });
    for (int round = 0; round < 3; ++round) {
        guest->SetRegister(26, 100);
        CHECK(Has(guest.run(far), kDone));
        CHECK(guest->GetRegister(25) == 300 + 100u * round, "round %d: %llu", round, ull(guest->GetRegister(25)));
        auto* const add = reinterpret_cast<uint32_t*>(target + 124);
        *add += 1 << 10;
        guest->InvalidateCacheRange(target + 124, 4);
        CHECK(call_big(guest, 0, 20) == big_sum(0, 20) + 1 + round);
    }
}

// Guests on threads of their own that fault, invalidate and compile all at once.
void threads_test() {
    install_handler();
    write_caller();
    constexpr uint32_t kCount = 64;
    for (uint32_t i = 0; i < kCount; ++i) write_function(i, i);
    const uint64_t shared = kArena + 0x70000;
    *reinterpret_cast<uint64_t*>(shared) = 0;
    const uint64_t touch = kCode + 0x3000;
    assemble(touch, [&](Assembler& code) {
        oaknut::Label loop;
        code.l(loop);
        code.LDR(X3, X1);   // the callbacks answer
        code.dw(0xf8e20040 & ~0x3e0u | 4 << 5);  // ldaddal x2, x0, [x4]
        code.SUBS(X5, X5, 1);
        code.B(NE, loop);
        code.SVC(0);
    });
    std::atomic<uint64_t> added{0};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            Guest guest(t + 1);
            Rng rng{t + 5ull};
            const auto start = Clock::now();
            while (seconds_since(start) < 2) {
                uint64_t sum = 0;
                for (uint64_t i = 0; i < kCount; ++i) sum += 4 * i;
                CHECK(call_functions(guest, 0, kCount, 5) == 5 * sum, "thread %u", t);
                guest->SetRegister(1, kUnmapped + 0x1000 * t);
                guest->SetRegister(2, 1);
                guest->SetRegister(4, shared);
                guest->SetRegister(5, 50);
                CHECK(Has(guest.run(touch), kDone));
                CHECK(guest->GetRegister(3) == mix(kUnmapped + 0x1000 * t));
                added += 50;
                guest->InvalidateCacheRange(rng.chance(50) ? touch : function_at(rng.below(kCount)), 64);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    CHECK(*reinterpret_cast<uint64_t*>(shared) == added);
}

// --- every instruction ------------------------------------------------------------

struct Encoding {
    const char* function;
    const char* name;
    const char* bits;
};
const Encoding kEncodings[] = {
#define INST(function, name, bits) {#function, name, bits},
#include "dynarmic/frontend/A64/decoder/a64.inc"
#undef INST
};

uint64_t interesting(Rng& rng) {
    static const uint64_t values[] = {0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 0x7fffffffffffffff,
                                      0x8000000000000000, ~0ull, 0x3ff0000000000000, 0x7ff0000000000000, 0x7ff8000000000000, 0xfff0000000000000,
                                      0x7ff0000000000001, 0x0010000000000000, 0x000fffffffffffff, 0x3f8000003f800000, 0x7f8000007f800000,
                                      0x7fc000007fc00000, 0x7f8000017fa00000, 0x0080000000800000, 0x4f0000004f000000, 0xcf000000df000000,
                                      0x41e0000000000000, 0x43e0000000000000, 0x3c003c003c003c00, 0x7c007e007c01fc00, 0x0400800003ff0001,
                                      0x7bfffbff3555b800, 0x5bff57ff7800f800, 0x8000800080008000, 0x7fff7fff7fff7fff, 0xff80ff80ff80ff80};
    switch (rng.below(5)) {
    case 0:
    case 1: return values[rng.below(std::size(values))];
    case 2: return rng.next() & 0xff;
    case 3: {  // two ordinary floats, or a double
        const double d = static_cast<double>(static_cast<int64_t>(rng.next()) >> (20 + rng.below(43))) / 64;
        const float f[2] = {static_cast<float>(d), static_cast<float>(static_cast<int>(rng.below(4001)) - 2000) / 8};
        uint64_t v;
        std::memcpy(&v, rng.chance(50) ? static_cast<const void*>(&d) : f, 8);
        return v;
    }
    default: return rng.next();
    }
}

struct OpState {
    std::array<uint64_t, 31> x;
    std::array<Vector, 32> v;
    uint32_t nzcv, fpcr, fpsr;
};

#if defined(__aarch64__) && defined(__linux__)
// Executes one instruction that only works on registers, on the processor.
class Native {
public:
    Native() : code_(static_cast<uint32_t*>(mmap(nullptr, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0))), gen_(code_) {
        // The state's address is at [sp] while the guest's registers are loaded.
        for (int i = 19; i < 31; i += 2) gen_.STP(oaknut::XReg{i}, i == 29 ? X30 : oaknut::XReg{i + 1}, SP, PRE_INDEXED, -16);
        for (int i = 8; i < 16; i += 2) gen_.STP(oaknut::DReg{i}, oaknut::DReg{i + 1}, SP, PRE_INDEXED, -16);
        gen_.MRS(X9, oaknut::SystemReg::FPCR);
        gen_.STP(X9, X9, SP, PRE_INDEXED, -16);
        gen_.STP(X0, X0, SP, PRE_INDEXED, -16);
        gen_.MOV(X30, X0);
        for (int i = 0; i < 32; ++i) gen_.LDR(oaknut::QReg{i}, X30, 256 + 16 * i);
        gen_.LDR(X0, X30, 768);
        gen_.MSR(oaknut::SystemReg::NZCV, X0);
        gen_.LDR(X0, X30, 776);
        gen_.MSR(oaknut::SystemReg::FPCR, X0);
        gen_.LDR(X0, X30, 784);
        gen_.MSR(oaknut::SystemReg::FPSR, X0);
        for (int i = 0; i < 31; ++i) gen_.LDR(oaknut::XReg{i}, X30, 8 * i);
        slot_ = gen_.xptr<uint32_t*>();
        gen_.NOP();
        gen_.STR(X30, SP, 8);
        gen_.LDR(X30, SP);
        for (int i = 0; i < 30; ++i) gen_.STR(oaknut::XReg{i}, X30, 8 * i);
        gen_.LDR(X0, SP, 8);
        gen_.STR(X0, X30, 8 * 30);
        for (int i = 0; i < 32; ++i) gen_.STR(oaknut::QReg{i}, X30, 256 + 16 * i);
        gen_.MRS(X0, oaknut::SystemReg::NZCV);
        gen_.STR(X0, X30, 768);
        gen_.MRS(X0, oaknut::SystemReg::FPSR);
        gen_.STR(X0, X30, 784);
        gen_.ADD(SP, SP, 16);
        gen_.LDP(X9, X10, SP, POST_INDEXED, 16);
        gen_.MSR(oaknut::SystemReg::FPCR, X9);
        for (int i = 14; i >= 8; i -= 2) gen_.LDP(oaknut::DReg{i}, oaknut::DReg{i + 1}, SP, POST_INDEXED, 16);
        for (int i = 29; i >= 19; i -= 2) gen_.LDP(oaknut::XReg{i}, i == 29 ? X30 : oaknut::XReg{i + 1}, SP, POST_INDEXED, 16);
        gen_.RET();
        flush(code_, gen_.xptr<uint32_t*>());
        struct sigaction action {};
        action.sa_handler = [](int) { siglongjmp(undefined_, 1); };
        sigaction(SIGILL, &action, nullptr);
    }
    // False if the processor does not have it.
    bool run(uint32_t word, OpState& state) {
        *slot_ = word;
        flush(slot_, slot_ + 1);
        std::memcpy(memory_, state.x.data(), sizeof state.x);
        std::memcpy(memory_ + 32, state.v.data(), sizeof state.v);
        memory_[96] = state.nzcv;
        memory_[97] = state.fpcr;
        memory_[98] = state.fpsr;
        uint64_t fpcr;
        __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
        if (sigsetjmp(undefined_, 1)) {
            __asm__ volatile("msr fpcr, %0" : : "r"(memory_[99]));  // still the guest's
            return false;
        }
        memory_[99] = fpcr;
        reinterpret_cast<void (*)(uint64_t*)>(code_)(memory_);
        std::memcpy(state.x.data(), memory_, sizeof state.x);
        std::memcpy(state.v.data(), memory_ + 32, sizeof state.v);
        state.nzcv = static_cast<uint32_t>(memory_[96]);
        state.fpsr = static_cast<uint32_t>(memory_[98]);
        return true;
    }

private:
    static void flush(uint32_t* begin, uint32_t* end) { __builtin___clear_cache(reinterpret_cast<char*>(begin), reinterpret_cast<char*>(end)); }
    static inline sigjmp_buf undefined_;
    uint32_t* code_;
    oaknut::CodeGenerator gen_;
    uint32_t* slot_ = nullptr;
    alignas(16) uint64_t memory_[100] = {};
};
#endif

bool starts(const char* name, std::initializer_list<const char*> prefixes) {
    for (const char* prefix : prefixes)
        if (std::strncmp(name, prefix, std::strlen(prefix)) == 0) return true;
    return false;
}

int ops(uint64_t seed, uint32_t count, const char* part) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    Guest guest;
    [[maybe_unused]] unsigned compared = 0, different = 0, fpsr_different = 0;
#if defined(__aarch64__) && defined(__linux__)
    static Native native;
#endif
    auto* const memory = reinterpret_cast<uint64_t*>(kArena);
    for (uint64_t i = 0; i < kArenaSize / 8; ++i) memory[i] = mix(i);
    unsigned slice = 0, slices = 1;
    if (part && std::sscanf(part, "%u/%u", &slice, &slices) == 2 && slices) part = nullptr;
    for (size_t e = 0; e < std::size(kEncodings); ++e) {
        const Encoding& encoding = kEncodings[e];
        const char* const f = encoding.function;
        if ((part && !std::strstr(f, part)) || e % slices != slice) continue;
        const bool accesses_memory = starts(f, {"LD", "ST", "CAS", "PRFM", "AtomicMemory", "Unallocated"});
        // (Those that use the stack pointer or the pc, or leave the instruction.)
        const bool in_registers = !accesses_memory && !starts(f, {"B_", "BL", "BR", "RET", "CBZ", "CBNZ", "TBZ", "TBNZ", "SVC", "BRK", "HINT", "YIELD", "WF", "SEV",
                                                                  "CLREX", "DSB", "DMB", "ISB", "MSR", "MRS", "DC_", "IC_", "ADR"})
                               && std::strcmp(f, "BL") != 0;
        const bool may_use_sp = starts(f, {"ADD_imm", "SUB_imm", "ADDS_imm", "SUBS_imm", "ADD_ext", "SUB_ext", "ADDS_ext", "SUBS_ext", "AND_imm", "ORR_imm", "EOR_imm", "ANDS_imm"});
        for (uint32_t n = 0; n < count; ++n) {
            Rng rng{mix(seed * 1000003 + e) + n};
            uint32_t word = 0;
            for (int i = 0; i < 32; ++i) {
                const char bit = encoding.bits[i];
                word = word << 1 | (bit == '0' ? 0u : bit == '1' ? 1u : static_cast<uint32_t>(rng.next() >> 40 & 1));
            }
            OpState before{};
            for (auto& r : before.x) {
                r = accesses_memory && rng.chance(75) ? kArena + 0x80000 + (rng.below(0x400) << rng.below(5)) : interesting(rng);
                if (accesses_memory && !in(r, kArena, kArenaSize) && r > 0x100000) r &= 0xffff;  // never the program's own memory
            }
            for (auto& r : before.v) r = {interesting(rng), interesting(rng)};
            before.nzcv = rng.below(16) << 28;
            before.fpcr = 0;
            if (rng.chance(40)) before.fpcr |= rng.below(4) << 22;
            if (rng.chance(20)) before.fpcr |= 1u << 24;
            if (rng.chance(20)) before.fpcr |= 1u << 25;
            if (rng.chance(10)) before.fpcr |= 1u << 19;
            if (rng.chance(10)) before.fpcr |= 1u << 26;

            const uint32_t words[2] = {word, 0xd4000001u};
            std::memcpy(reinterpret_cast<void*>(kCode), words, 8);
            guest->InvalidateCacheRange(kCode, 8);
            guest->SetRegisters(before.x);
            guest->SetVectors(before.v);
            guest->SetSP(kArena + 0x80000);
            guest->SetPstate(before.nzcv);
            guest->SetFpcr(before.fpcr);
            guest->SetFpsr(0);
            guest->ClearExclusiveState();
            *guest.config.tpidr_el0 = 0x55;
            guest.env.device = 0;
            guest.env.exception = -1;
            guest.env.exception_pc = 0;
            if (std::getenv("JIT_PRINT_FIRST")) {
                std::printf("%s %08x ...\n", f, word);
                std::fflush(stdout);
            }
            // (Not `run`: an exception behind a branch may repeat for ever.)
            guest->SetPC(kCode);
            guest->Run();
            guest->ClearHalt(kDone | kKick | kStop);

            OpState after{guest->GetRegisters(), guest->GetVectors(), guest->GetPstate() & 0xf0000000u, before.fpcr, guest->GetFpsr() & 0x0800009fu};
            uint64_t h = 0;
            for (const uint64_t r : after.x) h = mix(h ^ r) + 1;
            for (const Vector& r : after.v) h = mix(mix(h ^ r[0]) + r[1]) + 1;
            h = mix(h ^ after.nzcv ^ (after.fpsr & 1u << 27) ^ guest->GetSP());
            h = mix(h ^ guest->GetPC()) ^ mix(guest.env.device + 1) ^ mix(guest.env.exception_pc + static_cast<uint64_t>(guest.env.exception)) ^ mix(*guest.config.tpidr_el0);
            if (accesses_memory) {
                for (uint64_t i = 0; i < kArenaSize / 8; ++i) {
                    if (memory[i] != mix(i)) {
                        h = mix(h ^ i) + memory[i];
                        memory[i] = mix(i);
                    }
                }
            }
            std::printf("%s %08x %016llx %x\n", f, word, ull(h), guest.env.exception + 1);

#if defined(__aarch64__) && defined(__linux__)
            const auto field = [&](int shift) { return (word >> shift & 31) == 31; };
            if (!in_registers || guest.env.exception >= 0 || (may_use_sp && (field(0) || field(5)))) continue;
            OpState expected = before;
            if (!native.run(word, expected)) {
                std::printf("%s %08x is undefined on this processor\n", f, word);
                continue;
            }
            ++compared;
            const bool same = expected.x == after.x && expected.v == after.v && (expected.nzcv & 0xf0000000u) == after.nzcv && !((expected.fpsr ^ after.fpsr) & 1u << 27);
            if (!same) {
                ++different;
                std::printf("DIFFERENT %s %08x fpcr %08x\n", f, word, before.fpcr);
                for (size_t i = 0; i < 31; ++i)
                    if (expected.x[i] != after.x[i]) std::printf("  x%zu %016llx, is %016llx\n", i, ull(expected.x[i]), ull(after.x[i]));
                for (size_t i = 0; i < 32; ++i)
                    if (expected.v[i] != after.v[i])
                        std::printf("  v%zu %016llx %016llx, is %016llx %016llx\n", i, ull(expected.v[i][1]), ull(expected.v[i][0]), ull(after.v[i][1]), ull(after.v[i][0]));
                for (const int shift : {5, 16, 10})
                    std::printf("  operand v%u %016llx %016llx\n", word >> shift & 31, ull(before.v[word >> shift & 31][1]), ull(before.v[word >> shift & 31][0]));
                if ((expected.nzcv & 0xf0000000u) != after.nzcv) std::printf("  nzcv %x, is %x\n", expected.nzcv >> 28, after.nzcv >> 28);
                if ((expected.fpsr ^ after.fpsr) & 1u << 27) std::printf("  qc %u\n", expected.fpsr >> 27 & 1);
            } else if ((expected.fpsr & 0x9f) != (after.fpsr & 0x9f)) {
                ++fpsr_different;
                if (std::getenv("JIT_VERBOSE")) std::printf("FPSR %s %08x fpcr %08x: %02x, is %02x\n", f, word, before.fpcr, expected.fpsr & 0x9f, after.fpsr & 0x9f);
            }
#endif
        }
    }
#if defined(__aarch64__) && defined(__linux__)
    std::fprintf(stderr, "ops: %u compared with the processor: %u different, %u in the exception flags only\n", compared, different, fpsr_different);
#endif
    return different ? 1 : 0;
}

struct Test {
    const char* name;
    void (*run)();
};
const Test kTests[] = {
    {"registers", registers_test},
    {"supervisor", supervisor_test},
    {"interpreter", interpreter_test},
    {"control-registers", control_registers_test},
    {"halt", halt_test},
    {"invalidate", invalidate_test},
    {"faults", faults_test},
    {"precompile", precompile_test},
    {"cache", cache_test},
    {"large-cache", large_cache_test},
    {"threads", threads_test},
};

}  // namespace

int main(int argc, char** argv) {
    if (!map_at(kArena, kArenaSize, PROT_READ | PROT_WRITE) || !map_at(kCode, kCodeSize, PROT_READ | PROT_WRITE)) {
        std::fprintf(stderr, "cannot map the guest's memory\n");
        return 3;
    }
    if (argc > 1 && std::strcmp(argv[1], "ops") == 0)
        return ops(argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1, argc > 3 ? static_cast<uint32_t>(std::atoi(argv[3])) : 8, argc > 4 ? argv[4] : nullptr);
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 12);
    unsigned ran = 0;
    for (const Test& test : kTests) {
        bool wanted = argc == 1;
        for (int i = 1; i < argc; ++i) wanted |= std::strcmp(argv[i], test.name) == 0;
        if (!wanted) continue;
        ++ran;
        g_test = test.name;
        const int before = g_failures;
        const auto start = Clock::now();
        test.run();
        std::printf("%-18s %s (%.1f s)\n", test.name, g_failures == before ? "ok" : "FAILED", seconds_since(start));
    }
    if (!ran) {
        std::fprintf(stderr, "no such test\n");
        return 2;
    }
    if (!g_failures && argc == 1) std::puts("JIT_ARM64_PASS");
    return g_failures ? 1 : 0;
}
