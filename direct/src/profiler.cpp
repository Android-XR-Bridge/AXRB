// AXRB_DIRECT_PROFILE=<file>: a sampling profiler over every thread of the
// process. AXRB_DIRECT_PROFILE_HZ times a second (default 250, at most 1000),
// threads that consumed CPU since the previous sample are suspended briefly
// and their instruction pointer attributed to a module and symbol (translated
// guest code shows as [jit]). A sample weighs the CPU time its thread used
// since that thread's previous sample, so the figures are milliseconds of CPU
// whatever the sampling rate; a higher rate resolves more addresses and slows
// the game more. A guest thread found blocked in a system call ran only
// briefly in between: its time goes to "[burst before <call>]" (it is not
// suspended for that).
// AXRB_DIRECT_PROFILE_JIT=1 also writes <report>.jit, every sample in
// translated code with its region (a Dynarmic block, a Digitalis region), and
// <report>.code, those regions' host code, for an instruction-level look with
// a disassembler (tools/hle/jit_analyze.py).
// The report is
// written after AXRB_DIRECT_PROFILE_SECONDS (default 60) seconds of sampling,
// starting AXRB_DIRECT_PROFILE_START seconds (default 0) after launch. Host
// samples are also attributed to call stacks. AXRB_DIRECT_PROFILE_TIMELINE
// (thread name prefixes, comma separated) writes every sample of those threads
// in order, running or waiting, to <report>.timeline for finding stalls.
//
// While a thread is suspended it may hold any lock, the heap's and the guest
// address space's included. So between SuspendThread and ResumeThread the
// profiler takes no lock, allocates nothing and touches no memory that could
// fault (a fault would run the address space's handler): it reads the
// thread's registers, copies its stack, looks into containers without
// changing them and reads translated code through ReadProcessMemory.

#include "profiler.h"

#include "cpu.h"
#include "kernel.h"
#include "log.h"
#include "memory.h"
#include "profiler_support.h"
#include "vfs.h"

#include <windows.h>
#include <dbghelp.h>
#include <intrin.h>
#include <psapi.h>
#include <timeapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace axrb {
namespace {

using profiler::BlockIndex;
using profiler::TranslatedBlock;
using profiler::percent;
using profiler::to_ms;

constexpr uint64_t kNone = ~uint64_t{0};

// What a thread label's samples add up to, in microseconds of CPU.
struct Totals {
    uint64_t total = 0;
    std::map<std::string, uint64_t> buckets;             // module, [jit], [burst before ...]
    std::unordered_map<uint64_t, uint64_t> addresses;    // host ip in a module (not bursts)
    std::unordered_map<uint64_t, uint64_t> guest_pcs;    // guest block
};

struct ThreadState {
    HANDLE handle = nullptr;
    ULONG64 cycles = 0;
    std::string label;
    Totals* totals = nullptr;
};

// Thread cycle counts are processor timestamp cycles.
double cycles_per_microsecond() {
    LARGE_INTEGER frequency, a, b;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&a);
    const uint64_t first = __rdtsc();
    Sleep(50);
    QueryPerformanceCounter(&b);
    const uint64_t second = __rdtsc();
    return static_cast<double>(second - first) * frequency.QuadPart / (static_cast<double>(b.QuadPart - a.QuadPart) * 1e6);
}

std::string module_of(uint64_t address, uint64_t* base) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &module))
        return {};
    *base = reinterpret_cast<uint64_t>(module);
    // A full buffer means a truncated path, which would lose the file name.
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = 0;
    for (;;) {
        length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (length < path.size() || path.size() >= 32768) break;
        path.resize(path.size() * 2);
    }
    path.resize(length);
    return narrow(path.substr(path.find_last_of(L"\\/") + 1));
}

std::string symbol_of(uint64_t address) {
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512]{};
    auto* info = reinterpret_cast<SYMBOL_INFO*>(buffer);
    info->SizeOfStruct = sizeof(SYMBOL_INFO);
    info->MaxNameLen = 511;
    DWORD64 displacement = 0;
    if (SymFromAddr(GetCurrentProcess(), address, &displacement, info)) return info->Name;
    return {};
}

// module!function of a host address.
std::string function_of(uint64_t ip) {
    uint64_t base = 0;
    const std::string module = module_of(ip, &base);
    const std::string symbol = symbol_of(ip);
    return module + "!" + (symbol.empty() ? "?" : symbol);
}

// The guest thread running on a host thread, or null. With process().threads_lock held.
GuestThread* guest_on(DWORD tid) {
    for (const auto& [guest_tid, thread] : process().threads)
        if (thread && thread->host_tid == tid) return thread;
    return nullptr;
}

std::string label_for(DWORD tid) {
    std::lock_guard<std::mutex> held(process().threads_lock);
    if (const GuestThread* thread = guest_on(tid)) return thread->name + "#" + std::to_string(thread->tid);
    return "host#" + std::to_string(tid);
}

