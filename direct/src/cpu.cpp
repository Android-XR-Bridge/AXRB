#include "cpu.h"
#include "code_areas.h"
#include "code_ranges.h"
#include "cpu_engine.h"
#include "kernel.h"

#include "code_store.h"
#include "jit_warm.h"
#include "log.h"
#include "memory.h"
#include "platform/atomics.h"
#include "platform/faults.h"

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <cstdlib>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include <shared_mutex>

namespace axrb {
using namespace linux_abi;
using Dynarmic::HaltReason;

namespace {

constexpr HaltReason kHaltSvc = HaltReason::UserDefined1;
constexpr HaltReason kHaltKick = HaltReason::UserDefined2;
constexpr HaltReason kHaltException = HaltReason::UserDefined3;
constexpr HaltReason kHaltInvalidate = HaltReason::UserDefined4;

constexpr uint64_t kCntFrq = 19200000;  // Qualcomm-class counter frequency

thread_local GuestThread* t_current = nullptr;

// Host functions and their trampolines. The table never moves: translated
// code reads entries without a lock (registration only appends, under the lock,
// and publishes the new count afterwards).
constexpr uint32_t kMaxHostFunctions = 1 << 17;
struct HostEntry {
    HostFunction fn;
    // fn itself where it is a plain function (abi.h's bind), else a call of it.
    void (*direct)(HostCall&) = nullptr;
    HostCallMode mode = HostCallMode::RunLoop;
    std::atomic<HostCallGate> gate{nullptr};  // set_host_call_gate
};
std::shared_mutex g_functions_lock;
std::vector<std::string> g_function_names;
HostEntry* g_functions = new HostEntry[kMaxHostFunctions];
std::atomic<uint32_t> g_function_count{0};
uint64_t g_trampolines = 0;
uint64_t g_return_trap = 0;

std::unordered_map<std::string, uint32_t> g_named;          // name -> function id
std::unordered_map<uint64_t, uint32_t> g_named_by_address;  // stub string address -> id

std::mutex g_cpus_lock;
std::set<GuestCpu*> g_cpus;
// The translators of ended threads, the latest last (g_cpus_lock). They hear of
// changed code like those of threads that sleep. (Never destroyed: at the end
// of the process other threads may still run.)
struct KeptCpu {
    GuestCpu* cpu = nullptr;
    void* memory = nullptr;  // of the GuestThread, destroyed
    uint64_t routine = 0;    // where the thread started
    bool taken = false;      // a new GuestThread is there, and will attach
};
std::vector<KeptCpu>& g_kept = *new std::vector<KeptCpu>();

std::function<std::string(uint64_t)> g_describer;

std::atomic<uint64_t> g_compiled{0}, g_compile_ns{0}, g_precompiled{0}, g_cache_clears{0};
// Speculative translation stops while less than this much code cache is free,
// so it never causes the cache to be discarded.
constexpr size_t kCodeCacheSize = 1024ull << 20;
constexpr size_t kPrecompileReserve = 512ull << 20;
// A thread that translated more than this takes its translator with it.
constexpr size_t kMaxKeptCode = 2ull << 20;
// Set on the translator thread while it compiles: the highest address it could not read.
thread_local bool t_precompiling = false;
thread_local uint64_t t_unreadable = 0;

// Whether this is the HLE runtime (configure_hle_cpu).
std::atomic<bool> g_hle_cpu{false};

std::mutex g_processor_lock;
std::vector<bool> g_processor_used;
constexpr size_t kProcessors = 512;
// The HLE runtime has a few more: the first half of them for Java threads that
// call native code, all of them for its own threads that call the app.
constexpr size_t kExtraProcessors = 32;
size_t processor_count() { return kProcessors + (g_hle_cpu.load() ? kExtraProcessors : 0); }
// How many threads the HLE runtime lets the app start. AXRB_DIRECT_THREAD_LIMIT
// lowers it, to test what happens at the limit without the memory of 512.
size_t thread_limit() {
    static const size_t limit = [] {
        const char* text = std::getenv("AXRB_DIRECT_THREAD_LIMIT");
        return text ? std::clamp<size_t>(std::strtoull(text, nullptr, 10), 1, kProcessors) : kProcessors;
    }();
    return limit;
}

// The first free one below `limit`, or -1.
int allocate_processor(size_t limit) {
    std::lock_guard<std::mutex> held(g_processor_lock);
    if (g_processor_used.empty()) g_processor_used.resize(processor_count());
    for (size_t i = 0; i < limit; ++i)
        if (!g_processor_used[i]) {
            g_processor_used[i] = true;
            return static_cast<int>(i);
        }
    return -1;
}

void release_processor(int id) {
    std::lock_guard<std::mutex> held(g_processor_lock);
    if (id >= 0 && static_cast<size_t>(id) < g_processor_used.size()) g_processor_used[id] = false;
}

Dynarmic::ExclusiveMonitor& monitor() {
    static Dynarmic::ExclusiveMonitor instance(processor_count());
    return instance;
}

}  // namespace

uint64_t cntfrq() { return kCntFrq; }
uint64_t cntpct() {
    static const uint64_t f = static_cast<uint64_t>(ticks_per_second());
    const uint64_t ticks = static_cast<uint64_t>(ticks_now());
    return (ticks / f) * kCntFrq + (ticks % f) * kCntFrq / f;
}

GuestThread* current_thread() { return t_current; }
void set_current_thread(GuestThread* thread) { t_current = thread; }

// ---------------------------------------------------------------------------
// One thread's processor.

// AXRB_DIRECT_HOOK=<library>+<hex offset>[,...]: one-shot breakpoints in guest
// code for diagnostics. The first thread that reaches one logs its arguments
// and frame chain; the original instruction is then put back.
namespace {
constexpr uint32_t kHookBrk = 0xd4200000u | (0xa8b << 5);  // brk #0xa8b
struct GuestHook {
    std::string label;
    uint32_t original;
};
std::mutex g_hooks_lock;
std::unordered_map<uint64_t, GuestHook> g_hooks;
}  // namespace

void arm_guest_hooks(const std::string& library, uint64_t base) {
    const char* spec = std::getenv("AXRB_DIRECT_HOOK");
    if (!spec || !*spec) return;
    for (std::string rest = spec; !rest.empty();) {
        const size_t comma = rest.find(',');
        const std::string item = rest.substr(0, comma);
        rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
        const size_t plus = item.rfind('+');
        if (plus == std::string::npos || item.substr(0, plus) != library) continue;
        const uint64_t address = base + std::strtoull(item.c_str() + plus + 1, nullptr, 16);
        uint32_t original;
        if (!guest_read(address, &original, 4)) continue;
        {
            std::lock_guard<std::mutex> held(g_hooks_lock);
            g_hooks[address] = {item, original};
        }
        if (!address_space().patch(address, &kHookBrk, 4)) continue;
        invalidate_code(address, 4);
        LOGI("cpu", "hook armed at %s", item.c_str());
    }
}

// True when `pc` was a hook: it is logged and disarmed, and the thread resumes there.
static bool hit_guest_hook(GuestThread& t, uint64_t pc) {
    GuestHook hook;
    {
        std::lock_guard<std::mutex> held(g_hooks_lock);
        auto it = g_hooks.find(pc);
        if (it == g_hooks.end()) return false;
        hook = it->second;
        auto* word = reinterpret_cast<uint32_t*>(pc);
        if (*word == kHookBrk) {
            address_space().patch(pc, &hook.original, 4);
            std::string out = "hook " + hook.label + " on [" + std::to_string(t.tid) + "] " + t.name + ":";
            char line[96];
            for (int i = 0; i < 29; ++i) {
                std::snprintf(line, sizeof line, " x%d=%llx", i, static_cast<unsigned long long>(get_reg(t, i)));
                out += line;
            }
            out += "\n      lr " + describe_address(get_reg(t, 30));
            for (int i = 19; i < 29; ++i) {  // objects in callee-saved registers: their vtables
                uint64_t first = 0;
                if (guest_read(get_reg(t, i), &first, 8))
                    out += "\n      [x" + std::to_string(i) + "] " + describe_address(first);
            }
            uint64_t fp = get_reg(t, 29);
            for (int depth = 0; depth < 16 && fp; ++depth) {
                uint64_t frame[2];
                if (!guest_read(fp, frame, sizeof frame) || frame[0] <= fp) break;
                out += "\n      at " + describe_address(frame[1]);
                fp = frame[0];
            }
            log_write(LogLevel::Info, "cpu", "%s", out.c_str());
        }
    }
    invalidate_code(pc, 4);
    return true;
}

// AXRB_DIRECT_CALL_STATS=1: calls per host function (host_call_stats).
static const bool g_call_stats = [] {
    const char* v = std::getenv("AXRB_DIRECT_CALL_STATS");
    return v && v[0] == '1';
}();
static std::atomic<uint64_t>* g_call_counts = new std::atomic<uint64_t>[1 << 17]();

static std::atomic<bool> g_top_byte_ignore{true};
static std::atomic<bool> g_join_flushes{false};  // code_ranges.h
void set_top_byte_ignore(bool enabled) { g_top_byte_ignore.store(enabled); }
void configure_hle_cpu(bool top_byte_ignore) {
    g_hle_cpu.store(true);
    g_top_byte_ignore.store(top_byte_ignore);
    // Translations of an app's generated code that did not change are kept
    // (code_areas.h). AXRB_DIRECT_CODE_AREAS=0: discard them at every mprotect.
    // Digitalis does not read guest code through MemoryReadCode.
    const char* keep = std::getenv("AXRB_DIRECT_CODE_AREAS");
    const char* translator = std::getenv("AXRB_DIRECT_TRANSLATOR");
    keep_code_areas(!(keep && keep[0] == '0') && (!translator || !*translator || !std::strcmp(translator, "dynarmic")));
    // AXRB_DIRECT_JOIN_FLUSHES=0: every flushed line stays an entry of its own.
    const char* join = std::getenv("AXRB_DIRECT_JOIN_FLUSHES");
    g_join_flushes.store(!(join && join[0] == '0'));
}
bool host_call_in_jit() { return t_current && t_current->in_jit_call; }

// Translators that are kept for new threads (AXRB_DIRECT_KEEP_TRANSLATORS).
static size_t max_kept_cpus() {
    static const size_t count = [] {
        const char* v = std::getenv("AXRB_DIRECT_KEEP_TRANSLATORS");
        return static_cast<size_t>(v && *v ? std::clamp(std::atoi(v), 0, 64) : 8);
    }();
    return g_hle_cpu.load(std::memory_order_relaxed) ? count : 0;
}
bool keeps_translators() { return max_kept_cpus() != 0; }

// AXRB_DIRECT_TRACE=hle: every host function call, with the caller.
static void trace_host_call(uint32_t id) {
    GuestThread* t = current_thread();
    // AXRB_DIRECT_TRACE_THREAD=<name>[,<name>...]: only the threads whose names start with one.
    static const std::vector<std::string> only = [] {
        std::vector<std::string> names;
        const char* list = std::getenv("AXRB_DIRECT_TRACE_THREAD");
        for (std::string rest = list ? list : ""; !rest.empty();) {
            const size_t comma = rest.find(',');
            names.push_back(rest.substr(0, comma));
            rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
        }
        return names;
    }();
    if (!only.empty()) {
        bool match = false;
        for (const std::string& n : only) match |= t && t->name.compare(0, n.size(), n) == 0;
        if (!match) return;
    }
    // AXRB_DIRECT_TRACE_ONLY=<function name part>: only those calls.
    static const char* only_fn = std::getenv("AXRB_DIRECT_TRACE_ONLY");
    if (only_fn && *only_fn && g_function_names[id].find(only_fn) == std::string::npos) return;
    const uint64_t lr = t && t->cpu ? get_reg(*t, 30) : 0;
    log_write(LogLevel::Trace, "hle", "[%d] %s from %s", t ? t->tid : 0, g_function_names[id].c_str(), describe_address(lr).c_str());
    // AXRB_DIRECT_TRACE_STACK=<function name part>: the frame-pointer chain of those calls.
    static const char* stack_of = std::getenv("AXRB_DIRECT_TRACE_STACK");
    if (stack_of && *stack_of && t && t->cpu && g_function_names[id].find(stack_of) != std::string::npos) {
        uint64_t fp = get_reg(*t, 29);
        for (int depth = 0; depth < 16 && fp; ++depth) {
            uint64_t frame[2];
            if (!guest_read(fp, frame, sizeof frame) || frame[0] <= fp) break;
            log_write(LogLevel::Trace, "hle", "      at %s", describe_address(frame[1]).c_str());
            fp = frame[0];
        }
    }
}

class GuestCpu final : public Dynarmic::A64::UserCallbacks {
public:
    explicit GuestCpu(GuestThread& thread) : processor_id(thread.processor_id), thread_(thread) {
        Dynarmic::A64::UserConfig config;
        config.callbacks = this;
        config.processor_id = static_cast<size_t>(thread.processor_id);
        config.global_monitor = &monitor();
        config.fastmem_pointer = 0;  // identity mapping: host address == guest address
        // No range check before each access: the translator clears the top byte
        // (TBI), and x86-64 faults on every address from 2^47 up anyway, which
        // Dynarmic's fastmem handler turns into the slow path. (With 48 bits,
        // every load and store tested the address first.)
        config.fastmem_address_space_bits = 64;
        config.silently_mirror_fastmem = false;
        config.recompile_on_fastmem_failure = true;
        // A load whose result nobody uses can be a null check: it is made.
        config.keep_unused_loads = g_hle_cpu.load();
        config.fastmem_exclusive_access = true;
        config.top_byte_ignore = g_top_byte_ignore.load();
        // Blocks continue behind conditional branches forwards (side exits):
        // AXRB_DIRECT_BLOCK_EXITS=<n> such branches per block (0: a block ends
        // at every branch), AXRB_DIRECT_BLOCK_SIZE=<instructions>.
        static const unsigned side_exits = [] {
            const char* v = std::getenv("AXRB_DIRECT_BLOCK_EXITS");
            return v ? static_cast<unsigned>(std::atoi(v)) : 0u;
        }();
        static const unsigned block_size = [] {
            const char* v = std::getenv("AXRB_DIRECT_BLOCK_SIZE");
            return v && std::atoi(v) > 0 ? static_cast<unsigned>(std::atoi(v)) : 64u;
        }();
        // Guest calls and returns as host calls and returns (see
        // UserConfig::guest_call_stack). AXRB_DIRECT_CALL_STACK=0: the lookup
        // of every return instead.
        // On by default for the HLE runtime (configure_hle_cpu), where it was
        // measured and tested (the ART-based mode runs Android's own longjmp-
        // and signal-heavy runtime: =1 enables it there).
        static const int call_stack = [] {
            const char* v = std::getenv("AXRB_DIRECT_CALL_STACK");
            return v && (v[0] == '0' || v[0] == '1') ? v[0] - '0' : -1;
        }();
        config.guest_call_stack = call_stack >= 0 ? call_stack == 1 : g_hle_cpu.load();
        // AXRB_DIRECT_SITE_DISPATCH=1: every indirect branch (BR, BLR) keeps
        // its last target and jumps there itself (see
        // UserConfig::indirect_branch_site_cache). Off unless set.
        static const bool site_dispatch = [] {
            const char* v = std::getenv("AXRB_DIRECT_SITE_DISPATCH");
            return v && v[0] == '1';
        }();
        config.indirect_branch_site_cache = site_dispatch;
        // Condition flags nothing reads are not stored (see
        // UserConfig::omit_dead_flags). AXRB_DIRECT_DEAD_FLAGS=1: store them.
        // The ART-based mode stores them.
        static const bool store_dead_flags = [] {
            const char* v = std::getenv("AXRB_DIRECT_DEAD_FLAGS");
            return v && v[0] == '1';
        }();
        config.omit_dead_flags = g_hle_cpu.load() && !store_dead_flags;
        // What the translator notes about its code in tables an eighth as large
        // (see UserConfig::compact_tables). AXRB_DIRECT_COMPACT_TABLES=0: in
        // hash maps, as in the ART-based mode; =check: in both, compared at
        // every use, and the program ends at the first difference.
        static const char compact_tables = [] {
            const char* v = std::getenv("AXRB_DIRECT_COMPACT_TABLES");
            return v ? v[0] : '1';
        }();
        config.compact_tables = g_hle_cpu.load() && compact_tables != '0';
        config.check_compact_tables = compact_tables == 'c';
        // What code that was changed leaves in those tables is forgotten, or
        // every further change takes longer (see UserConfig::forget_dead_links).
        // AXRB_DIRECT_DEAD_LINKS=1: kept, as in the ART-based mode.
        static const bool keep_dead_links = [] {
            const char* v = std::getenv("AXRB_DIRECT_DEAD_LINKS");
            return v && v[0] == '1';
        }();
        config.forget_dead_links = g_hle_cpu.load() && !keep_dead_links;
        // LDXR/STXR loops that are one atomic operation become one (see
        // UserConfig::exclusive_loops_as_atomics). IL2CPP's write barrier and
        // reference counts are such loops. AXRB_DIRECT_ATOMIC_LOOPS=0: off.
        static const bool atomic_loops = [] {
            const char* v = std::getenv("AXRB_DIRECT_ATOMIC_LOOPS");
            return !(v && v[0] == '0');
        }();
        config.exclusive_loops_as_atomics = g_hle_cpu.load() && atomic_loops;
        // A thread's translator makes the routines for accesses that fault when
        // a block needs them, not all at its start (see
        // UserConfig::memory_fallbacks_on_demand), and the first thread's builds
        // the decoder's table the fast way. AXRB_DIRECT_FAST_THREAD_START=0: off.
        static const bool fast_thread_start = [] {
            const char* v = std::getenv("AXRB_DIRECT_FAST_THREAD_START");
            return !(v && v[0] == '0');
        }();
        config.memory_fallbacks_on_demand = g_hle_cpu.load() && fast_thread_start;
        if (config.memory_fallbacks_on_demand) Dynarmic::A64::PrepareDecoder();
        // Rounding, narrowing and estimate instructions that were a C++ call
        // per value (see UserConfig::inline_slow_forms). Native image, audio
        // and video code uses them. AXRB_DIRECT_INLINE_FORMS=0: off.
        static const bool inline_forms = [] {
            const char* v = std::getenv("AXRB_DIRECT_INLINE_FORMS");
            return !(v && v[0] == '0');
        }();
        config.inline_slow_forms = g_hle_cpu.load() && inline_forms;
        // LD2 to LD4, ST2 and ST4 access memory in whole vectors (see
        // UserConfig::whole_structure_accesses); where that faults, the
        // callbacks below get the elements one by one, as without it.
        // AXRB_DIRECT_STRUCTURES=0: off.
        static const bool structures = [] {
            const char* v = std::getenv("AXRB_DIRECT_STRUCTURES");
            return !(v && v[0] == '0');
        }();
        config.whole_structure_accesses = g_hle_cpu.load() && structures;
        // SQDMLAL, SQRSHL and others that would be an illegal instruction.
        config.all_saturating_instructions = g_hle_cpu.load();
        config.block_side_exits = side_exits;
        config.block_instruction_limit = block_size;
        config.recompile_on_exclusive_fastmem_failure = true;
        config.tpidr_el0 = &thread.tpidr;
        config.tpidrro_el0 = &tpidrro_;
        config.cntfrq_el0 = static_cast<uint32_t>(kCntFrq);
        config.ctr_el0 = 0x8444c004;   // 64-byte lines, IDC/DIC clear
        config.dczid_el0 = 0x14;       // DZP: DC ZVA prohibited, so memset avoids it
        config.hook_data_cache_operations = true;
        // YIELD is a no-op, as on the processor itself. Engines put it in the
        // spin loops of their worker threads; as a callback that gave up the
        // time slice, every iteration was a Windows system call and a spin
        // meant for microseconds kept a core busy for far longer.
        // AXRB_DIRECT_HOOK_HINTS=1 restores the callbacks.
        static const bool hook_hints = [] {
            const char* v = std::getenv("AXRB_DIRECT_HOOK_HINTS");
            return v && v[0] == '1';
        }();
        config.hook_hint_instructions = hook_hints;
        config.enable_cycle_counting = false;
        config.wall_clock_cntpct = true;
        config.define_unpredictable_behaviour = true;
        // Only the code in use is committed. A game engine's main thread can
        // translate a few hundred thousand blocks, over 256 MiB of code; a full
        // cache discards every translation at once, a long stall.
        config.code_cache_size = kCodeCacheSize;
        // Exclusive stores. Without the global monitor one is a host
        // compare-and-swap against the value the paired exclusive load saw (as
        // QEMU's user mode does): atomic and cheap, but it succeeds when other
        // threads changed the value and restored it in between (ABA). Code
        // relies on that store failing: a lock-free free list pops with
        //     ldaxr x0, [head] ; ldr x1, [x0] ; stlxr w2, x1, [head]
        // and with the head popped and pushed back in between, x1 is a node
        // that is no longer the next one, in use or linked elsewhere (Unity's
        // allocator has this sequence; direct/tests/jitfuzz, "exclusive" and
        // "exclusive-stress", show the store succeeding and the list breaking).
        // With the monitor every exclusive store by another thread to the
        // address fails the pending one. There is no lock the threads share:
        // each address hashes to a slot (ExclusiveMonitor::reservation_slots),
        // an epoch counter a load records and a store requires unchanged,
        // holds while it compares and stores the value, and advances if it
        // stored, which ends the other threads' reservations. A pair is two
        // locked instructions instead of one ("exclusive-bench").
        // AXRB_DIRECT_STRICT_EXCLUSIVE=1: the monitor, =0: compare-and-swap
        // only (to measure what the monitor costs). Unset: the monitor for the
        // HLE runtime (configure_hle_cpu), whatever AXRB_DIRECT_TBI says; the
        // ART-based mode keeps the compare-and-swap it was measured with.
        // Neither notices a plain (non-exclusive) store of the same value.
        static const int strict_setting = [] {
            const char* v = std::getenv("AXRB_DIRECT_STRICT_EXCLUSIVE");
            return v && (v[0] == '0' || v[0] == '1') ? v[0] - '0' : -1;
        }();
        const bool strict_exclusive = strict_setting >= 0 ? strict_setting == 1 : g_hle_cpu.load();
        static std::once_flag exclusive_logged;
        std::call_once(exclusive_logged, [&] {
            LOGI("cpu", "exclusive stores: %s", strict_exclusive ? "global monitor" : "compare-and-swap only (ABA unnoticed)");
        });
        if (!strict_exclusive) {
            config.unsafe_optimizations = true;
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
        }
        // Floating point. Results of arithmetic are the processor's own either
        // way (IEEE 754); what differs between ARM and x86 is which NaN an
        // operation on NaNs returns, and following ARM's rule exactly costs a
        // test and a branch after every operation (a fifth of the time of
        // vector code). By default the host's NaN is taken, as other ARM
        // translators do for games. AXRB_DIRECT_FAST_FP=0: ARM's NaNs exactly;
        // =2: also the host's reciprocal estimates, whose values differ from
        // an ARM processor's (more accurate, but not bit-identical).
        static const int fast_fp = [] {
            const char* v = std::getenv("AXRB_DIRECT_FAST_FP");
            return v && v[0] >= '0' && v[0] <= '2' ? v[0] - '0' : 1;
        }();
        if (fast_fp >= 1) {
            config.unsafe_optimizations = true;
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_InaccurateNaN |
                                    Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        }
        if (fast_fp >= 2) config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_ReducedErrorFP;
        // For tests: which of this processor's features translated code may use,
        // by the bits of Dynarmic's HostFeature (hexadecimal).
        if (g_hle_cpu.load()) {
            static const uint64_t features = [] {
                const char* v = std::getenv("AXRB_DIRECT_HOST_FEATURES");
                return v && *v ? std::strtoull(v, nullptr, 16) : ~0ull;
            }();
            config.host_features = features;
        }
        // Blocks of earlier starts, if the runtime opened a store (HLE only).
        block_store_ = code_store_attach(config);
        jit_ = std::make_unique<CpuEngine>(config, thread);
        empty_ = jit_->CodeCacheUsed();
        registers_ = {jit_->register_file(), jit_->stack_pointer(), jit_->vector_file()};
        std::lock_guard<std::mutex> held(g_cpus_lock);
        g_cpus.insert(this);
    }
    ~GuestCpu() override {
        {
            std::lock_guard<std::mutex> held(g_cpus_lock);
            g_cpus.erase(this);
        }
        // The translator thread may still be compiling for this thread.
        visit_lock_.lock();
        visit_lock_.unlock();
    }

