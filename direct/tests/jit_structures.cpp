// LD2, LD3, LD4, ST2, ST3 and ST4 (multiple structures) with and without
// UserConfig::whole_structure_accesses (AXRB_DIRECT_STRUCTURES), against a model
// of them: every form at every offset around the border of two pages, of which
// either may be readable and writable, read-only or neither. Compared are the
// registers, the condition flags, the memory and every fault: which element,
// in which order. Once with accesses at the host's addresses, where a fault
// is an exception of the host's processor, with and without the block being
// translated again after it, and once through the memory callbacks only.
//
//   axrb-jit-structures-test             the test, some seconds
//   axrb-jit-structures-test random N    N more random programs of several of them
//   axrb-jit-structures-test time        nanoseconds per instruction

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

namespace {

using Vector = Dynarmic::A64::Vector;

struct Rng {
    uint64_t s;
    uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    uint32_t below(uint32_t n) { return static_cast<uint32_t>((next() >> 20) % n); }
};

// --- memory: pages with different protections -----------------------------------------

constexpr size_t kPage = 0x4000;  // a multiple of any host's
enum Protection : uint8_t { None, ReadOnly, ReadWrite };
// Every pair of neighbours occurs.
constexpr Protection kPages[] = {ReadWrite, ReadWrite, None, ReadWrite, ReadOnly, ReadOnly, None, None, ReadOnly, ReadWrite};
constexpr size_t kPageCount = std::size(kPages);
constexpr size_t kSize = kPage * kPageCount;

uint8_t* g_memory = nullptr;

void protect(bool everything) {
    for (size_t i = 0; i < kPageCount; ++i) {
        const Protection p = everything ? ReadWrite : kPages[i];
#ifdef _WIN32
        DWORD old = 0;
        VirtualProtect(g_memory + i * kPage, kPage, p == ReadWrite ? PAGE_READWRITE : p == ReadOnly ? PAGE_READONLY : PAGE_NOACCESS, &old);
#else
        mprotect(g_memory + i * kPage, kPage, p == ReadWrite ? PROT_READ | PROT_WRITE : p == ReadOnly ? PROT_READ : PROT_NONE);
#endif
    }
}
bool allocate() {
#ifdef _WIN32
    g_memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, kSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    void* p = mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_memory = p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
    return g_memory != nullptr;
}

struct Fault {
    uint64_t offset;
    uint32_t size;
    bool write;
    bool operator==(const Fault&) const = default;
};

bool accessible(uint64_t offset, size_t size, bool write) {
    const uint64_t last = offset + size - 1;
    if (last >= kSize || offset >= kSize) return false;
    const Protection needed = write ? ReadWrite : ReadOnly;
    return kPages[offset / kPage] >= needed && kPages[last / kPage] >= needed;
}

// What the guest sees of memory: the model's, or the one the programs change.
struct State {
    std::array<uint64_t, 31> x{};
    uint64_t sp = 0;
    std::array<Vector, 32> v{};
    uint32_t nzcv = 0;
    std::vector<Fault> faults;
};

// --- the instructions ------------------------------------------------------------------

struct Form {
    bool load;
    unsigned structure;  // elements of one: 2, 3 or 4
    unsigned size;       // log2 of an element's bytes
    bool q;

    unsigned element() const { return 1u << size; }
    unsigned elements() const { return (q ? 16u : 8u) / element(); }
    unsigned bytes() const { return structure * (q ? 16u : 8u); }
    std::string name() const {
        static const char* const kSizes[2][4] = {{"8b", "4h", "2s", "1d"}, {"16b", "8h", "4s", "2d"}};
        return std::string(load ? "ld" : "st") + std::to_string(structure) + "." + kSizes[q][size];
    }
};

std::vector<Form> make_forms() {
    std::vector<Form> forms;
    for (const bool load : {true, false})
        for (const unsigned structure : {2u, 3u, 4u})
            for (unsigned size = 0; size < 4; ++size)
                for (const bool q : {false, true})
                    if (size != 3 || q) forms.push_back({load, structure, size, q});
    return forms;
}

struct Instruction {
    Form form;
    unsigned t = 0;   // the first vector register
    unsigned n = 0;   // the address, 31: SP
    int m = -1;       // -1: no write-back, 31: by the size of the access, or that register