// Hash of the start of translated code (0 if it cannot be read). Reading
// through the kernel cannot fault: a cached block's memory is gone if its
// translator was destroyed and another took its address.
uint64_t hash_of_code(uint64_t start, uint64_t end) {
    uint8_t bytes[512];
    const SIZE_T size = static_cast<SIZE_T>(std::min<uint64_t>(end - start, sizeof bytes));
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(start), bytes, size, &got) || got != size) return 0;
    return profiler::code_hash(bytes, size);
}

// The top of a suspended thread's stack. Unwinding runs on this copy after
// the thread resumes: the function table lookup may need a loader lock the
// suspended thread holds. Nothing here allocates, as the suspended thread may
// hold the heap lock too.
struct StackCopy {
    static constexpr uint64_t kBytes = 32 << 10;
    static constexpr uint64_t kSlack = 4096;  // zero past the copied top
    uint64_t at = 0;      // the thread's stack pointer
    uint64_t copied = 0;
    std::vector<uint8_t> bytes = std::vector<uint8_t>(kBytes + kSlack);
};
bool copy_stack(const CONTEXT& context, StackCopy& copy) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void*>(context.Rsp), &info, sizeof info) || info.State != MEM_COMMIT) return false;
    if (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const uint64_t end = std::min<uint64_t>(reinterpret_cast<uint64_t>(info.BaseAddress) + info.RegionSize,
                                            context.Rsp + StackCopy::kBytes);
    copy.at = context.Rsp;
    copy.copied = end - context.Rsp;
    std::memcpy(copy.bytes.data(), reinterpret_cast<const void*>(context.Rsp), copy.copied);
    std::memset(copy.bytes.data() + copy.copied, 0, StackCopy::kSlack);
    return true;
}

// Host call stack through modules with unwind data. Stops at generated code,
// which has none, and at the end of the copied stack.
using HostStack = std::array<uint64_t, 6>;
HostStack unwind_host(CONTEXT context, const StackCopy& copy, const profiler::ModuleRanges& modules) {
    const uint64_t copied = copy.copied;
    const uint64_t base = reinterpret_cast<uint64_t>(copy.bytes.data());
    // Registers that point into the stack (frame pointers) point into the copy.
    auto rebase = [&] {
        for (DWORD64* r = &context.Rax; r <= &context.R15; ++r)
            if (*r >= copy.at && *r < copy.at + copied) *r = *r - copy.at + base;
    };
    HostStack stack{};
    for (size_t depth = 0; depth < stack.size() && modules.contains(context.Rip); ++depth) {
        stack[depth] = context.Rip;
        rebase();
        if (context.Rsp < base || context.Rsp + 512 > base + copied) break;
        DWORD64 image = 0;
        if (auto* entry = RtlLookupFunctionEntry(context.Rip, &image, nullptr)) {
            void* handler = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, entry, &context, &handler, &frame, nullptr);
        } else {
            // A leaf function: the return address is on top of the stack.
            context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
            context.Rsp += 8;
        }
    }
    return stack;
}

// Where guest addresses are in their libraries. A location is written as in
// the runtime's log and as symbolizers and disassemblers take it: library +
// virtual address (the address minus the library's load address), which is
// not the file offset when a segment's two differ.
struct GuestCode {
    struct Mapping {
        uint64_t start, end, offset, load_address;
        std::string name;
        bool elf;  // load_address is from the library's program headers
    };
    std::vector<Mapping> mappings;  // executable ones

    void read() {
        std::vector<Vma> named;
        address_space().for_each([&](const Vma& vma) {
            if (!vma.name.empty()) named.push_back(vma);
        });
        std::map<std::string, std::pair<const Vma*, std::vector<profiler::ElfLoad>>> libraries;  // by full name
        for (const auto& vma : named) {
            auto& first = libraries[vma.name].first;
            if (!first || vma.start < first->start) first = &vma;
        }
        for (auto& [name, library] : libraries) {
            // The ELF header and the program headers are at the start of the file.
            std::vector<uint8_t> head(4096);
            if (library.first->offset == 0 && library.first->end - library.first->start >= head.size() &&
                guest_read(library.first->start, head.data(), head.size()))
                library.second = profiler::elf_loads(head.data(), head.size());
        }
        for (const auto& vma : named) {
            if (!(vma.prot & 4)) continue;  // PROT_EXEC
            const auto& library = libraries[vma.name];
            uint64_t delta = 0;
            const bool elf = profiler::elf_vaddr_delta(library.second, vma.offset, vma.end - vma.start, &delta);
            mappings.push_back({vma.start, vma.end, vma.offset, elf ? vma.start - (vma.offset + delta) : library.first->start,
                                vma.name.substr(vma.name.find_last_of('/') + 1), elf});
        }
    }
    const Mapping* find(uint64_t pc) const {
        for (const auto& mapping : mappings)
            if (pc >= mapping.start && pc < mapping.end) return &mapping;
        return nullptr;
    }
    std::string where(uint64_t pc) const {
        char text[64];
        if (const Mapping* mapping = find(pc)) {
            std::snprintf(text, sizeof text, "+0x%llx", static_cast<unsigned long long>(pc - mapping->load_address));
            return mapping->name + text;
        }
        std::snprintf(text, sizeof text, "0x%llx", static_cast<unsigned long long>(pc));
        return text;
    }
};