    const int processor_id;  // the code has it too
    CpuEngine& jit() { return *jit_; }
    const HostCall::Registers& registers() const { return registers_; }

    // Held by the translator thread (visit_cpu) while it compiles for the thread.
    bool try_lock_visit() { return visit_lock_.try_lock(); }
    void unlock_visit() { visit_lock_.unlock(); }
    GuestThread& thread() { return thread_; }

    // Compiles ahead of execution, on the translator thread while this thread
    // runs or waits.
    AheadCompiler::Result precompile(uint64_t pc, uint32_t fpcr) {
        if (!address_space().check(pc, 4, PROT_EXEC_)) return AheadCompiler::Skipped;
        t_precompiling = true;
        t_unreadable = 0;
        const auto result = jit_->Precompile(pc, fpcr, kPrecompileReserve);
        t_precompiling = false;
        if (result == CpuEngine::PrecompileResult::Busy) return AheadCompiler::Busy;
        if (result != CpuEngine::PrecompileResult::Compiled) return AheadCompiler::Skipped;
        g_precompiled.fetch_add(1, std::memory_order_relaxed);
        // The block ran into memory that is no longer mapped: its translation
        // would raise a fault even if code is mapped there later.
        if (t_unreadable >= pc) {
            jit_->InvalidateCacheRange(pc, t_unreadable + 4 - pc);
            return AheadCompiler::Skipped;
        }
        return AheadCompiler::Compiled;
    }