    uint32_t word() const {
        const uint32_t opcode = form.structure == 2 ? 0x8000 : form.structure == 3 ? 0x4000 : 0;
        const uint32_t post = m < 0 ? 0 : 0x00800000u | (static_cast<uint32_t>(m) << 16);
        return 0x0c000000u | (uint32_t(form.q) << 30) | (uint32_t(form.load) << 22) | post | opcode | (form.size << 10) | (n << 5) | t;
    }
};

// As the manual has it: element by element. One that cannot be accessed is a
// fault, is loaded as zero and not stored (what the callbacks below do).
void model(const Instruction& in, State& s, uint8_t* memory) {
    const Form& f = in.form;
    uint64_t& base = in.n == 31 ? s.sp : s.x[in.n];
    const uint64_t address = base;
    uint64_t at = address - reinterpret_cast<uint64_t>(g_memory);
    if (f.load)
        for (unsigned r = 0; r < f.structure && !f.q; ++r) s.v[(in.t + r) % 32][1] = 0;
    for (unsigned e = 0; e < f.elements(); ++e)
        for (unsigned r = 0; r < f.structure; ++r, at += f.element()) {
            uint8_t* const lane = reinterpret_cast<uint8_t*>(s.v[(in.t + r) % 32].data()) + e * f.element();
            const bool ok = accessible(at, f.element(), !f.load);
            if (!ok) s.faults.push_back({at, f.element(), !f.load});
            if (f.load) {
                if (ok) std::memcpy(lane, memory + at, f.element());
                else std::memset(lane, 0, f.element());
            } else if (ok) {
                std::memcpy(memory + at, lane, f.element());
            }
        }
    if (in.m >= 0) base = address + (in.m == 31 ? f.bytes() : s.x[in.m]);
}

// --- Dynarmic --------------------------------------------------------------------------

struct Settings {
    bool whole;       // the option under test
    bool fastmem;     // or only the callbacks
    bool recompile;   // after a fault
};

class Machine final : Dynarmic::A64::UserCallbacks {
public:
    explicit Machine(Settings settings) : monitor_(1), jit_(config(settings)) {}

    void load(std::vector<uint32_t> code) {
        code_ = std::move(code);
        code_.push_back(0xd4000001);  // svc #0
        jit_.ClearCache();
    }
    void run(State& s) {
        faults_ = &s.faults;
        jit_.SetRegisters(s.x);
        jit_.SetSP(s.sp);
        jit_.SetVectors(s.v);
        jit_.SetPstate(s.nzcv);
        jit_.SetPC(kCode);
        jit_.Run();
        s.x = jit_.GetRegisters();
        s.sp = jit_.GetSP();
        s.v = jit_.GetVectors();
        s.nzcv = jit_.GetPstate() & 0xf0000000u;
        if (jit_.GetPC() != kCode + code_.size() * 4) unexpected("pc", jit_.GetPC());
    }

private:
    static constexpr uint64_t kCode = 0x10000;

    Dynarmic::A64::UserConfig config(Settings settings) {
        Dynarmic::A64::UserConfig config;
        config.callbacks = this;
        config.global_monitor = &monitor_;
        if (settings.fastmem) config.fastmem_pointer = 0;
        config.fastmem_address_space_bits = 64;
        config.silently_mirror_fastmem = false;
        config.recompile_on_fastmem_failure = settings.recompile;
        config.enable_cycle_counting = false;
        config.define_unpredictable_behaviour = true;
        config.omit_dead_flags = true;
        config.whole_structure_accesses = settings.whole;
        return config;
    }

    [[noreturn]] static void unexpected(const char* what, uint64_t at) {
        std::printf("JIT_STRUCTURES_FAIL: %s %llx\n", what, static_cast<unsigned long long>(at));
        std::fflush(stdout);
        std::_Exit(1);
    }