template <typename Map>
std::vector<std::pair<typename Map::key_type, uint64_t>> by_weight(const Map& map) {
    std::vector<std::pair<typename Map::key_type, uint64_t>> v(map.begin(), map.end());
    std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return v;
}

void run(std::string path, double start, double seconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int64_t>(start * 1000)));
    const int hz = profiler::sampling_hz(std::getenv("AXRB_DIRECT_PROFILE_HZ"));
    const double per_microsecond = cycles_per_microsecond();
    LARGE_INTEGER counter_frequency;
    QueryPerformanceFrequency(&counter_frequency);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    timeBeginPeriod(1);
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    std::unordered_map<DWORD, ThreadState> threads;
    std::map<std::string, Totals> by_label;  // nodes stay where they are: ThreadState points at them
    uint64_t total = 0;                      // microseconds of CPU
    std::map<std::string, uint64_t> bursts;
    std::unordered_map<const char*, std::string> burst_names;
    uint64_t syscalls_before[512];
    for (int i = 0; i < 512; ++i) syscalls_before[i] = g_syscall_counts[i].load();
    g_syscall_stacks_enabled = true;
    const auto begin = std::chrono::steady_clock::now();
    // AXRB_DIRECT_PROFILE_TIMELINE=RenderThread,GameThread: every sample of
    // threads with these name prefixes, in order, for finding stalls.
    std::vector<std::string> timeline_names;
    if (const char* names = std::getenv("AXRB_DIRECT_PROFILE_TIMELINE")) {
        for (std::string rest = names; !rest.empty();) {
            const size_t comma = rest.find(',');
            if (comma) timeline_names.push_back(rest.substr(0, comma));
            rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
        }
    }
    struct Moment {
        uint32_t ms;
        std::string label;
        HostStack stack;
        uint64_t guest_pc;
        const char* why;  // what a thread that did not run waits in; what one that ran was then found blocked in
        bool ran;
    };
    std::vector<Moment> timeline;
    StackCopy copy;
    auto on_timeline = [&](const std::string& label) {
        for (const auto& name : timeline_names) if (label.rfind(name, 0) == 0) return true;
        return false;
    };
    auto now_ms = [&] {
        return static_cast<uint32_t>(start * 1000 +
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
    };
    auto refreshed = begin - std::chrono::seconds(10);
    std::unordered_map<uint64_t, std::string> module_cache;  // page -> module
    profiler::ModuleRanges modules;                           // host images
    std::map<HostStack, uint64_t> host_stacks;
    // Translated blocks found so far, per translator. The key has the threads'
    // ids too: a destroyed translator's address can be the next one's.
    using IndexKey = std::tuple<const GuestCpu*, DWORD, int>;
    std::map<IndexKey, BlockIndex> indexes;
    // Host addresses outside modules that no translator had a block for (its
    // dispatcher, other generated code); forgotten at every refresh.
    std::unordered_set<uint64_t> no_block;
    no_block.reserve(1 << 16);
    const bool record_jit = std::getenv("AXRB_DIRECT_PROFILE_JIT") != nullptr;
    struct JitSample { std::string label; uint64_t ip, region, guest_pc, weight; int tier; };
    std::vector<JitSample> jit_samples;
    std::map<uint64_t, uint32_t> jit_regions;  // host start -> bytes
    // Wall time of the main guest thread: what it waits for when it does not run.
    DWORD main_tid = 0;
    uint64_t main_running = 0;                                                       // microseconds, as the two below
    std::map<std::pair<std::string, std::vector<uint64_t>>, uint64_t> main_blocked;  // (why, guest stack)
    std::unordered_map<uint64_t, uint64_t> main_host_waits;                          // host ip
    // What the profiler itself cost the threads it sampled.
    // Searching a translator for a block is what takes long (Dynarmic looks at
    // every block it has), so those suspensions are counted on their own.
    uint64_t ticks = 0, suspensions = 0, suspended_counts = 0, longest_suspension = 0, block_searches = 0, block_hits = 0;
    uint64_t search_counts = 0;
    auto suspended_for = [&](const LARGE_INTEGER& from, bool searched) {
        LARGE_INTEGER to;
        QueryPerformanceCounter(&to);
        const uint64_t counts = static_cast<uint64_t>(to.QuadPart - from.QuadPart);
        ++suspensions;
        suspended_counts += counts;
        if (searched) search_counts += counts;
        longest_suspension = std::max(longest_suspension, counts);
    };
    uint32_t random = 0x9e3779b9u ^ self;
    auto next_tick = begin;
    auto previous_tick = begin;
    while (std::chrono::steady_clock::now() - begin < std::chrono::duration<double>(seconds)) {
        const auto now = std::chrono::steady_clock::now();
        // The wall time this tick stands for.
        const uint64_t tick_us = ticks ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now - previous_tick).count())
                                       : 1000000ull / hz;
        previous_tick = now;
        ++ticks;
        if (now - refreshed > std::chrono::seconds(1)) {
            refreshed = now;
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 entry{sizeof entry};
            std::unordered_map<DWORD, bool> alive;
            for (BOOL ok = snap != INVALID_HANDLE_VALUE && Thread32First(snap, &entry); ok; ok = Thread32Next(snap, &entry)) {
                if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self) continue;
                alive[entry.th32ThreadID] = true;
                auto& state = threads[entry.th32ThreadID];
                if (!state.handle) {
                    state.handle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                              entry.th32ThreadID);
                    if (state.handle) QueryThreadCycleTime(state.handle, &state.cycles);
                }
                state.label = label_for(entry.th32ThreadID);
                state.totals = &by_label[state.label];
            }
            if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
            HMODULE loaded[1024];
            DWORD needed = 0;
            if (EnumProcessModules(GetCurrentProcess(), loaded, sizeof loaded, &needed)) {
                std::vector<std::pair<uint64_t, uint64_t>> ranges;
                for (DWORD i = 0; i < std::min<DWORD>(needed / sizeof(HMODULE), 1024); ++i) {
                    MODULEINFO info{};
                    if (GetModuleInformation(GetCurrentProcess(), loaded[i], &info, sizeof info))
                        ranges.emplace_back(reinterpret_cast<uint64_t>(info.lpBaseOfDll),
                                            reinterpret_cast<uint64_t>(info.lpBaseOfDll) + info.SizeOfImage);
                }
                modules.assign(std::move(ranges));
            }
            std::vector<IndexKey> live;
            {
                std::lock_guard<std::mutex> held(process().threads_lock);
                // The busiest guest thread so far (the engine's main loop).
                uint64_t most = 0;
                for (const auto& [guest_tid, thread] : process().threads) {
                    if (!thread) continue;
                    if (thread->cpu) live.emplace_back(thread->cpu.get(), thread->host_tid, thread->tid);
                    auto n = by_label.find(thread->name + "#" + std::to_string(thread->tid));
                    if (n != by_label.end() && n->second.total > most) {
                        most = n->second.total;
                        main_tid = thread->host_tid;
                    }
                }
            }
            // A translator that is gone: its blocks' addresses mean nothing now.
            for (auto it = indexes.begin(); it != indexes.end();)
                it = std::find(live.begin(), live.end(), it->first) == live.end() ? indexes.erase(it) : std::next(it);
            no_block.clear();
            for (auto it = threads.begin(); it != threads.end();) {
                if (!alive.count(it->first)) {
                    if (it->second.handle) CloseHandle(it->second.handle);
                    it = threads.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& [tid, state] : threads) {
            if (!state.handle) continue;
            ULONG64 cycles = 0;
            if (!QueryThreadCycleTime(state.handle, &cycles)) continue;  // the thread ended
            const ULONG64 used = cycles - state.cycles;
            const bool ran = used > 200000;  // ~0.05 ms of CPU; shorter runs count toward the next sample
            const bool is_main = tid == main_tid;
            if (!ran) {
                const bool listed = !timeline_names.empty() && on_timeline(state.label);
                if (!listed && !is_main) continue;
                // Blocked in a system call, the thread's guest registers do not change.
                const char* why = nullptr;
                uint64_t lr = 0;
                std::vector<uint64_t> frames;
                {
                    std::lock_guard<std::mutex> held(process().threads_lock);
                    GuestThread* guest = guest_on(tid);
                    // No translator: the thread has not attached one yet, or has detached it.
                    if (guest && guest->cpu && (why = guest->blocked_in.load())) {
                        lr = get_reg(*guest, 30);
                        if (is_main) {
                            frames.push_back(lr);
                            uint64_t fp = get_reg(*guest, 29);
                            for (int depth = 0; depth < 6 && fp && (fp & 7) == 0; ++depth) {
                                uint64_t record[2];
                                if (!guest_read(fp, record, sizeof record)) break;
                                frames.push_back(record[1]);
                                if (record[0] <= fp) break;
                                fp = record[0];
                            }
                        }
                    }
                }
                HostStack stack{};
                uint64_t waiting_at = 0;
                if (!why) {
                    LARGE_INTEGER from;
                    QueryPerformanceCounter(&from);
                    if (SuspendThread(state.handle) != static_cast<DWORD>(-1)) {
                        CONTEXT context{};
                        context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                        const bool got = GetThreadContext(state.handle, &context);
                        const bool copied = got && listed && copy_stack(context, copy);
                        ResumeThread(state.handle);
                        suspended_for(from, false);
                        if (got) waiting_at = context.Rip;
                        if (copied) stack = unwind_host(context, copy, modules);
                    }
                }
                if (listed) timeline.push_back({now_ms(), state.label, stack, lr, why ? why : "host wait", false});
                if (is_main) {
                    if (why) main_blocked[{why, frames}] += tick_us;
                    else if (waiting_at) main_host_waits[waiting_at] += tick_us;
                }
                continue;
            }
            state.cycles = cycles;
            const uint64_t weight = static_cast<uint64_t>(used / per_microsecond + 0.5);
            if (is_main) main_running += tick_us;
            Totals& totals = *state.totals;
            auto count = [&](const std::string& bucket) {
                totals.buckets[bucket] += weight;
                totals.total += weight;
                total += weight;
            };
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            bool in_module = false, copied = false, found = false;
            TranslatedBlock block;
            BlockIndex* index = nullptr;
            {
                // The registry lock is held across the suspension so the guest
                // thread (and its translator) cannot go away; a thread waiting
                // for the lock is not running and holds nothing the lookup needs.
                std::unique_lock<std::mutex> held(process().threads_lock);
                GuestThread* guest = guest_on(tid);
                if (const char* burst = guest ? guest->blocked_in.load() : nullptr) {
                    // Blocked already: where it is says nothing about where the time went.
                    held.unlock();
                    auto name = burst_names.find(burst);
                    if (name == burst_names.end()) name = burst_names.emplace(burst, std::string("[burst before ") + burst + "]").first;
                    bursts[name->second] += weight;
                    count(name->second);
                    if (!timeline_names.empty() && on_timeline(state.label))
                        timeline.push_back({now_ms(), state.label, HostStack{}, kNone, burst, true});
                    continue;
                }
                // A guest thread has no translator before it attaches one and after it detached it.
                const GuestCpu* cpu = guest ? guest->cpu.get() : nullptr;
                if (cpu) index = &indexes[IndexKey{cpu, tid, guest->tid}];  // may allocate: before the suspension
                bool searched = false;
                LARGE_INTEGER from;
                QueryPerformanceCounter(&from);
                if (SuspendThread(state.handle) == static_cast<DWORD>(-1)) continue;
                const bool got = GetThreadContext(state.handle, &context);
                if (got) {
                    in_module = modules.contains(context.Rip);
                    if (in_module) {
                        copied = copy_stack(context, copy);
                    } else if (index) {
                        const TranslatedBlock* known = index->find(context.Rip);
                        // The same code as when the block was found: not what the
                        // translator put there after it emptied its cache.
                        if (known && known->hash == hash_of_code(known->start, known->end)) {
                            block = *known;
                            found = true;
                            ++block_hits;
                        } else if (!no_block.count(context.Rip)) {
                            // Dynarmic's blocks only change on the thread itself, which is stopped.
                            uint64_t guest_pc = kNone, code = 0;
                            uint32_t bytes = 0;
                            searched = true;
                            ++block_searches;
                            if (host_code_block(*guest, context.Rip, guest_pc, code, bytes) && bytes) {
                                block.start = code;
                                block.end = code + bytes;
                                block.guest_pc = guest_pc;
                                block.tier = 0;
                                found = true;
                            }
                        }
                    }
                }
                ResumeThread(state.handle);
                suspended_for(from, searched);
                if (!got) continue;
                if (searched && !found) {
                    // Digitalis looks its regions up with the thread running.
                    bool optimized = false;
                    uint64_t region = 0;
                    uint32_t bytes = 0;
                    const uint64_t guest_pc = guest_pc_for_host_code_resumed(*guest, context.Rip, &optimized, &region, &bytes);
                    if (guest_pc != kNone) {
                        block.start = bytes ? region : context.Rip;
                        block.end = bytes ? region + bytes : context.Rip + 1;
                        block.guest_pc = guest_pc;
                        block.tier = optimized ? 2 : 1;
                        found = true;
                    }
                }
                if (searched && found) block.hash = hash_of_code(block.start, block.end);
                // Remembered only now: inserting allocates, and the thread may have held the heap lock.
                if (searched && found && block.hash) index->insert(block);
                if (searched && !found && no_block.size() < 100000) no_block.insert(context.Rip);
            }
            const bool listed = !timeline_names.empty() && on_timeline(state.label);
            if (in_module) {
                auto cached = module_cache.find(context.Rip >> 12);
                if (cached == module_cache.end()) {
                    uint64_t base = 0;
                    cached = module_cache.emplace(context.Rip >> 12, module_of(context.Rip, &base)).first;
                }
                // Symbols are resolved once per address at report time; buckets here are modules.
                count(cached->second.empty() ? std::string("[unloaded module]") : cached->second);
                totals.addresses[context.Rip] += weight;
                HostStack stack{};
                if (copied) stack = unwind_host(context, copy, modules);
                if (stack[0]) host_stacks[stack] += weight;
                if (listed) timeline.push_back({now_ms(), state.label, stack, kNone, nullptr, true});
                continue;
            }
            if (!found) {
                // A translator's dispatcher and helpers, the Java VM's compiled code, a driver's.
                static const std::string other = "[generated code outside blocks]";
                count(other);
                if (listed) timeline.push_back({now_ms(), state.label, HostStack{}, kNone, nullptr, true});
                continue;
            }
            static const std::string jit = "[jit]", first_tier = "[jit first tier]", optimized_tier = "[jit optimized]";
            count(block.tier == 2 ? optimized_tier : block.tier == 1 ? first_tier : jit);
            totals.guest_pcs[block.guest_pc] += weight;
            if (listed) timeline.push_back({now_ms(), state.label, HostStack{}, block.guest_pc, nullptr, true});
            if (record_jit) {
                jit_samples.push_back({state.label, context.Rip, block.start, block.guest_pc, weight, block.tier ? block.tier : 1});
                jit_regions[block.start] = static_cast<uint32_t>(block.end - block.start);
            }
        }
        // The next sample, a varying time from this one; a tick that took
        // longer than that is not caught up on.
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        next_tick += std::chrono::microseconds(profiler::next_interval_us(hz, random));
        const auto after = std::chrono::steady_clock::now();
        if (next_tick <= after) {
            next_tick = after;
            Sleep(1);
        } else {
            const auto wait = std::chrono::duration_cast<std::chrono::microseconds>(next_tick - after).count();
            Sleep(static_cast<DWORD>(std::max<int64_t>(1, (wait + 500) / 1000)));
        }
    }
    timeEndPeriod(1);
    g_syscall_stacks_enabled = false;
    // Writing the report takes a while and must not take the game's processors.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (auto& [tid, state] : threads)
        if (state.handle) CloseHandle(state.handle);
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    std::vector<std::pair<uint64_t, int>> syscalls;
    for (int i = 0; i < 512; ++i) {
        const uint64_t n = g_syscall_counts[i].load() - syscalls_before[i];
        if (n) syscalls.emplace_back(n, i);
    }
    std::sort(syscalls.rbegin(), syscalls.rend());
    // Symbols once per address, folded into module!function. Weights stay in
    // microseconds until printed.
    std::unordered_map<uint64_t, std::string> function_names;
    auto function_name = [&](uint64_t ip) -> const std::string& {
        auto it = function_names.find(ip);
        if (it == function_names.end()) it = function_names.emplace(ip, function_of(ip)).first;
        return it->second;
    };
    std::map<std::string, uint64_t> functions;
    std::unordered_map<uint64_t, uint64_t> guest_pcs;  // all threads
    for (const auto& [label, totals] : by_label) {
        for (const auto& [ip, n] : totals.addresses) functions[function_name(ip)] += n;
        for (const auto& [pc, n] : totals.guest_pcs) guest_pcs[pc] += n;
    }
    GuestCode code;
    code.read();
    auto where_is = [&](uint64_t pc) { return code.where(pc); };
    std::map<std::string, uint64_t> guest_libraries;
    std::map<std::string, uint64_t> guest_blocks;
    uint64_t guest_total = 0;
    for (const auto& [pc, n] : guest_pcs) {
        const GuestCode::Mapping* mapping = code.find(pc);
        guest_libraries[mapping ? mapping->name : "?"] += n;
        guest_blocks[mapping ? code.where(pc) : "?"] += n;
        guest_total += n;
    }
    if (record_jit) {
        // Regions stay in place until their thread's cache is reset; a failed read skips one.
        std::map<uint64_t, uint64_t> offsets;
        if (FILE* code_file = std::fopen((path + ".code").c_str(), "wb")) {
            std::vector<uint8_t> bytes;
            uint64_t offset = 0;
            for (const auto& [region, size] : jit_regions) {
                bytes.resize(size);
                SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(region), bytes.data(), size, &got) || got != size) continue;
                std::fwrite(bytes.data(), 1, size, code_file);
                offsets[region] = offset;
                offset += size;
            }
            std::fclose(code_file);
        }
        if (FILE* jit = std::fopen((path + ".jit").c_str(), "w")) {
            for (const auto& [region, offset] : offsets)
                std::fprintf(jit, "R %llx %u %llu\n", static_cast<unsigned long long>(region), jit_regions[region],
                             static_cast<unsigned long long>(offset));
            // M: an executable mapping, the file offset of its start and its
            // name. B: the address its library is loaded at (an address in the
            // mapping minus this is the library's virtual address), when the
            // library's program headers gave it.
            for (const auto& mapping : code.mappings) {
                std::fprintf(jit, "M %llx %llx %llx %s\n", static_cast<unsigned long long>(mapping.start),
                             static_cast<unsigned long long>(mapping.end), static_cast<unsigned long long>(mapping.offset),
                             mapping.name.c_str());
                if (mapping.elf)
                    std::fprintf(jit, "B %llx %llx %s\n", static_cast<unsigned long long>(mapping.start),
                                 static_cast<unsigned long long>(mapping.load_address), mapping.name.c_str());
            }
            // The last field is the guest instruction before the region: a call there makes it a return's landing.
            for (const auto& s : jit_samples) {
                uint32_t before = 0;
                SIZE_T got = 0;
                ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(s.guest_pc - 4), &before, sizeof before, &got);
                std::fprintf(jit, "S %s|%llx|%llx|%llx|%d|%llu|%x\n", s.label.c_str(), static_cast<unsigned long long>(s.ip),
                             static_cast<unsigned long long>(s.region), static_cast<unsigned long long>(s.guest_pc), s.tier,
                             static_cast<unsigned long long>(s.weight), before);
            }
            std::fclose(jit);
        }
    }
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) {
        LOGE("profile", "cannot write the report %s", path.c_str());
        return;
    }
    std::fprintf(f, "%.0f ms of CPU over %.0f s: %.2f cores (the figures below are ms of CPU)\n",
                 to_ms(total), seconds, total / 1e6 / seconds);
    auto counts_us = [&](uint64_t counts) { return static_cast<double>(counts) * 1e6 / static_cast<double>(counter_frequency.QuadPart); };
    const double suspended_us = counts_us(suspended_counts), search_us = counts_us(search_counts);
    const uint64_t plain = suspensions - block_searches;
    std::fprintf(f, "sampled %d times a second (AXRB_DIRECT_PROFILE_HZ), %llu times; threads were suspended %llu times for %.1f ms "
                    "in all (%.0f us at most)\n",
                 hz, static_cast<unsigned long long>(ticks), static_cast<unsigned long long>(suspensions), suspended_us / 1e3,
                 counts_us(longest_suspension));
    std::fprintf(f, "  %llu of them searched a translator for the block: %.1f ms (%.0f us each); the other %llu: %.1f ms (%.0f us each), "
                    "%llu in a block found before\n",
                 static_cast<unsigned long long>(block_searches), search_us / 1e3,
                 block_searches ? search_us / static_cast<double>(block_searches) : 0.0,
                 static_cast<unsigned long long>(plain), (suspended_us - search_us) / 1e3,
                 plain ? (suspended_us - search_us) / static_cast<double>(plain) : 0.0,
                 static_cast<unsigned long long>(block_hits));
    std::fprintf(f, "guest code is library+virtual address, as in the runtime's log\n\n");
    for (const auto& [bucket, n] : bursts)
        std::fprintf(f, "%9.1f %5.1f%%  %s\n", to_ms(n), percent(n, total), bucket.c_str());
    std::fprintf(f, "\n");
    std::vector<std::pair<std::string, uint64_t>> ordered;
    for (const auto& [label, totals] : by_label)
        if (totals.total) ordered.emplace_back(label, totals.total);
    std::stable_sort(ordered.begin(), ordered.end(), [](auto& a, auto& b) { return a.second > b.second; });
    std::fprintf(f, "== syscalls (per second)\n");
    for (size_t i = 0; i < syscalls.size() && i < 25; ++i)
        std::fprintf(f, "%10.0f  %s (%d)\n", syscalls[i].first / seconds, syscall_name(syscalls[i].second), syscalls[i].second);
    {
        std::vector<std::pair<uint64_t, std::pair<uint64_t, std::vector<uint64_t>>>> stacks;
        {
            std::lock_guard<std::mutex> held(g_syscall_stacks_lock);
            for (const auto& [key, n] : g_syscall_stacks) stacks.emplace_back(n, key);
        }
        std::sort(stacks.begin(), stacks.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::fprintf(f, "\n== syscall stacks (1 sample per 4096 calls)\n");
        for (size_t i = 0; i < stacks.size() && i < 15; ++i) {
            std::fprintf(f, "%7llu  %s:", static_cast<unsigned long long>(stacks[i].first), syscall_name(stacks[i].second.first));
            for (uint64_t pc : stacks[i].second.second) std::fprintf(f, " %s", where_is(pc).c_str());
            std::fprintf(f, "\n");
        }
    }
    std::fprintf(f, "\n== threads\n");
    for (const auto& [label, n] : ordered) {
        std::fprintf(f, "%9.1f %5.1f%%  %s:", to_ms(n), percent(n, total), label.c_str());
        const auto buckets = by_weight(by_label[label].buckets);
        for (size_t i = 0; i < buckets.size() && i < 5; ++i)
            std::fprintf(f, "  %s %.0f%%", buckets[i].first.c_str(), percent(buckets[i].second, n));
        std::fprintf(f, "\n");
    }
    std::fprintf(f, "\n== host functions of the busiest threads (percent of the thread)\n");
    for (size_t t = 0; t < ordered.size() && t < 4; ++t) {
        std::map<std::string, uint64_t> mine;
        for (const auto& [ip, n] : by_label[ordered[t].first].addresses) mine[function_name(ip)] += n;
        const auto v = by_weight(mine);
        std::fprintf(f, "  %s\n", ordered[t].first.c_str());
        for (size_t i = 0; i < v.size() && i < 15; ++i)
            std::fprintf(f, "%9.1f %5.1f%%  %s\n", to_ms(v[i].second), percent(v[i].second, ordered[t].second), v[i].first.c_str());
    }
    std::fprintf(f, "\n== guest blocks of the busiest threads (percent of the thread)\n");
    for (size_t t = 0; t < ordered.size() && t < 8; ++t) {
        std::vector<std::pair<uint64_t, uint64_t>> v;
        for (const auto& [pc, n] : by_label[ordered[t].first].guest_pcs) v.emplace_back(n, pc);
        std::sort(v.rbegin(), v.rend());
        std::fprintf(f, "  %s\n", ordered[t].first.c_str());
        for (size_t i = 0; i < v.size() && i < 12; ++i)
            std::fprintf(f, "%9.1f %5.1f%%  %s\n", to_ms(v[i].first), percent(v[i].first, ordered[t].second), where_is(v[i].second).c_str());
    }
    {
        uint64_t blocked = 0, waiting = 0;
        for (const auto& [key, n] : main_blocked) blocked += n;
        for (const auto& [ip, n] : main_host_waits) waiting += n;
        std::fprintf(f, "\n== busiest thread wall time (ms): running %.0f, blocked in syscalls %.0f, waiting in host code %.0f\n",
                     to_ms(main_running), to_ms(blocked), to_ms(waiting));
        std::vector<std::pair<uint64_t, std::pair<std::string, std::vector<uint64_t>>>> v;
        for (const auto& [key, n] : main_blocked) v.emplace_back(n, key);
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
        for (size_t i = 0; i < v.size() && i < 25; ++i) {
            std::fprintf(f, "%9.1f  %s:", to_ms(v[i].first), v[i].second.first.c_str());
            for (uint64_t pc : v[i].second.second) std::fprintf(f, " %s", where_is(pc).c_str());
            std::fprintf(f, "\n");
        }
        std::map<std::string, uint64_t> waits;
        for (const auto& [ip, n] : main_host_waits) waits[function_name(ip)] += n;
        const auto w = by_weight(waits);
        for (size_t i = 0; i < w.size() && i < 15; ++i)
            std::fprintf(f, "%9.1f  host wait %s\n", to_ms(w[i].second), w[i].first.c_str());
    }
    {
        // Folded by symbol, so different offsets within a function count together.
        std::map<std::string, uint64_t> folded;
        for (const auto& [stack, n] : host_stacks) {
            std::string text;
            for (uint64_t ip : stack) {
                if (!ip) break;
                text += (text.empty() ? "" : " < ") + function_name(ip);
            }
            folded[text] += n;
        }
        const auto v = by_weight(folded);
        std::fprintf(f, "\n== host stacks (non-JIT samples, callers to the right)\n");
        for (size_t i = 0; i < v.size() && i < 60; ++i)
            std::fprintf(f, "%9.1f  %s\n", to_ms(v[i].second), v[i].first.c_str());
    }
    const auto top = by_weight(functions);
    std::fprintf(f, "\n== host functions (non-JIT samples, percent of all CPU)\n");
    for (size_t i = 0; i < top.size() && i < 80; ++i)
        std::fprintf(f, "%9.1f %5.1f%%  %s\n", to_ms(top[i].second), percent(top[i].second, total), top[i].first.c_str());
    std::fprintf(f, "\n== guest libraries (translated code: %.1f ms)\n", to_ms(guest_total));
    for (const auto& [name, n] : by_weight(guest_libraries))
        std::fprintf(f, "%9.1f %5.1f%%  %s\n", to_ms(n), percent(n, guest_total), name.c_str());
    std::fprintf(f, "\n== guest blocks (percent of translated code)\n");
    const auto blocks = by_weight(guest_blocks);
    for (size_t i = 0; i < blocks.size() && i < 400; ++i)
        std::fprintf(f, "%9.1f %5.1f%%  %s\n", to_ms(blocks[i].second), percent(blocks[i].second, guest_total), blocks[i].first.c_str());
    std::fclose(f);
    if (!timeline.empty()) {
        if (FILE* t = std::fopen((path + ".timeline").c_str(), "w")) {
            for (const auto& m : timeline) {
                std::fprintf(t, "%7u %-22s %s", m.ms, m.label.c_str(), !m.ran ? m.why : "run");
                if (m.ran && m.why) std::fprintf(t, " then %s", m.why);
                if (m.guest_pc != kNone && m.guest_pc) std::fprintf(t, " guest=%s", where_is(m.guest_pc).c_str());
                for (uint64_t ip : m.stack) {
                    if (!ip) break;
                    std::fprintf(t, " < %s", function_name(ip).c_str());
                }
                std::fprintf(t, "\n");
            }
            std::fclose(t);
        }
    }
    LOGI("profile", "report written to %s", path.c_str());
}

}  // namespace

void profiler_start() {
    const char* path = std::getenv("AXRB_DIRECT_PROFILE");
    if (!path || !*path) return;
    const char* start = std::getenv("AXRB_DIRECT_PROFILE_START");
    const char* seconds = std::getenv("AXRB_DIRECT_PROFILE_SECONDS");
    std::thread(run, std::string(path), start ? std::atof(start) : 0.0, seconds ? std::atof(seconds) : 60.0).detach();
}

}  // namespace axrb