    // Why the last Run stopped, beyond the halt reason.
    uint32_t svc_imm = 0;
    struct PendingException {
        int signal = 0;
        int code = 0;
        uint64_t address = 0;
        uint64_t pc = 0;
    } exception;

    void queue_invalidation(uint64_t addr, uint64_t len) {
        std::lock_guard<std::mutex> held(invalidate_lock_);
        invalidations_.add(addr, len, g_join_flushes.load(std::memory_order_relaxed));
        jit_->HaltExecution(kHaltInvalidate);
    }

    // --- Between two threads (g_kept) -----------------------------------------
    // What must not outlast the thread, beyond the state Recycle clears: blocks
    // that raise a fault where no code could be read (code may be mapped there
    // later), and whatever a signal handler that never returned left undone.
    void do_not_keep() { keep_ = false; }
    bool can_be_kept() const { return keep_ && jit_->Recyclable() && code_size() <= kMaxKeptCode; }
    // Of the guest code it translated, without what every translator starts with.
    size_t code_size() const { return jit_->CodeCacheUsed() - std::min(jit_->CodeCacheUsed(), empty_); }
    void recycle() {
        std::lock_guard<std::mutex> held(invalidate_lock_);
        jit_->Recycle();
        if (!invalidations_.ranges.empty()) jit_->HaltExecution(kHaltInvalidate);
        svc_imm = 0;
        exception = {};
        tpidrro_ = 0;
    }
    void lock_visit() { visit_lock_.lock(); }