    template <typename T>
    T read(uint64_t vaddr) {
        T value{};
        const uint64_t offset = vaddr - reinterpret_cast<uint64_t>(g_memory);
        if (accessible(offset, sizeof(T), false)) std::memcpy(&value, g_memory + offset, sizeof(T));
        else faults_->push_back({offset, sizeof(T), false});
        return value;
    }
    template <typename T>
    void write(uint64_t vaddr, T value) {
        const uint64_t offset = vaddr - reinterpret_cast<uint64_t>(g_memory);
        if (accessible(offset, sizeof(T), true)) std::memcpy(g_memory + offset, &value, sizeof(T));
        else faults_->push_back({offset, sizeof(T), true});
    }

    std::optional<std::uint32_t> MemoryReadCode(uint64_t vaddr) override {
        const uint64_t i = (vaddr - kCode) / 4;
        return vaddr >= kCode && i < code_.size() ? std::optional<std::uint32_t>(code_[i]) : std::nullopt;
    }
    uint8_t MemoryRead8(uint64_t at) override { return read<uint8_t>(at); }
    uint16_t MemoryRead16(uint64_t at) override { return read<uint16_t>(at); }
    uint32_t MemoryRead32(uint64_t at) override { return read<uint32_t>(at); }
    uint64_t MemoryRead64(uint64_t at) override { return read<uint64_t>(at); }
    Vector MemoryRead128(uint64_t at) override { return read<Vector>(at); }
    void MemoryWrite8(uint64_t at, uint8_t v) override { write(at, v); }
    void MemoryWrite16(uint64_t at, uint16_t v) override { write(at, v); }
    void MemoryWrite32(uint64_t at, uint32_t v) override { write(at, v); }
    void MemoryWrite64(uint64_t at, uint64_t v) override { write(at, v); }
    void MemoryWrite128(uint64_t at, Vector v) override { write(at, v); }
    void InterpreterFallback(uint64_t at, size_t) override { unexpected("interpreter", at); }
    void ExceptionRaised(uint64_t at, Dynarmic::A64::Exception) override { unexpected("exception", at); }
    void CallSVC(std::uint32_t) override { jit_.HaltExecution(); }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
    uint64_t GetCNTPCT() override { return 0; }

