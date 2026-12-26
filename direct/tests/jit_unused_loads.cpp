// Loads whose result nobody uses: into the zero register, or into one that is
// overwritten in the same block (UserConfig::keep_unused_loads). They are how
// compilers write a null check, and a processor reports a fault for them.
// Prefetches, in contrast, never fault.
//
// Three programs:
// - with Dynarmic alone: axrb-jit-unused-loads-test (jit-unused-loads). It looks
//   at what is read, with the option and without.
// - JIT_UNUSED_LOADS_NATIVE, an arm64 library that the HLE runtime runs, as an
//   app would (unused-loads): a SIGSEGV handler, and a page nobody may read.
// - the same for arm64 Linux, a program: the cases against a processor.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <vector>

#ifdef JIT_UNUSED_LOADS_NATIVE
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#else
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>
#endif

namespace {

// x0 is the address, x1 is 32.
struct Case {
    const char* name;
    std::vector<uint32_t> words;
    int first, size;  // the bytes read, from x0 on (size 0: none)
    int writeback;    // what is added to x0
};

const std::vector<Case> kCases = {
    {"ldr xzr, [x0]", {0xf940001f}, 0, 8, 0},
    {"ldr wzr, [x0]", {0xb940001f}, 0, 4, 0},
    {"ldrh wzr, [x0]", {0x7940001f}, 0, 2, 0},
    {"ldrb wzr, [x0]", {0x3940001f}, 0, 1, 0},
    {"ldrsb wzr, [x0]", {0x39c0001f}, 0, 1, 0},
    {"ldrsb xzr, [x0]", {0x3980001f}, 0, 1, 0},
    {"ldrsh wzr, [x0]", {0x79c0001f}, 0, 2, 0},
    {"ldrsh xzr, [x0]", {0x7980001f}, 0, 2, 0},
    {"ldrsw xzr, [x0]", {0xb980001f}, 0, 4, 0},
    {"ldur xzr, [x0, #1]", {0xf840101f}, 1, 8, 0},
    {"ldurb wzr, [x0, #-1]", {0x385ff01f}, -1, 1, 0},
    {"ldtr xzr, [x0]", {0xf840081f}, 0, 8, 0},
    {"ldr xzr, [x0, x1]", {0xf861681f}, 32, 8, 0},
    {"ldrb wzr, [x0, w1, uxtw]", {0x3861481f}, 32, 1, 0},
    {"ldr xzr, [x0], #16", {0xf841041f}, 0, 8, 16},
    {"ldr wzr, [x0, #16]!", {0xb8410c1f}, 16, 4, 16},
    {"ldrb wzr, [x0], #-1", {0x385ff41f}, 0, 1, -1},
    {"ldar xzr, [x0]", {0xc8dffc1f}, 0, 8, 0},
    {"ldarb wzr, [x0]", {0x08dffc1f}, 0, 1, 0},
    {"ldapr wzr, [x0]", {0xb8bfc01f}, 0, 4, 0},
    {"ldxr xzr, [x0]", {0xc85f7c1f}, 0, 8, 0},
    {"ldp xzr, x2, [x0]", {0xa940081f}, 0, 16, 0},
    {"ldp x2, xzr, [x0]", {0xa9407c02}, 0, 16, 0},
    {"ldp wzr, w2, [x0, #8]", {0x2941081f}, 8, 8, 0},
    {"ldp xzr, x2, [x0], #32", {0xa8c2081f}, 0, 16, 32},
    {"ldp x2, xzr, [x0, #16]!", {0xa9c17c02}, 16, 16, 16},
    {"ldnp x2, xzr, [x0]", {0xa8407c02}, 0, 16, 0},
    {"ldpsw xzr, x2, [x0]", {0x6940081f}, 0, 8, 0},
    {"ldr x2, [x0]; mov x2, #1", {0xf9400002, 0xd2800022}, 0, 8, 0},
    {"ldrb w30, [x0]; mov x30, x2", {0x3940001e, 0xaa0203fe}, 0, 1, 0},
    {"ldr x2, [x0]; ldr x2, [x0, #8]; add x2, x2, #1", {0xf9400002, 0xf9400402, 0x91000442}, 0, 16, 0},
    {"ldr x2, [x0]; add x3, x2, #1; mov x2, #1; mov x3, #2", {0xf9400002, 0x91000443, 0xd2800022, 0xd2800043}, 0, 8, 0},
    {"ldr x2, [x0], #8; mov x2, #1", {0xf8408402, 0xd2800022}, 0, 8, 8},
    {"ldp x2, x3, [x0]; mov x2, #1; mov x3, #2", {0xa9400c02, 0xd2800022, 0xd2800043}, 0, 16, 0},
    {"ldp x2, x3, [x0]; mov x3, #2", {0xa9400c02, 0xd2800043}, 0, 16, 0},
    {"ldp x2, x3, [x0], #16; mov x2, #1; mov x3, #2", {0xa8c10c02, 0xd2800022, 0xd2800043}, 0, 16, 16},
    {"ldr b0, [x0]; movi v0.2d, #0", {0x3d400000, 0x6f00e400}, 0, 1, 0},
    {"ldr h0, [x0]; movi v0.2d, #0", {0x7d400000, 0x6f00e400}, 0, 2, 0},
    {"ldr s0, [x0]; movi v0.2d, #0", {0xbd400000, 0x6f00e400}, 0, 4, 0},
    {"ldr d0, [x0]; movi v0.2d, #0", {0xfd400000, 0x6f00e400}, 0, 8, 0},
    {"ldr q0, [x0]; movi v0.2d, #0", {0x3dc00000, 0x6f00e400}, 0, 16, 0},
    {"ldp q0, q1, [x0]; movi v0.2d, #0; movi v1.2d, #0", {0xad400400, 0x6f00e400, 0x6f00e401}, 0, 32, 0},
    {"ld1 {v0.16b}, [x0]; movi v0.2d, #0", {0x4c407000, 0x6f00e400}, 0, 16, 0},
    {"ld1 {v0.s}[1], [x0]; movi v0.2d, #0", {0x0d409000, 0x6f00e400}, 0, 4, 0},
    {"ld1r {v0.4s}, [x0]; movi v0.2d, #0", {0x4d40c800, 0x6f00e400}, 0, 4, 0},
    {"ld2 {v0.16b, v1.16b}, [x0]; movi v0.2d, #0; movi v1.2d, #0", {0x4c408000, 0x6f00e400, 0x6f00e401}, 0, 32, 0},
    {"ld4 {v0.4s, v1.4s, v2.4s, v3.4s}, [x0], #64; movi v0.2d, #0; movi v1.2d, #0; movi v2.2d, #0; movi v3.2d, #0", {0x4cdf0800, 0x6f00e400, 0x6f00e401, 0x6f00e402, 0x6f00e403}, 0, 64, 64},
    {"ldr x2, [x0]", {0xf9400002}, 0, 8, 0},
    {"prfm pldl1keep, [x0]", {0xf9800000}, 0, 0, 0},
    {"prfm pstl1strm, [x0, #8]", {0xf9800411}, 0, 0, 0},
    {"prfum pldl2keep, [x0, #1]", {0xf8801002}, 0, 0, 0},
    {"prfm pldl1keep, [x0, x1]", {0xf8a16800}, 0, 0, 0},
    {"prfm plil1keep, [x0]", {0xf9800008}, 0, 0, 0},
};

#ifdef JIT_UNUSED_LOADS_NATIVE

sigjmp_buf behind;
volatile uintptr_t fault_address = 0;

void on_fault(int, siginfo_t* info, void*) {
    fault_address = reinterpret_cast<uintptr_t>(info->si_addr);
    siglongjmp(behind, 1);
}

int run_test() {
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    auto* const code = static_cast<uint32_t*>(mmap(nullptr, page, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto* const data = static_cast<uint8_t*>(mmap(nullptr, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (code == MAP_FAILED || data == MAP_FAILED) return 1;
    struct sigaction action {}, old {};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, &old);
    const uintptr_t address = reinterpret_cast<uintptr_t>(data) + 2048;
    unsigned failures = 0;
    for (const Case& test : kCases) {
        std::vector<uint32_t> words{0xaa1e03e9};  // mov x9, x30
        words.insert(words.end(), test.words.begin(), test.words.end());
        words.push_back(0xd65f0120);  // ret x9
        std::memcpy(code, words.data(), words.size() * 4);
        __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + words.size()));
        const auto run = reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(code);
        const uintptr_t moved = run(address, 32) - address;
        if (moved != static_cast<uintptr_t>(static_cast<intptr_t>(test.writeback))) {
            std::printf("UNUSED_LOADS_FAIL: %s: x0 moved by %ld\n", test.name, static_cast<long>(moved));
            ++failures;
        }
        mprotect(data, page, PROT_NONE);
        fault_address = 0;
        volatile bool faulted = true;
        if (sigsetjmp(behind, 1) == 0) {
            run(address, 32);
            // The runtime reports a fault behind the translated block, at the
            // latest before a system call. A processor never comes here.
            getppid();
            faulted = false;
        }
        mprotect(data, page, PROT_READ);
        if (faulted != (test.size != 0)) {
            std::printf("UNUSED_LOADS_FAIL: %s: %s\n", test.name, faulted ? "a fault" : "no fault");
            ++failures;
        } else if (faulted && fault_address != address + static_cast<uintptr_t>(static_cast<intptr_t>(test.first))) {
            std::printf("UNUSED_LOADS_FAIL: %s: a fault at x0 + %ld\n", test.name, static_cast<long>(fault_address - address));
            ++failures;
        }
    }
    sigaction(SIGSEGV, &old, nullptr);
    munmap(code, page);
    munmap(data, page);
    std::printf("%s: %zu cases, %u failures\n", failures ? "UNUSED_LOADS_FAIL" : "UNUSED_LOADS_PASS", kCases.size(), failures);
    std::fflush(stdout);
    return failures ? 1 : 0;
}

#else

class Machine final : Dynarmic::A64::UserCallbacks {
public:
    explicit Machine(bool keep) : monitor_(1), jit_(config(keep)) {}

    // The case and, in the same block, a store. False: something is wrong.
    bool run(const Case& test) {
        code_ = test.words;
        code_.push_back(0xf9000085);  // str x5, [x4]
        code_.push_back(0xd4000001);  // svc #0
        jit_.ClearCache();
        jit_.SetRegister(0, kData);
        jit_.SetRegister(1, 32);
        jit_.SetRegister(4, kStored);
        jit_.SetPC(kCode);
        read_.assign(256, false);
        in_order_ = true;
        stored_ = false;
        jit_.Run();
        std::vector<bool> expected(256, false);
        for (int i = 0; i < test.size; ++i) expected[128 + test.first + i] = true;
        reads = 0;
        for (const bool byte : read_) reads += byte;
        return read_ == expected && stored_ && in_order_ && jit_.GetRegister(0) == kData + static_cast<uint64_t>(static_cast<int64_t>(test.writeback));
    }

    unsigned reads = 0;  // bytes

private:
    static constexpr uint64_t kCode = 0x10000, kData = 0x20000, kStored = 0x30000;

    Dynarmic::A64::UserConfig config(bool keep) {
        Dynarmic::A64::UserConfig config;
        config.callbacks = this;
        config.global_monitor = &monitor_;
        config.enable_cycle_counting = false;
        config.define_unpredictable_behaviour = true;
        config.keep_unused_loads = keep;
        return config;
    }
    uint64_t read(uint64_t at, unsigned size) {
        in_order_ = in_order_ && !stored_;
        for (unsigned i = 0; i < size; ++i)
            if (at + i - (kData - 128) < read_.size()) read_[at + i - (kData - 128)] = true;
            else in_order_ = false;
        return 0x5555555555555555;
    }

    std::optional<std::uint32_t> MemoryReadCode(uint64_t vaddr) override {
        const uint64_t i = (vaddr - kCode) / 4;
        return vaddr >= kCode && i < code_.size() ? std::optional<std::uint32_t>(code_[i]) : std::nullopt;
    }
    uint8_t MemoryRead8(uint64_t at) override { return static_cast<uint8_t>(read(at, 1)); }
    uint16_t MemoryRead16(uint64_t at) override { return static_cast<uint16_t>(read(at, 2)); }
    uint32_t MemoryRead32(uint64_t at) override { return static_cast<uint32_t>(read(at, 4)); }
    uint64_t MemoryRead64(uint64_t at) override { return read(at, 8); }
    Dynarmic::A64::Vector MemoryRead128(uint64_t at) override {
        const uint64_t half = read(at, 16);
        return {half, half};
    }
    void MemoryWrite8(uint64_t, uint8_t) override { in_order_ = false; }
    void MemoryWrite16(uint64_t, uint16_t) override { in_order_ = false; }
    void MemoryWrite32(uint64_t, uint32_t) override { in_order_ = false; }
    void MemoryWrite64(uint64_t at, uint64_t) override { stored_ = at == kStored; }
    void MemoryWrite128(uint64_t, Dynarmic::A64::Vector) override { in_order_ = false; }
    void InterpreterFallback(uint64_t, size_t) override { refuse(); }
    void ExceptionRaised(uint64_t, Dynarmic::A64::Exception) override { refuse(); }
    void CallSVC(std::uint32_t) override { jit_.HaltExecution(); }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
    uint64_t GetCNTPCT() override { return 0; }
    void refuse() {
        in_order_ = false;
        jit_.HaltExecution();
    }

    std::vector<uint32_t> code_;
    std::vector<bool> read_;
    bool stored_ = false, in_order_ = true;
    Dynarmic::ExclusiveMonitor monitor_;
    Dynarmic::A64::Jit jit_;
};

int run_test() {
    Machine keeping(true), dropping(false);
    unsigned failures = 0, dropped = 0;
    for (const Case& test : kCases) {
        if (!keeping.run(test)) {
            std::printf("UNUSED_LOADS_FAIL: %s: %u bytes read\n", test.name, keeping.reads);
            ++failures;
        }
        if (!dropping.run(test)) {
            ++dropped;
            if (std::getenv("UNUSED_LOADS_LIST")) std::printf("without the option: %s: %u bytes read instead of %d\n", test.name, dropping.reads, test.size);
        }
    }
    std::printf("%s: %zu cases, %u failures; without the option %u of them are dropped\n", failures ? "UNUSED_LOADS_FAIL" : "UNUSED_LOADS_PASS", kCases.size(), failures, dropped);
    std::fflush(stdout);
    return failures ? 1 : 0;
}

#endif

}  // namespace

#ifdef JIT_UNUSED_LOADS_NATIVE
extern "C" __attribute__((visibility("default"))) int axrb_unused_loads_test() { return run_test(); }
#endif

int main() { return run_test(); }