    void apply_invalidations() {
        std::vector<CodeRanges::Range> ranges;
        {
            std::lock_guard<std::mutex> held(invalidate_lock_);
            ranges.swap(invalidations_.ranges);
        }
        for (const auto& range : ranges) jit_->InvalidateCacheRange(range.first, range.length());
    }

    // --- Dynarmic callbacks ---------------------------------------------------
    std::optional<uint32_t> MemoryReadCode(Dynarmic::A64::VAddr vaddr) override {
        uint32_t word = 0;
        // File-backed pages become committed before their contents have been
        // copied. Synchronize with the loader instead of decoding transient zeros.
        if (!address_space().populate(vaddr, 4) ||
            !(code_areas_in_use() ? read_area_code(vaddr, word) : guest_read(vaddr, &word, 4))) {
            if (t_precompiling) t_unreadable = std::max(t_unreadable, vaddr);
            else do_not_keep();
            return std::nullopt;
        }
        return word;
    }
    uint8_t MemoryRead8(Dynarmic::A64::VAddr vaddr) override { return read<uint8_t>(vaddr); }
    uint16_t MemoryRead16(Dynarmic::A64::VAddr vaddr) override { return read<uint16_t>(vaddr); }
    uint32_t MemoryRead32(Dynarmic::A64::VAddr vaddr) override { return read<uint32_t>(vaddr); }
    uint64_t MemoryRead64(Dynarmic::A64::VAddr vaddr) override { return read<uint64_t>(vaddr); }
    Dynarmic::A64::Vector MemoryRead128(Dynarmic::A64::VAddr vaddr) override {
        Dynarmic::A64::Vector v{};
        if (!guest_read(untag(vaddr), v.data(), 16)) fault(vaddr, false);
        return v;
    }
    void MemoryWrite8(Dynarmic::A64::VAddr vaddr, uint8_t value) override { write(vaddr, value); }
    void MemoryWrite16(Dynarmic::A64::VAddr vaddr, uint16_t value) override { write(vaddr, value); }
    void MemoryWrite32(Dynarmic::A64::VAddr vaddr, uint32_t value) override { write(vaddr, value); }
    void MemoryWrite64(Dynarmic::A64::VAddr vaddr, uint64_t value) override { write(vaddr, value); }
    void MemoryWrite128(Dynarmic::A64::VAddr vaddr, Dynarmic::A64::Vector value) override {
        if (!guest_write(untag(vaddr), value.data(), 16)) fault(vaddr, true);
    }
    // These callbacks get the address as the guest wrote it when the translated
    // code does not clear tags itself (Top Byte Ignore off).
    bool MemoryWriteExclusive8(Dynarmic::A64::VAddr vaddr, uint8_t value, uint8_t expected) override {
        return cas(untag(vaddr), value, expected, 1);
    }
    bool MemoryWriteExclusive16(Dynarmic::A64::VAddr vaddr, uint16_t value, uint16_t expected) override {
        return cas(untag(vaddr), value, expected, 2);
    }
    bool MemoryWriteExclusive32(Dynarmic::A64::VAddr vaddr, uint32_t value, uint32_t expected) override {
        return cas(untag(vaddr), value, expected, 4);
    }
    bool MemoryWriteExclusive64(Dynarmic::A64::VAddr vaddr, uint64_t value, uint64_t expected) override {
        return cas(untag(vaddr), value, expected, 8);
    }
    bool MemoryWriteExclusive128(Dynarmic::A64::VAddr vaddr, Dynarmic::A64::Vector value,
                                 Dynarmic::A64::Vector expected) override {
        vaddr = untag(vaddr);
        uint64_t compare[2] = {expected[0], expected[1]};
        bool exchanged = false;
        if (faults::guarded([&] { exchanged = atomics::compare_exchange_pair(vaddr, compare, value[0], value[1]); })) return exchanged;
        fault(vaddr, true);
        return false;
    }

    // The LSE atomics whose host instruction in the translated code faulted
    // (a tagged address when tags are not cleared there, or a real fault).
    uint64_t MemoryAtomicCompareSwap8(Dynarmic::A64::VAddr vaddr, uint64_t expected, uint64_t desired) override {
        return compare_swap(vaddr, expected, desired, 1);
    }
    uint64_t MemoryAtomicCompareSwap16(Dynarmic::A64::VAddr vaddr, uint64_t expected, uint64_t desired) override {
        return compare_swap(vaddr, expected, desired, 2);
    }
    uint64_t MemoryAtomicCompareSwap32(Dynarmic::A64::VAddr vaddr, uint64_t expected, uint64_t desired) override {
        return compare_swap(vaddr, expected, desired, 4);
    }
    uint64_t MemoryAtomicCompareSwap64(Dynarmic::A64::VAddr vaddr, uint64_t expected, uint64_t desired) override {
        return compare_swap(vaddr, expected, desired, 8);
    }
    uint64_t MemoryAtomicFetchOp(Dynarmic::A64::VAddr vaddr, uint64_t operand, uint32_t op_and_size) override {
        uint64_t old = 0;
        if (!atomic_fetch_op(untag(vaddr), operand, static_cast<int>(op_and_size & 0xf), 1 << ((op_and_size >> 4) & 3), old)) {
            fault(vaddr, true);
            return 0;
        }
        return old;
    }

    void InterpreterFallback(Dynarmic::A64::VAddr pc, size_t num_instructions) override {
        for (size_t i = 0; i < num_instructions; ++i) {
            // Only the first one is part of the block's range (code_areas.h):
            // one behind it may have changed. It gets a block of its own.
            if (i && code_areas_in_use()) return;
            uint32_t instruction = 0;
            if (!guest_read(pc, &instruction, 4)) {
                raise(SIGSEGV_, SEGV_MAPERR_, pc, pc);
                return;
            }
            if (!interpret_instruction(thread_, pc, instruction)) {
                raise(SIGILL_, ILL_ILLOPC_, pc, pc);
                return;
            }
            if (exception.signal) return;  // the interpreter faulted
            pc = jit_->GetPC();
        }
    }

    // The supervisor call of an InJit function's trampoline: translated as a
    // direct call of `direct_host_call` with the function's entry.
    // AXRB_DIRECT_HOST_CALLS=0: every one through CallSVC, as with tracing or
    // call statistics.
    SupervisorCallTarget DirectSupervisorCall(Dynarmic::A64::VAddr pc, uint32_t swi) override {
        static const bool enabled = [] {
            const char* v = std::getenv("AXRB_DIRECT_HOST_CALLS");
            return !(v && v[0] == '0') && !trace_enabled("hle") && !g_call_stats;
        }();
        const uint64_t offset = pc - 8 - g_trampolines, id = offset / 16;
        if (!enabled || swi != kSvcHostCall || pc < g_trampolines + 8 || offset % 16 ||
            id >= g_function_count.load(std::memory_order_acquire) || g_functions[id].mode != HostCallMode::InJit)
            return {};
        return {&direct_host_call, this, &g_functions[id]};
    }
    static void direct_host_call(void* self, void* function) {
        GuestCpu& cpu = *static_cast<GuestCpu*>(self);
        const HostEntry& entry = *static_cast<const HostEntry*>(function);
        const uint32_t id = static_cast<uint32_t>(&entry - g_functions);
        HostCall call(cpu.thread_, cpu.registers_, id);
        const HostCallGate gate = entry.gate.load(std::memory_order_relaxed);
        if (cpu.thread_.force_run_loop || (gate && !gate(call))) return cpu.CallSVC(kSvcHostCall);
        ++cpu.thread_.host_calls;
        cpu.run_in_jit(call, entry, id);
    }
    void run_in_jit(HostCall& call, const HostEntry& entry, uint32_t id) {
        thread_.in_jit_call = true;
        try {
            entry.direct(call);
        } catch (const RetryInRunLoop&) {
            // Again from the trampoline's start, outside the JIT.
            thread_.in_jit_call = false;
            thread_.force_run_loop = true;
            jit_->SetPC(host_trampoline(id));
            jit_->HaltExecution(kHaltKick);
            return;
        }
        thread_.in_jit_call = false;
        // The function may have unblocked a signal that was pending before it
        // (sigprocmask, sigsuspend, siglongjmp). The sender's kick ended a run
        // that found it blocked, and none follows: without a halt here, guest
        // code goes on before the handler has run. As the kernel does at the
        // end of a system call, look once more. (Only the thread itself
        // changes its mask; whoever sends a signal from now on kicks.)
        if (const uint64_t pending = thread_.pending.load(std::memory_order_relaxed); pending & ~thread_.sigmask)
            jit_->HaltExecution(kHaltKick);
    }