    std::vector<uint32_t> code_;
    std::vector<Fault>* faults_ = nullptr;
    Dynarmic::ExclusiveMonitor monitor_;
    Dynarmic::A64::Jit jit_;
};

// --- comparing -------------------------------------------------------------------------

constexpr Settings kSettings[] = {{true, true, false}, {true, true, true}, {true, false, false}, {false, true, true}, {false, true, false}, {false, false, false}};
std::string describe(Settings s) {
    return std::string(s.whole ? "with the option" : "without the option") + (!s.fastmem ? ", callbacks" : s.recompile ? ", recompiling" : "");
}

unsigned g_failures = 0;
uint64_t g_runs = 0, g_faulted = 0;

void fail(const std::vector<Instruction>& code, Settings settings, const State& start, const State& got, const State& expected, const char* what) {
    ++g_failures;
    static std::vector<std::string> reported;  // one of each kind
    const std::string kind = what + describe(settings) + code.back().form.name();
    if (reported.size() >= 20 || std::find(reported.begin(), reported.end(), kind) != reported.end()) return;
    reported.push_back(kind);
    std::printf("JIT_STRUCTURES_FAIL: %s, %s:", what, describe(settings).c_str());
    for (const Instruction& in : code) {
        const uint64_t address = in.n == 31 ? start.sp : start.x[in.n];
        std::printf(" %s v%u, [%s%u at page %llu + %llx] %08x;", in.form.name().c_str(), in.t, in.n == 31 ? "sp" : "x", in.n,
                    static_cast<unsigned long long>((address - reinterpret_cast<uint64_t>(g_memory)) / kPage),
                    static_cast<unsigned long long>((address - reinterpret_cast<uint64_t>(g_memory)) % kPage), in.word());
    }
    std::printf("\n");
    for (int i = 0; i < 32; ++i)
        if (got.v[i] != expected.v[i])
            std::printf("  v%d %016llx %016llx, expected %016llx %016llx\n", i, static_cast<unsigned long long>(got.v[i][1]), static_cast<unsigned long long>(got.v[i][0]),
                        static_cast<unsigned long long>(expected.v[i][1]), static_cast<unsigned long long>(expected.v[i][0]));
    std::printf("  %zu faults, expected %zu\n", got.faults.size(), expected.faults.size());
}

// Runs the program from the same state everywhere. `memory`: what is in it before.
void check(std::vector<std::unique_ptr<Machine>>& machines, const std::vector<Instruction>& code, const State& start, const std::vector<uint8_t>& memory) {
    // Only what the program can reach is compared and put back.
    uint64_t low = kSize, high = 0;
    for (const Instruction& in : code) {
        const uint64_t at = (in.n == 31 ? start.sp : start.x[in.n]) - reinterpret_cast<uint64_t>(g_memory);
        low = std::min(low, at >= 256 ? at - 256 : 0), high = std::max(high, std::min<uint64_t>(at + 512, kSize));
    }
    static std::vector<uint8_t> expected_memory(kSize);
    std::memcpy(expected_memory.data() + low, memory.data() + low, high - low);
    State expected = start;
    for (const Instruction& in : code) model(in, expected, expected_memory.data());
    g_faulted += !expected.faults.empty();
    for (size_t i = 0; i < machines.size(); ++i) {
        State got = start;
        machines[i]->run(got);
        ++g_runs;
        const char* what = got.v != expected.v ? "vectors" : got.x != expected.x || got.sp != expected.sp ? "registers" : got.nzcv != expected.nzcv ? "flags" : got.faults != expected.faults ? "faults" : nullptr;
        for (uint64_t page = low / kPage; page <= (high - 1) / kPage; ++page) {
            if (kPages[page] != ReadWrite) continue;  // nothing can have changed there
            const uint64_t from = std::max(low, page * kPage), to = std::min(high, (page + 1) * kPage);
            if (!what && std::memcmp(g_memory + from, expected_memory.data() + from, to - from) != 0) what = "memory";
            std::memcpy(g_memory + from, memory.data() + from, to - from);
        }
        if (what) fail(code, kSettings[i], start, got, expected, what);
    }
}

State random_state(Rng& rng) {
    State s;
    for (auto& x : s.x) x = rng.next();
    for (auto& v : s.v) v = {rng.next(), rng.next()};
    s.sp = reinterpret_cast<uint64_t>(g_memory) + 0x800;
    s.nzcv = rng.below(16) << 28;
    return s;
}

int run_test(uint32_t random_programs) {
    Rng rng{88172645463325252ull + random_programs};
    std::vector<uint8_t> memory(kSize);
    for (auto& byte : memory) byte = static_cast<uint8_t>(rng.next() >> 11);
    std::memcpy(g_memory, memory.data(), kSize);
    protect(false);
    std::vector<std::unique_ptr<Machine>> machines;
    for (const Settings s : kSettings) machines.push_back(std::make_unique<Machine>(s));
    const uint64_t base = reinterpret_cast<uint64_t>(g_memory);

    // Every form from every offset at which it touches both of two pages, or
    // ends or begins with one of them.
    const auto forms = make_forms();
    if (!random_programs)
        for (const Form& form : forms)
            for (const int m : {-1, 31, 3}) {
                Instruction in{form, 30, m == 3 ? 31u : 2u, m};
                for (auto& machine : machines) machine->load({in.word()});
                for (size_t border = 1; border < kPageCount; ++border)
                    for (int offset = -static_cast<int>(form.bytes()) - 1; offset <= 1; offset += m == -1 ? 1 : 5) {
                        State start = random_state(rng);
                        (in.n == 31 ? start.sp : start.x[in.n]) = base + border * kPage + offset;
                        check(machines, {in}, start, memory);
                    }
            }

    // A load that nothing reads: MOVI overwrites all four registers behind it. It
    // has to fault all the same. (Without the option it may not: like any other
    // load whose value is not used, it is dropped.)
    if (!random_programs)
        for (const Form& form : forms) {
            if (!form.load) continue;
            for (size_t i = 0; i < machines.size(); ++i) {
                if (!kSettings[i].whole) continue;
                const Instruction in{form, 4, 2, -1};
                machines[i]->load({in.word(), 0x4f00e404, 0x4f00e405, 0x4f00e406, 0x4f00e407});  // movi v4.16b, #0 to v7
                State start = random_state(rng), expected;
                start.x[2] = base + 6 * kPage - 3;  // the last bytes of a page that can be read, and one that cannot
                expected = start;
                model(in, expected, memory.data());
                for (int r = 4; r < 8; ++r) expected.v[r] = {};
                State got = start;
                machines[i]->run(got);
                ++g_runs;
                if (got.faults != expected.faults || got.v != expected.v) fail({in}, kSettings[i], start, got, expected, "faults of a load that nothing reads");
            }
        }

    // Several in one block, with other registers, some of them again and again,
    // so that code translated after a fault runs, too.
    for (uint32_t i = 0; i < (random_programs ? random_programs : 3000); ++i) {
        std::vector<Instruction> code;
        std::vector<uint32_t> words;
        const uint32_t count = 1 + rng.below(4);
        for (uint32_t k = 0; k < count; ++k) {
            Instruction in{forms[rng.below(static_cast<uint32_t>(forms.size()))], rng.below(32), rng.below(8) ? rng.below(16) : 31u};
            if (rng.below(2)) in.m = rng.below(2) ? 31 : static_cast<int>(16 + rng.below(8));
            code.push_back(in);
            words.push_back(in.word());
        }
        for (auto& machine : machines) machine->load(words);
        for (int run = 0; run < 4; ++run) {
            State start = random_state(rng);
            const auto address = [&] { return base + (1 + rng.below(kPageCount - 1)) * kPage - 100 + rng.below(110); };
            for (int r = 0; r < 16; ++r) start.x[r] = address();
            for (int r = 16; r < 24; ++r) start.x[r] = rng.below(65);
            start.sp = address();
            check(machines, code, start, memory);
        }
    }
    std::printf("%s: %llu runs, %llu programs with faults\n", g_failures ? "JIT_STRUCTURES_FAIL" : "JIT_STRUCTURES_PASS", static_cast<unsigned long long>(g_runs),
                static_cast<unsigned long long>(g_faulted));
    return g_failures ? 1 : 0;
}

int run_time() {
    protect(true);
    Machine with({true, true, true}), without({false, true, true});
    for (const Form& form : make_forms()) {
        double best[2] = {1e9, 1e9};
        const uint32_t base = 0xaa0003e2;                   // mov x2, x0
        std::vector<uint32_t> code = {base};
        // Each to or from registers of its own: what no one reads is not computed.
        for (unsigned i = 0; i < 8; ++i) code.push_back(Instruction{form, 4 * i, 2, 31}.word());
        code.push_back(0xf1000421);                         // subs x1, x1, #1
        code.push_back(0x54000001 | ((static_cast<uint32_t>(0 - static_cast<int>(code.size())) & 0x7ffff) << 5));  // b.ne
        with.load(code);
        without.load(code);
        for (int round = 0; round < 15; ++round)
            for (const int on : {0, 1}) {
                State s;
                s.x[0] = reinterpret_cast<uint64_t>(g_memory) + 0x100;
                s.x[1] = 5000;
                const auto start = std::chrono::steady_clock::now();
                (on ? with : without).run(s);
                const std::chrono::duration<double, std::nano> took = std::chrono::steady_clock::now() - start;
                best[on] = std::min(best[on], took.count() / 40000);
            }
        std::printf("%-8s %7.2f -> %6.2f ns  (%.1fx)\n", form.name().c_str(), best[0], best[1], best[0] / best[1]);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (!allocate()) {
        std::printf("JIT_STRUCTURES_FAIL: no memory\n");
        return 1;
    }
    const std::string command = argc > 1 ? argv[1] : "";
    if (command == "time") return run_time();
    return run_test(command == "random" && argc > 2 ? static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 0)) : 0);
}