    void CallSVC(uint32_t swi) override {
        if (swi == kSvcHostCall) {
            const uint32_t id = static_cast<uint32_t>(jit_->GetRegister(16));
            if (id < g_function_count.load(std::memory_order_acquire) &&
                g_functions[id].mode == HostCallMode::InJit) {
                static const bool trace = trace_enabled("hle");
                ++thread_.host_calls;
                if (g_call_stats) g_call_counts[id].fetch_add(1, std::memory_order_relaxed);
                HostCall call(thread_, registers_, id);
                // A call its gate refuses goes to the run loop as it is: the
                // function has not started, and the run loop traces it.
                const HostCallGate gate = g_functions[id].gate.load(std::memory_order_relaxed);
                if (!thread_.force_run_loop && (!gate || gate(call))) {
                    if (trace) trace_host_call(id);
                    run_in_jit(call, g_functions[id], id);
                    return;
                }
            }
        }
        thread_.force_run_loop = false;
        svc_imm = swi;
        jit_->HaltExecution(kHaltSvc);
    }

    void ExceptionRaised(Dynarmic::A64::VAddr pc, Dynarmic::A64::Exception kind) override {
        using E = Dynarmic::A64::Exception;
        switch (kind) {
            case E::Yield:
            case E::WaitForEvent:
                os::yield();
                return;
            case E::WaitForInterrupt:
                os::sleep_ms(0);
                return;
            case E::SendEvent:
            case E::SendEventLocal:
                return;
            case E::Breakpoint:
                if (hit_guest_hook(thread_, pc)) {
                    jit_->SetPC(pc);
                    return;
                }
                raise(SIGTRAP_, TRAP_BRKPT_, pc, pc);
                return;
            case E::NoExecuteFault:
                raise(SIGSEGV_, SEGV_ACCERR_, pc, pc);
                return;
            default: {
                // Dynarmic knows the encoding but not the semantics: the
                // interpreter may still (system register reads, for example).
                uint32_t instruction = 0;
                if (guest_read(pc, &instruction, 4) && interpret_instruction(thread_, pc, instruction)) return;
                raise(SIGILL_, ILL_ILLOPC_, pc, pc);
                return;
            }
        }
    }

    void DataCacheOperationRaised(Dynarmic::A64::DataCacheOperation op, Dynarmic::A64::VAddr value) override {
        if (op == Dynarmic::A64::DataCacheOperation::ZeroByVA) {
            static const uint8_t zeros[64] = {};
            if (!guest_write(untag(value) & ~63ull, zeros, 64)) fault(value, true);
        }
    }
    void InstructionCacheOperationRaised(Dynarmic::A64::InstructionCacheOperation op,
                                         Dynarmic::A64::VAddr value) override {
        if (op == Dynarmic::A64::InstructionCacheOperation::InvalidateByVAToPoU) {
            invalidate_code(value & ~63ull, 64);
            // CTR_EL0 above says that the cache goes by physical addresses:
            // code written through another view may be flushed there.
            if (address_space().has_executable_views())
                address_space().executable_views(untag(value) & ~63ull, 64, [](uint64_t at, uint64_t bytes) { invalidate_code(at, bytes); });
        } else {
            invalidate_code(address_space().arena_base(), address_space().arena_end() - address_space().arena_base());
            if (address_space().overlaps_guest(0, 0x100000000ull)) invalidate_code(0, 0x100000000ull);
        }
    }

    void BlockCompiled(Dynarmic::A64::VAddr pc, uint32_t fpcr, uint64_t nanoseconds) override {
        g_compiled.fetch_add(1, std::memory_order_relaxed);
        g_compile_ns.fetch_add(nanoseconds, std::memory_order_relaxed);
        warm_block_compiled(thread_, pc, fpcr, nanoseconds);
    }
    void BlockLoaded(Dynarmic::A64::VAddr, uint32_t, uint64_t nanoseconds) override { code_store_count_loaded(nanoseconds); }
    void PrecompiledBlockUsed(Dynarmic::A64::VAddr pc, uint32_t fpcr) override { warm_block_used(thread_, pc, fpcr); }
    void CodeCacheCleared() override {
        g_cache_clears.fetch_add(1, std::memory_order_relaxed);
        LOGW("cpu", "thread %d (%s): translation cache full, all translations discarded", thread_.tid, thread_.name.c_str());
    }

    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return ~0ull >> 2; }
    uint64_t GetCNTPCT() override { return cntpct(); }

    void raise(int signal, int code, uint64_t address, uint64_t pc) {
        do_not_keep();
        exception.signal = signal;
        exception.code = code;
        exception.address = address;
        exception.pc = pc;
        jit_->HaltExecution(kHaltException);
    }

private:
    template <class T>
    T read(uint64_t vaddr) {
        T value{};
        if (!guest_read(untag(vaddr), &value, sizeof(T))) fault(vaddr, false);
        return value;
    }
    template <class T>
    void write(uint64_t vaddr, T value) {
        if (!guest_write(untag(vaddr), &value, sizeof(T))) fault(vaddr, true);
    }
    bool cas(uint64_t address, uint64_t value, uint64_t expected, int bytes) {
        bool exchanged = false;
        if (faults::guarded([&] { exchanged = atomics::compare_exchange(address, expected, value, bytes) == expected; })) return exchanged;
        fault(address, true);
        return false;
    }
    uint64_t compare_swap(uint64_t vaddr, uint64_t expected, uint64_t desired, int bytes) {
        uint64_t old = 0;
        if (!atomic_compare_swap(untag(vaddr), expected, desired, bytes, old)) {
            fault(vaddr, true);
            return 0;
        }
        return old;
    }
    void fault(uint64_t address, bool write) {
        (void)write;
        if (exception.signal) return;
        // The precise instruction is not known here (precise aborts would cost
        // GetSetElimination); the block's pc is close enough for a report.
        raise(SIGSEGV_, address_space().check(address, 1, 0) ? SEGV_ACCERR_ : SEGV_MAPERR_, address, jit_->GetPC());
    }

    GuestThread& thread_;
    std::unique_ptr<Dynarmic::A64::BlockStore> block_store_;
    std::unique_ptr<CpuEngine> jit_;
    uint64_t tpidrro_ = 0;
    HostCall::Registers registers_{};  // jit_'s
    std::mutex invalidate_lock_;
    CodeRanges invalidations_;
    os::SharedLock visit_lock_;
    bool keep_ = true;
    size_t empty_ = 0;  // CodeCacheUsed of a new translator
};

namespace {
class CpuCompiler final : public AheadCompiler {
public:
    explicit CpuCompiler(GuestCpu& cpu) : cpu_(cpu) {}
    Result compile(uint64_t pc, uint32_t fpcr) override { return cpu_.precompile(pc, fpcr); }

private:
    GuestCpu& cpu_;
};
}  // namespace

bool visit_cpu(const std::function<bool(GuestThread&)>& wanted,
               const std::function<void(GuestThread&, AheadCompiler&)>& visit) {
    thread_local uintptr_t last = 0;  // each translator thread takes the threads in turn
    GuestCpu* chosen = nullptr;
    {
        std::lock_guard<std::mutex> held(g_cpus_lock);
        // In turn: the threads after the one visited last, then the others.
        const auto split = std::find_if(g_cpus.begin(), g_cpus.end(), [](GuestCpu* cpu) { return reinterpret_cast<uintptr_t>(cpu) > last; });
        for (int pass = 0; pass < 2 && !chosen; ++pass) {
            const auto end = pass == 0 ? g_cpus.end() : split;
            for (auto it = pass == 0 ? split : g_cpus.begin(); it != end; ++it) {
                GuestThread& thread = (*it)->thread();
                if (wanted(thread) && (*it)->try_lock_visit()) {
                    chosen = *it;
                    break;
                }
            }
        }
    }
    if (!chosen) return false;
    last = reinterpret_cast<uintptr_t>(chosen);
    CpuCompiler compiler(*chosen);
    visit(chosen->thread(), compiler);
    chosen->unlock_visit();
    return true;
}

void for_each_cpu_thread(const std::function<void(GuestThread&)>& visit) {
    std::lock_guard<std::mutex> held(g_cpus_lock);
    for (GuestCpu* cpu : g_cpus) visit(cpu->thread());
}

JitTotals jit_totals() {
    JitTotals totals{g_compiled.load(std::memory_order_relaxed), g_compile_ns.load(std::memory_order_relaxed),
                     g_precompiled.load(std::memory_order_relaxed), g_cache_clears.load(std::memory_order_relaxed)};
    // Read while the threads run: a statistic, possibly a block behind.
    std::lock_guard<std::mutex> held(g_cpus_lock);
    for (GuestCpu* cpu : g_cpus) totals.code_bytes += cpu->jit().CodeCacheUsed();
    totals.threads = g_cpus.size();
    return totals;
}

// ---------------------------------------------------------------------------

void GuestCpuDeleter::operator()(GuestCpu* cpu) const { delete cpu; }

#ifndef _WIN32
void install_translator_fault_handler() {
    struct Nobody final : Dynarmic::A64::UserCallbacks {
        uint8_t MemoryRead8(uint64_t) override { return 0; }
        uint16_t MemoryRead16(uint64_t) override { return 0; }
        uint32_t MemoryRead32(uint64_t) override { return 0; }
        uint64_t MemoryRead64(uint64_t) override { return 0; }
        Dynarmic::A64::Vector MemoryRead128(uint64_t) override { return {}; }
        void MemoryWrite8(uint64_t, uint8_t) override {}
        void MemoryWrite16(uint64_t, uint16_t) override {}
        void MemoryWrite32(uint64_t, uint32_t) override {}
        void MemoryWrite64(uint64_t, uint64_t) override {}
        void MemoryWrite128(uint64_t, Dynarmic::A64::Vector) override {}
        void InterpreterFallback(uint64_t, size_t) override {}
        void CallSVC(uint32_t) override {}
        void ExceptionRaised(uint64_t, Dynarmic::A64::Exception) override {}
        void AddTicks(uint64_t) override {}
        uint64_t GetTicksRemaining() override { return 0; }
        uint64_t GetCNTPCT() override { return 0; }
    } nobody;
    Dynarmic::A64::UserConfig config;
    config.callbacks = &nobody;
    config.fastmem_pointer = 0;
    config.code_cache_size = 16 << 20;
    const Dynarmic::A64::Jit jit(config);
}
#endif

bool reserve_cpu(GuestThread& thread, bool for_java) {
    // (One that takes over a translator has its processor.)
    if (!g_hle_cpu.load() || thread.processor_id >= 0) return true;
    thread.processor_id = allocate_processor(thread_limit() + (for_java ? kExtraProcessors / 2 : 0));
    return thread.processor_id >= 0;
}

void unreserve_cpu(GuestThread& thread) {
    release_processor(thread.processor_id);
    thread.processor_id = -1;
}

void attach_cpu(GuestThread& thread) {
    if (thread.processor_id < 0) thread.processor_id = allocate_processor(processor_count());
    if (thread.processor_id < 0) fatal("more than %zu guest threads", processor_count());
    // A thread is in the thread table before it attaches (clone registers the
    // child, then resumes it), and whoever signals it reads `cpu` with the
    // table locked (kick_thread). So the pointer changes under that lock only;
    // the translator is built and destroyed outside it. A signal sent before
    // this stays pending: the run loop looks before it first runs.
    std::unique_ptr<GuestCpu, GuestCpuDeleter> cpu(new GuestCpu(thread));
    {
        std::lock_guard<std::mutex> held(process().threads_lock);
        thread.cpu.swap(cpu);
    }
    t_current = &thread;
}

void detach_cpu(GuestThread& thread) {
    monitor().ClearProcessor(static_cast<size_t>(thread.processor_id));
    std::unique_ptr<GuestCpu, GuestCpuDeleter> cpu;
    {
        std::lock_guard<std::mutex> held(process().threads_lock);
        thread.cpu.swap(cpu);
    }
    cpu.reset();
    release_processor(thread.processor_id);
    if (t_current == &thread) t_current = nullptr;
}

GuestThread* new_guest_thread(uint64_t routine) {
    void* memory = nullptr;
    int processor = 0;
    if (max_kept_cpus()) {
        // The last one that started with the same function, or else the oldest.
        // (As any will do, those kept take no processor ids from new threads.)
        std::lock_guard<std::mutex> held(g_cpus_lock);
        KeptCpu* chosen = nullptr;
        for (KeptCpu& kept : g_kept)
            if (!kept.taken && (!chosen || kept.routine == routine)) chosen = &kept;
        if (chosen) {
            chosen->taken = true;
            memory = chosen->memory;
            processor = chosen->cpu->processor_id;
            TRACE("threads", "a new thread takes over a translator (%zu KiB of code, %s)",
                  chosen->cpu->code_size() >> 10, chosen->routine == routine ? "same function" : "another function");
        }
    }
    if (!memory) return new GuestThread();
    static std::once_flag logged;
    std::call_once(logged, [] { LOGI("cpu", "new threads take over the translators of ended ones (AXRB_DIRECT_KEEP_TRANSLATORS=0: off)"); });
    auto* thread = new (memory) GuestThread();
    thread->processor_id = processor;
    return thread;
}

void attach_guest_thread(GuestThread& thread) {
    GuestCpu* cpu = nullptr;
    if (max_kept_cpus()) {
        // In one step: no change of code passes it by.
        std::lock_guard<std::mutex> held(g_cpus_lock);
        const auto kept = std::find_if(g_kept.begin(), g_kept.end(), [&](const KeptCpu& k) { return k.memory == &thread; });
        if (kept != g_kept.end()) {
            cpu = kept->cpu;
            g_kept.erase(kept);
            cpu->recycle();
            g_cpus.insert(cpu);
        }
    }
    if (!cpu) return attach_cpu(thread);
    {
        std::lock_guard<std::mutex> held(process().threads_lock);  // as attach_cpu
        thread.cpu.reset(cpu);
    }
    t_current = &thread;
}

void end_guest_thread(GuestThread& thread, uint64_t routine) {
    const auto close_host_thread = [&] {
        if (thread.host_thread) os::thread_close(thread.host_thread);
        thread.host_thread = nullptr;
    };
    GuestCpu* const cpu = thread.cpu.get();
    const bool keep = cpu && max_kept_cpus() && !thread.call_depth && cpu->can_be_kept();
    TRACE("threads", "thread %d (%s) ended, translator %s (%zu KiB of code)", thread.tid, thread.name.c_str(),
          keep ? "kept" : "not kept", cpu ? cpu->code_size() >> 10 : 0);
    if (!keep) {
        if (cpu) detach_cpu(thread);
        close_host_thread();
        if (!cpu) {  // never ran
            std::lock_guard<std::mutex> held(g_cpus_lock);
            for (KeptCpu& kept : g_kept) {
                if (kept.memory != &thread) continue;
                thread.~GuestThread();
                kept.taken = false;
                return;
            }
            release_processor(thread.processor_id);  // reserve_cpu's
        }
        delete &thread;
        return;
    }
    monitor().ClearProcessor(static_cast<size_t>(thread.processor_id));
    {
        std::lock_guard<std::mutex> held(process().threads_lock);  // as detach_cpu
        thread.cpu.release();
    }
    if (t_current == &thread) t_current = nullptr;
    KeptCpu dropped;
    // The translator threads (visit_cpu) may still be compiling for this thread.
    cpu->lock_visit();
    {
        // In one step: no change of code passes it by.
        std::lock_guard<std::mutex> held(g_cpus_lock);
        g_cpus.erase(cpu);
        cpu->unlock_visit();
        close_host_thread();
        thread.~GuestThread();
        g_kept.push_back({cpu, &thread, routine});
        const auto free = [](const KeptCpu& kept) { return !kept.taken; };
        if (static_cast<size_t>(std::count_if(g_kept.begin(), g_kept.end(), free)) > max_kept_cpus()) {
            const auto oldest = std::find_if(g_kept.begin(), g_kept.end(), free);
            dropped = *oldest;
            g_kept.erase(oldest);
        }
    }
    if (dropped.cpu) {
        const int processor = dropped.cpu->processor_id;
        delete dropped.cpu;
        release_processor(processor);
        ::operator delete(dropped.memory);
    }
}

void load_context(GuestThread& thread, const CpuContext& c) {
    auto& jit = thread.cpu->jit();
    std::array<uint64_t, 31> regs;
    std::copy(std::begin(c.x), std::end(c.x), regs.begin());
    jit.SetRegisters(regs);
    jit.SetSP(c.sp);
    jit.SetPC(c.pc);
    jit.SetPstate(c.pstate);
    jit.SetFpcr(c.fpcr);
    jit.SetFpsr(c.fpsr);
    std::array<Dynarmic::A64::Vector, 32> vectors;
    for (int i = 0; i < 32; ++i) vectors[i] = c.v[i];
    jit.SetVectors(vectors);
}

void save_context(GuestThread& thread, CpuContext& c) {
    auto& jit = thread.cpu->jit();
    auto regs = jit.GetRegisters();
    std::copy(regs.begin(), regs.end(), std::begin(c.x));
    c.sp = jit.GetSP();
    c.pc = jit.GetPC();
    c.pstate = jit.GetPstate();
    c.fpcr = jit.GetFpcr();
    c.fpsr = jit.GetFpsr();
    auto vectors = jit.GetVectors();
    for (int i = 0; i < 32; ++i) c.v[i] = vectors[i];
}

uint64_t get_reg(GuestThread& t, int i) { return t.cpu->jit().GetRegister(static_cast<size_t>(i)); }
void set_reg(GuestThread& t, int i, uint64_t v) { t.cpu->jit().SetRegister(static_cast<size_t>(i), v); }
uint64_t get_pc(GuestThread& t) { return t.cpu->jit().GetPC(); }
uint64_t guest_pc_for_host_code(GuestThread& t, uint64_t host_ip) {
    return t.cpu ? t.cpu->jit().GuestPCForHostCode(reinterpret_cast<const void*>(host_ip)) : ~uint64_t{0};
}
bool host_code_block(GuestThread& t, uint64_t host_ip, uint64_t& guest_pc, uint64_t& start, uint32_t& bytes) {
    return t.cpu && t.cpu->jit().HostCodeBlock(reinterpret_cast<const void*>(host_ip), guest_pc, start, bytes);
}
uint64_t guest_pc_for_host_code_resumed(GuestThread& t, uint64_t host_ip, bool* optimized, uint64_t* region_start,
                                        uint32_t* region_bytes) {
    return t.cpu ? t.cpu->jit().GuestPCForHostCodeResumed(reinterpret_cast<const void*>(host_ip), optimized, region_start,
                                                           region_bytes) : ~uint64_t{0};
}
void set_pc(GuestThread& t, uint64_t pc) { t.cpu->jit().SetPC(pc); }
uint64_t get_sp(GuestThread& t) { return t.cpu->jit().GetSP(); }
void set_sp(GuestThread& t, uint64_t sp) { t.cpu->jit().SetSP(sp); }
Vec128 get_vec(GuestThread& t, int i) { return t.cpu->jit().GetVector(static_cast<size_t>(i)); }
void set_vec(GuestThread& t, int i, Vec128 v) { t.cpu->jit().SetVector(static_cast<size_t>(i), v); }

uint64_t HostCall::stack(int slot) const {
    uint64_t value = 0;
    guest_read(sp() + 8ull * static_cast<uint64_t>(slot), &value, 8);
    return value;
}

// ---------------------------------------------------------------------------
// Trampolines: 16 bytes each in one read-only, executable guest page run.
//   movz x16, #lo ; movk x16, #hi, lsl #16 ; svc #1 ; ret

static void ensure_trampolines() {
    if (g_trampolines) return;
    uint64_t bytes = 16ull * kMaxHostFunctions + kPageSize;
    int64_t at = address_space().mmap(0, bytes, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_, nullptr, 0,
                                      "[axrb-host-calls]");
    if (at < 0) fatal("cannot map host trampolines");
    address_space().populate(static_cast<uint64_t>(at), bytes);
    uint32_t* words = reinterpret_cast<uint32_t*>(at);
    for (uint32_t id = 0; id < kMaxHostFunctions; ++id) {
        words[id * 4 + 0] = 0xd2800010u | ((id & 0xffff) << 5);          // movz x16, #lo
        words[id * 4 + 1] = 0xf2a00010u | (((id >> 16) & 0xffff) << 5);  // movk x16, #hi, lsl #16
        words[id * 4 + 2] = 0xd4000001u | (kSvcHostCall << 5);           // svc #1
        words[id * 4 + 3] = 0xd65f03c0u;                                 // ret
    }
    uint64_t trap = static_cast<uint64_t>(at) + 16ull * kMaxHostFunctions;
    reinterpret_cast<uint32_t*>(trap)[0] = 0xd4000001u | (kSvcReturnTrap << 5);  // svc #2
    reinterpret_cast<uint32_t*>(trap)[1] = 0xd4200000u;                          // brk #0 (never reached)
    address_space().mprotect(static_cast<uint64_t>(at), bytes, PROT_READ_ | PROT_EXEC_);
    g_return_trap = trap;
    g_trampolines = static_cast<uint64_t>(at);
}

static uint32_t append_function_locked(const std::string& name, HostFunction fn, HostCallMode mode) {
    ensure_trampolines();
    const uint32_t id = g_function_count.load(std::memory_order_relaxed);
    if (id >= kMaxHostFunctions) fatal("host function table full");
    g_function_names.push_back(name);
    HostEntry& entry = g_functions[id];
    entry.fn = std::move(fn);
    void (*const* plain)(HostCall&) = entry.fn.target<void (*)(HostCall&)>();
    entry.direct = plain ? *plain : [](HostCall& call) { g_functions[call.id()].fn(call); };
    entry.mode = mode;
    g_function_count.store(id + 1, std::memory_order_release);
    return id;
}

uint32_t register_host_function(const std::string& name, HostFunction fn, HostCallMode mode) {
    std::unique_lock<std::shared_mutex> held(g_functions_lock);
    return append_function_locked(name, std::move(fn), mode);
}

void register_named_function(const std::string& name, HostFunction fn) {
    std::unique_lock<std::shared_mutex> held(g_functions_lock);
    auto it = g_named.find(name);
    if (it != g_named.end()) {
        g_functions[it->second].fn = std::move(fn);
        return;
    }
    g_named[name] = append_function_locked(name, std::move(fn), HostCallMode::RunLoop);
}

uint64_t host_trampoline(uint32_t id) { return g_trampolines + 16ull * id; }

void set_host_call_gate(uint64_t trampoline, HostCallGate gate) {
    std::unique_lock<std::shared_mutex> held(g_functions_lock);
    const uint64_t id = (trampoline - g_trampolines) / 16;
    if (!g_trampolines || trampoline < g_trampolines || (trampoline & 15) ||
        id >= g_function_count.load(std::memory_order_relaxed))
        fatal("set_host_call_gate: %llx is not a host function", static_cast<unsigned long long>(trampoline));
    g_functions[id].gate.store(gate, std::memory_order_release);
}

std::string host_call_stats(size_t top, uint64_t divisor) {
    if (!g_call_stats || !divisor) return {};
    std::vector<std::pair<uint64_t, uint32_t>> counts;
    const uint32_t n = g_function_count.load(std::memory_order_acquire);
    for (uint32_t id = 0; id < n; ++id)
        if (uint64_t c = g_call_counts[id].exchange(0, std::memory_order_relaxed)) counts.emplace_back(c, id);
    std::sort(counts.begin(), counts.end(), std::greater<>());
    std::string out;
    char item[160];
    for (size_t i = 0; i < counts.size() && i < top; ++i) {
        std::snprintf(item, sizeof item, "%s%s %.0f", i ? ", " : "", g_function_names[counts[i].second].c_str(),
                      static_cast<double>(counts[i].first) / static_cast<double>(divisor));
        out += item;
    }
    return out;
}
uint64_t host_trampoline(const std::string& name, HostFunction fn, HostCallMode mode) {
    return host_trampoline(register_host_function(name, std::move(fn), mode));
}
const std::string& host_function_name(uint32_t id) {
    std::shared_lock<std::shared_mutex> held(g_functions_lock);
    static const std::string unknown = "?";
    return id < g_function_names.size() ? g_function_names[id] : unknown;
}
uint64_t return_trap_address() {
    std::unique_lock<std::shared_mutex> held(g_functions_lock);
    ensure_trampolines();
    return g_return_trap;
}

void set_address_describer(std::function<std::string(uint64_t)> describer) { g_describer = std::move(describer); }

std::string describe_address(uint64_t address) {
    if (g_describer) return g_describer(address);
    std::string result;
    char text[64];
    std::snprintf(text, sizeof text, "%llx", (unsigned long long)address);
    result = text;
    std::string name;
    uint64_t base = 0;
    address_space().for_each([&](const Vma& vma) {
        if (address >= vma.start && address < vma.end) name = vma.name;
    });
    if (!name.empty()) {
        address_space().for_each([&](const Vma& vma) {
            if (vma.name == name && (!base || vma.start < base)) base = vma.start;
        });
        size_t slash = name.rfind('/');
        std::snprintf(text, sizeof text, "+%llx", (unsigned long long)(address - base));
        result = name.substr(slash == std::string::npos ? 0 : slash + 1) + text;
    }
    return result;
}

void dump_thread_state(GuestThread& thread, const char* why) {
    CpuContext c;
    save_context(thread, c);
    LOGE("cpu", "thread %d (%s): %s", thread.tid, thread.name.c_str(), why);
    LOGE("cpu", "  pc %s  lr %s  sp %llx", describe_address(c.pc).c_str(), describe_address(c.x[30]).c_str(),
         (unsigned long long)c.sp);
    for (int r = 0; r < 31; r += 4) {
        char line[256];
        int n = std::snprintf(line, sizeof line, "  x%-2d", r);
        for (int k = r; k < r + 4 && k < 31; ++k) n += std::snprintf(line + n, sizeof line - n, " %016llx", (unsigned long long)c.x[k]);
        LOGE("cpu", "%s", line);
    }
    // Frame records: [fp] = caller fp, [fp+8] = return address.
    uint64_t fp = c.x[29];
    for (int depth = 0; depth < 32 && fp; ++depth) {
        uint64_t record[2];
        if (!guest_read(fp, record, 16) || (fp & 7)) break;
        if (!record[1]) break;
        LOGE("cpu", "  #%02d %s", depth, describe_address(record[1]).c_str());
        if (record[0] <= fp) break;
        fp = record[0];
    }
}

void cpu_raise(GuestThread& thread, int signal, int code, uint64_t address, uint64_t pc) {
    thread.cpu->raise(signal, code, address, pc);
}

void kick_thread(GuestThread& thread) {
    if (thread.cpu) thread.cpu->jit().HaltExecution(kHaltKick);
    if (thread.event) os::event_set(thread.event);
}

void invalidate_code(uint64_t addr, uint64_t len) {
    if (g_hle_cpu.load(std::memory_order_relaxed)) code_store_code_changed();
    g_syscall_counts[503].fetch_add(1, std::memory_order_relaxed);
    g_syscall_counts[504].fetch_add((len + 4095) >> 12, std::memory_order_relaxed);
    std::lock_guard<std::mutex> held(g_cpus_lock);
    for (GuestCpu* cpu : g_cpus) cpu->queue_invalidation(addr, len);
    for (const KeptCpu& kept : g_kept) kept.cpu->queue_invalidation(addr, len);
}

// ---------------------------------------------------------------------------
// The run loop.

static uint32_t named_function_id(GuestThread& thread) {
    uint64_t address = untag(get_reg(thread, 17));
    {
        std::shared_lock<std::shared_mutex> held(g_functions_lock);
        auto it = g_named_by_address.find(address);
        if (it != g_named_by_address.end()) return it->second;
    }
    std::string name;
    if (!guest_string(address, name, 256)) return ~0u;
    std::unique_lock<std::shared_mutex> held(g_functions_lock);
    auto it = g_named.find(name);
    if (it == g_named.end()) {
        LOGE("cpu", "guest called unknown host function '%s' from %s", name.c_str(),
             describe_address(get_reg(thread, 30)).c_str());
        return ~0u;
    }
    g_named_by_address[address] = it->second;
    return it->second;
}

static void handle_host_call(GuestThread& thread, uint32_t id) {
    static const bool trace = trace_enabled("hle");
    if (trace) trace_host_call(id);
    HostFunction* fn = nullptr;
    if (id < g_function_count.load(std::memory_order_acquire)) fn = &g_functions[id].fn;
    if (!fn) {
        LOGE("cpu", "call to unregistered host function %u from %s", id, describe_address(get_reg(thread, 30)).c_str());
        set_reg(thread, 0, 0);
        return;
    }
    HostCall call(thread, thread.cpu->registers(), id);
    try {
        (*fn)(call);
    } catch (const RetryInRunLoop&) {
        // No register was written: the supervisor call again.
        set_pc(thread, get_pc(thread) - 4);
    }
}

#ifdef AXRB_ARM_SERVICE_EMBEDDED
void arm_service_trap(GuestThread&,uint32_t,uint64_t);
bool arm_service_named(GuestThread& thread,const std::string& name) {
    uint32_t id;
    {std::shared_lock<std::shared_mutex> held(g_functions_lock);auto it=g_named.find(name);if(it==g_named.end())return false;id=it->second;}
    handle_host_call(thread,id);return true;
}
#endif
void run_guest(GuestThread& thread, bool nested) {
    GuestCpu& cpu = *thread.cpu;
    auto& jit = cpu.jit();
    for (;;) {
        if (thread.pending.load(std::memory_order_relaxed) && deliver_signals(thread)) cpu.do_not_keep();
        HaltReason reason = jit.Run();
        if (Dynarmic::Has(reason, kHaltInvalidate)) cpu.apply_invalidations();
        if (Dynarmic::Has(reason, kHaltException)) {
            auto ex = cpu.exception;
            cpu.exception = {};
            jit.SetPC(ex.pc);
            raise_fault(thread, ex.signal, ex.code, ex.address);
            continue;
        }
        if (Dynarmic::Has(reason, kHaltSvc)) {
            uint32_t imm = cpu.svc_imm;
#ifdef AXRB_ARM_SERVICE_EMBEDDED
            arm_service_trap(thread,imm,jit.GetPC()-4);
#endif
            if (imm == kSvcSyscall) {
                uint64_t nr = jit.GetRegister(8);
                if (nr == 113 || nr == 169 || nr == 98) {
                    // The calls engines make thousands of times a second
                    // (clocks, futex wakes) skip the general dispatch.
                    uint64_t x[9];
                    for (size_t i = 0; i < 6; ++i) x[i] = jit.GetRegister(i);
                    x[8] = nr;
                    if (fast_syscall(x)) {
                        jit.SetRegister(0, x[0]);
                        continue;
                    }
                }
                int64_t result = do_syscall(thread, nr, jit.GetRegister(0), jit.GetRegister(1), jit.GetRegister(2),
                                            jit.GetRegister(3), jit.GetRegister(4), jit.GetRegister(5));
                if (result == -EINTR_ && g_hle_cpu.load(std::memory_order_relaxed) &&
                    restarts_after_signal(thread, nr, jit.GetRegister(0), jit.GetRegister(1), jit.GetRegister(3))) {
                    jit.SetPC(jit.GetPC() - 4);
                    continue;
                }
                // rt_sigreturn replaced the whole state; everything else returns in x0.
                if (nr != 139) jit.SetRegister(0, static_cast<uint64_t>(result));
            } else if (imm == kSvcHostCall) {
                handle_host_call(thread, static_cast<uint32_t>(jit.GetRegister(16)));
            } else if (imm == kSvcNamedCall) {
                uint32_t id = named_function_id(thread);
                if (id == ~0u) jit.SetRegister(0, 0);
                else handle_host_call(thread, id);
            } else if (imm == kSvcReturnTrap) {
                if (nested) return;
                LOGE("cpu", "thread %d returned to the host-call trap with no call in progress", thread.tid);
                throw ThreadExit{0};
            } else {
                LOGW("cpu", "svc #%u at %s", imm, describe_address(jit.GetPC() - 4).c_str());
                jit.SetRegister(0, static_cast<uint64_t>(-ENOSYS_));
            }
        }
    }
}

uint64_t call_guest_args(GuestThread& thread, uint64_t function, const GuestArgs& args, Vec128* fp_result) {
    if (!thread.cpu) fatal("call_guest on a thread without a cpu");
    CpuContext saved;
    save_context(thread, saved);
    auto& jit = thread.cpu->jit();
    for (size_t i = 0; i < args.ints.size() && i < 8; ++i) jit.SetRegister(i, args.ints[i]);
    for (size_t i = 0; i < args.fps.size() && i < 8; ++i) jit.SetVector(i, args.fps[i]);
    // Below the caller's frame, with room for stack arguments, 16-aligned.
    uint64_t sp = (saved.sp - 512 - 8 * args.stack.size()) & ~15ull;
    if (!args.stack.empty()) guest_write(sp, args.stack.data(), args.stack.size() * 8);
    jit.SetSP(sp);
    jit.SetRegister(30, return_trap_address());
    jit.SetPC(function);
    ++thread.call_depth;
    struct Restore {
        GuestThread& thread;
        CpuContext& saved;
        bool active = true;
        ~Restore() {
            --thread.call_depth;
            if (active && thread.cpu) load_context(thread, saved);
        }
    } restore{thread, saved};
    run_guest(thread, true);
    uint64_t result = jit.GetRegister(0);
    if (fp_result) *fp_result = jit.GetVector(0);
    return result;
}

bool deliver_signals_now(GuestThread& thread) {
    if (!thread.cpu || !(thread.pending.load() & ~thread.sigmask)) return false;
    CpuContext saved;
    save_context(thread, saved);
    // The handler's frame returns to the trap, ending the nested run.
    thread.cpu->jit().SetPC(return_trap_address());
    if (!deliver_signals(thread)) {
        load_context(thread, saved);
        return false;
    }
    thread.cpu->do_not_keep();
    ++thread.call_depth;
    run_guest(thread, true);
    --thread.call_depth;
    load_context(thread, saved);
    return true;
}

uint64_t call_guest(GuestThread& thread, uint64_t function, std::initializer_list<uint64_t> args) {
    GuestArgs a;
    a.ints.assign(args.begin(), args.end());
    if (a.ints.size() > 8) {
        a.stack.assign(a.ints.begin() + 8, a.ints.end());
        a.ints.resize(8);
    }
    return call_guest_args(thread, function, a, nullptr);
}

}  // namespace axrb
