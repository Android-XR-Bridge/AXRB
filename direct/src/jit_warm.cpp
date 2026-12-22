#include "jit_warm.h"

#include "cpu.h"
#include "kernel.h"
#include "linux.h"
#include "log.h"
#include "memory.h"
#include "platform/host_fs.h"
#include "vfs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace axrb {
using namespace linux_abi;

namespace {

using Clock = std::chrono::steady_clock;

struct Block {
    uint64_t pc;
    uint32_t fpcr;
};

// Dynarmic's location: a 56-bit pc and FPCR bits 19-26.
uint64_t block_key(uint64_t pc, uint32_t fpcr) {
    return (pc & ((1ull << 56) - 1)) | (static_cast<uint64_t>((fpcr >> 19) & 0xff) << 56);
}

// What a group knows of one of its blocks in this run.
struct Known {
    uint32_t first_tid = 0;
    uint8_t threads = 0;   // threads of the group that executed it
    uint8_t recorded = 0;  // the count written to the profile in this run
    uint8_t wanted = 0;    // threads the profile still wants it compiled ahead for
    bool dirty = false;    // in Group::dirty
    uint32_t ready_index = UINT32_MAX;  // its place in Group::ready
};

// Threads of the same name, digits ignored ("Worker Thread 3"). A block is
// compiled ahead for a group's threads when at least two of them executed it in
// this run (code the group shares, not one thread's own), and for as many of
// them as executed it in the recent runs. Compiling everything for every thread
// would cost each of them memory for the others' code.
struct Group {
    std::string name;
    std::mutex lock;
    std::unordered_map<uint64_t, Known> known;
    std::vector<Block> shared;  // executed by at least two of the group's threads
    std::atomic<size_t> shared_size{0};
    std::vector<Block> ready;   // profile blocks whose library is mapped
    std::atomic<size_t> ready_size{0};
    std::vector<Block> dirty;   // blocks whose thread count the profile does not have yet
    std::atomic<uint64_t> compiled{0}, compile_ns{0};  // during execution, for the report
    std::atomic<uint64_t> ahead{0}, ahead_used{0};       // compiled ahead of execution, and executed since
    // Translator thread only: profile blocks whose library is not mapped (yet).
    struct Pending {
        uint32_t module, offset;
        uint8_t fpcr_bits, threads;
    };
    std::vector<Pending> pending;
};

constexpr size_t kMaxGroups = 256;
std::array<std::unique_ptr<Group>, kMaxGroups> g_groups;
std::atomic<size_t> g_group_count{0};
std::mutex g_groups_lock;
std::atomic<bool> g_enabled{false};
// WarmOptions::settled_code_only; set before the translator threads start.
bool g_settled_only = false;

std::string group_key(const std::string& name) {
    std::string key;
    for (char c : name)
        if (c < '0' || c > '9') key += c;
    return key;
}

// Finds or adds the group of a name; -1 when there are too many.
int group_id(const std::string& key) {
    std::lock_guard<std::mutex> held(g_groups_lock);
    const size_t count = g_group_count.load(std::memory_order_relaxed);
    for (size_t i = 0; i < count; ++i)
        if (g_groups[i]->name == key) return static_cast<int>(i);
    if (count == kMaxGroups) return -1;
    g_groups[count] = std::make_unique<Group>();
    g_groups[count]->name = key;
    g_group_count.store(count + 1, std::memory_order_release);
    return static_cast<int>(count);
}

// The counts worth writing to the profile: 1, 2, 4, 8... (the group is locked).
void note_count(Group& group, Known& k, uint64_t pc, uint32_t fpcr) {
    if (!k.dirty && k.threads > k.recorded && (k.threads & (k.threads - 1)) == 0) {
        k.dirty = true;
        group.dirty.push_back({pc, fpcr});
    }
}

bool shareable(uint64_t pc);

// A thread of the group executed the block (the group is locked; the
// translator thread).
void executed(Group& group, Known& k, uint32_t tid, uint64_t pc, uint32_t fpcr) {
    if (k.threads == 0) k.first_tid = tid;
    else if (k.threads == 1 && k.first_tid == tid) return;  // the same thread again, after an invalidation
    if (k.threads < 255) ++k.threads;
    note_count(group, k, pc, fpcr);
    if (k.threads == 2 && shareable(pc)) {
        // A second thread needed it: the group's other threads probably will.
        group.shared.push_back({pc, fpcr});
        group.shared_size.store(group.shared.size(), std::memory_order_release);
    }
}

Group* thread_group(GuestThread& thread) {
    int g = thread.jit_group.load(std::memory_order_relaxed);
    if (g < 0 || thread.jit_group_name != thread.name) {
        g = group_id(group_key(thread.name));
        thread.jit_group_name = thread.name;
        thread.jit_group.store(g, std::memory_order_release);
    }
    return g < 0 ? nullptr : g_groups[g].get();
}

// --- the translator thread's state ------------------------------------------

std::vector<std::string> g_modules;
std::unordered_map<std::string, uint32_t> g_module_ids;

uint32_t module_id(const std::string& name) {
    auto [it, added] = g_module_ids.emplace(name, static_cast<uint32_t>(g_modules.size()));
    if (added) g_modules.push_back(name);
    return it->second;
}

// The executable file mappings, sorted by address.
struct Range {
    uint64_t start, end, offset;
    uint32_t module;
};
std::vector<Range> g_ranges;
// The mappings changed since resolve_pending() last saw them.
bool g_ranges_changed = false;

bool refresh_ranges() {
    std::vector<Range> ranges;
    std::vector<std::pair<std::string, Range>> named;
    address_space().for_each([&](const Vma& vma) {
        if (warm_mapping_eligible(vma.prot, vma.file != nullptr, vma.name, g_settled_only))
            named.push_back({vma.name, Range{vma.start, vma.end, vma.offset, 0}});
    });
    for (auto& [name, range] : named) {
        range.module = module_id(name);
        ranges.push_back(range);
    }
    std::sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) { return a.start < b.start; });
    const bool changed = ranges.size() != g_ranges.size() ||
                         !std::equal(ranges.begin(), ranges.end(), g_ranges.begin(), [](const Range& a, const Range& b) {
                             return a.start == b.start && a.end == b.end && a.offset == b.offset && a.module == b.module;
                         });
    g_ranges = std::move(ranges);
    // Whoever refreshed (the profile's recording does, for a library it does
    // not know), the blocks waiting for a library are looked at again.
    if (changed) g_ranges_changed = true;
    return changed;
}

const Range* range_at(uint64_t pc) {
    auto it = std::upper_bound(g_ranges.begin(), g_ranges.end(), pc, [](uint64_t a, const Range& r) { return a < r.start; });
    if (it == g_ranges.begin()) return nullptr;
    --it;
    return pc < it->end ? &*it : nullptr;
}

// Whether a block that two threads of a group executed is compiled for the
// group's others. With settled_code_only, only code of a loaded library: not
// what a game generates, nor a library that is being relocated.
bool shareable(uint64_t pc) {
    if (!g_settled_only || range_at(pc)) return true;
    // A library mapped since the ranges were read, perhaps.
    static Clock::time_point next_refresh;
    const auto now = Clock::now();
    if (now < next_refresh) return false;
    next_refresh = now + std::chrono::milliseconds(100);
    refresh_ranges();
    return range_at(pc) != nullptr;
}

// --- the profile file ---------------------------------------------------------
// "AXRBJIT3", then records: 'S' u32: a run begins; 'M' u16 id, u16 length,
// library path; 'G' u16 id, u16 length, group name; 'E' u8 group, u16 library,
// u32 file offset, u8 FPCR bits 19-26, u8 threads: a block the group's threads
// executed in the run. Ids refer to their latest definition. A run appends its
// own records; blocks not executed in either of the last two runs are not
// compiled ahead, and the file is rewritten without old ones when it grows.

constexpr char kMagic[8] = {'A', 'X', 'R', 'B', 'J', 'I', 'T', '3'};
constexpr size_t kEntryBytes = 10;
constexpr uint32_t kRecentRuns = 2, kKeptRuns = 6;
constexpr size_t kMaxRunEntries = 4'000'000;

std::wstring g_profile_path;
FILE* g_profile = nullptr;
size_t g_run_entries = 0;  // written in this run
std::vector<bool> g_module_written, g_group_written;

void write_name(char type, uint32_t id, const std::string& name) {
    const uint16_t fields[2] = {static_cast<uint16_t>(id), static_cast<uint16_t>(std::min<size_t>(name.size(), 0xffff))};
    std::fputc(type, g_profile);
    std::fwrite(fields, 2, 2, g_profile);
    std::fwrite(name.data(), 1, fields[1], g_profile);
}

void write_definitions(uint32_t group, uint32_t module) {
    if (g_module_written.size() <= module) g_module_written.resize(module + 1);
    if (!g_module_written[module]) {
        write_name('M', module, g_modules[module]);
        g_module_written[module] = true;
    }
    if (g_group_written.size() <= group) g_group_written.resize(group + 1);
    if (!g_group_written[group]) {
        write_name('G', group, g_groups[group]->name);
        g_group_written[group] = true;
    }
}

void write_entry(uint32_t group, uint32_t module, uint32_t offset, uint8_t fpcr_bits, uint8_t threads) {
    write_definitions(group, module);
    uint8_t record[kEntryBytes] = {'E', static_cast<uint8_t>(group)};
    const uint16_t library = static_cast<uint16_t>(module);
    std::memcpy(record + 2, &library, 2);
    std::memcpy(record + 4, &offset, 4);
    record[8] = fpcr_bits;
    record[9] = threads;
    std::fwrite(record, 1, sizeof record, g_profile);
}

void write_run(uint32_t run) {
    std::fputc('S', g_profile);
    std::fwrite(&run, 4, 1, g_profile);
}

struct LoadedEntry {
    uint32_t module, offset;
    uint8_t fpcr_bits, threads;  // threads: the highest count in its latest run
    uint32_t run;                // the latest run that executed it
};

// Reads the profile, keeps the blocks of recent runs for compilation ahead,
// rewrites it without old runs when it has grown, and opens it to append this run.
void open_profile() {
    std::vector<uint8_t> data;
    if (FILE* f = os::open_stdio(g_profile_path, "rb")) {
        uint8_t buffer[1 << 16];
        for (size_t n; (n = std::fread(buffer, 1, sizeof buffer, f)) > 0;) data.insert(data.end(), buffer, buffer + n);
        std::fclose(f);
    }
    if (!data.empty() && (data.size() < sizeof kMagic || std::memcmp(data.data(), kMagic, sizeof kMagic))) {
        LOGW("jit", "ignoring translation profile %s: unknown format", narrow(g_profile_path).c_str());
        data.clear();
    }
    // group -> (library, offset, fpcr bits) -> entry, in the order first recorded
    std::vector<std::vector<LoadedEntry>> entries(kMaxGroups);
    std::vector<std::unordered_map<uint64_t, size_t>> index(kMaxGroups);
    std::unordered_map<uint16_t, uint32_t> modules;  // file id -> library
    std::unordered_map<uint16_t, int> groups;        // file id -> group
    uint32_t run = 0, last_run = 0;
    size_t at = data.empty() ? 0 : sizeof kMagic, records = 0;
    auto u16 = [&](size_t i) { uint16_t v; std::memcpy(&v, &data[i], 2); return v; };
    while (at < data.size()) {
        const uint8_t type = data[at];
        if (type == 'S' && at + 5 <= data.size()) {
            std::memcpy(&run, &data[at + 1], 4);
            last_run = std::max(last_run, run);
            at += 5;
        } else if ((type == 'M' || type == 'G') && at + 5 <= data.size()) {
            const uint16_t id = u16(at + 1), length = u16(at + 3);
            if (at + 5 + length > data.size()) break;
            std::string name(reinterpret_cast<const char*>(&data[at + 5]), length);
            if (type == 'M') modules[id] = module_id(name);
            else groups[id] = group_id(name);
            at += 5 + length;
        } else if (type == 'E' && at + kEntryBytes <= data.size()) {
            LoadedEntry e;
            const uint8_t group = data[at + 1];
            const uint16_t module = u16(at + 2);
            std::memcpy(&e.offset, &data[at + 4], 4);
            e.fpcr_bits = data[at + 8];
            e.threads = data[at + 9];
            e.run = run;
            at += kEntryBytes;
            ++records;
            auto g = groups.find(group);
            auto m = modules.find(module);
            if (g == groups.end() || m == modules.end() || g->second < 0) continue;
            e.module = m->second;
            const uint64_t key = (static_cast<uint64_t>(e.module) << 40) | (static_cast<uint64_t>(e.offset) << 8) | e.fpcr_bits;
            auto [it, added] = index[g->second].try_emplace(key, entries[g->second].size());
            if (added) {
                entries[g->second].push_back(e);
                continue;
            }
            LoadedEntry& known = entries[g->second][it->second];
            if (e.run > known.run) {
                known.run = e.run;
                known.threads = e.threads;
            } else if (e.run == known.run) {
                known.threads = std::max(known.threads, e.threads);
            }
        } else {
            break;  // a record cut short when the process ended
        }
    }
    const uint32_t this_run = last_run + 1;
    size_t unique = 0, recent = 0, kept = 0;
    for (size_t g = 0; g < kMaxGroups; ++g)
        for (const LoadedEntry& e : entries[g]) {
            ++unique;
            if (e.run + kKeptRuns >= this_run) ++kept;
            if (e.run + kRecentRuns < this_run) continue;
            ++recent;
            g_groups[g]->pending.push_back({e.module, e.offset, e.fpcr_bits, e.threads});
        }
    LOGI("jit", "translation profile: %zu blocks executed in the last %u runs, of %zu", recent, kRecentRuns, unique);

    // Rewritten without old runs when most records are history; else appended.
    const bool rewrite = data.empty() || at < data.size() || records > 2 * kept + 200000;
    const std::wstring target = rewrite ? g_profile_path + L".new" : g_profile_path;
    g_profile = os::open_stdio(target, rewrite ? "wb" : "ab");
    if (!g_profile) {
        LOGW("jit", "cannot write the translation profile %s", narrow(target).c_str());
        return;
    }
    if (rewrite) {
        std::fwrite(kMagic, 1, sizeof kMagic, g_profile);
        for (uint32_t r = this_run > kKeptRuns ? this_run - kKeptRuns : 0; r < this_run; ++r) {
            bool marked = false;
            for (size_t g = 0; g < kMaxGroups; ++g)
                for (const LoadedEntry& e : entries[g]) {
                    if (e.run != r) continue;
                    if (!marked) write_run(r);
                    marked = true;
                    write_entry(static_cast<uint32_t>(g), e.module, e.offset, e.fpcr_bits, e.threads);
                }
        }
        // The definitions are written again in this run's part.
        g_module_written.assign(g_module_written.size(), false);
        g_group_written.assign(g_group_written.size(), false);
        std::fclose(g_profile);
        if (os::rename_path(target, g_profile_path, true) != 0) {
            LOGW("jit", "cannot replace the translation profile %s", narrow(g_profile_path).c_str());
            os::remove_file(target);
        }
        g_profile = os::open_stdio(g_profile_path, "ab");
        if (!g_profile) return;
    }
    write_run(this_run);
    // AXRB usually ends with the process: what is written must be complete.
    std::fflush(g_profile);
}

// Writes the blocks whose thread counts changed since the last call to the profile.
void record_profile() {
    if (!g_profile) return;
    bool refreshed = false;
    const size_t groups = g_group_count.load(std::memory_order_acquire);
    for (size_t gi = 0; gi < groups; ++gi) {
        Group& group = *g_groups[gi];
        std::vector<std::pair<Block, uint8_t>> blocks;
        {
            std::lock_guard<std::mutex> held(group.lock);
            for (const Block& block : group.dirty) {
                Known& k = group.known[block_key(block.pc, block.fpcr)];
                k.dirty = false;
                if (k.threads <= k.recorded) continue;
                k.recorded = k.threads;
                blocks.push_back({block, k.threads});
            }
            group.dirty.clear();
        }
        for (const auto& [block, threads] : blocks) {
            if (g_run_entries >= kMaxRunEntries) return;
            const Range* range = range_at(block.pc);
            if (!range && !refreshed) {
                refresh_ranges();
                refreshed = true;
                range = range_at(block.pc);
            }
            if (!range) continue;  // anonymous code is not recorded
            const uint64_t offset = range->offset + (block.pc - range->start);
            if (offset > UINT32_MAX || range->module > 0xffff) continue;
            write_entry(static_cast<uint32_t>(gi), range->module, static_cast<uint32_t>(offset),
                        static_cast<uint8_t>((block.fpcr >> 19) & 0xff), threads);
            ++g_run_entries;
        }
    }
    std::fflush(g_profile);
}

// Moves profile blocks whose library is now mapped to their group's ready list.
void resolve_pending() {
    std::unordered_map<uint32_t, std::vector<const Range*>> by_module;
    for (const Range& r : g_ranges) by_module[r.module].push_back(&r);
    const size_t groups = g_group_count.load(std::memory_order_acquire);
    for (size_t gi = 0; gi < groups; ++gi) {
        Group& group = *g_groups[gi];
        if (group.pending.empty()) continue;
        std::vector<std::pair<Block, uint8_t>> found;
        std::vector<Group::Pending> still;
        for (const Group::Pending& e : group.pending) {
            if (!warm_offset_valid(e.offset)) continue;  // not a block: a damaged profile
            bool mapped = false;
            if (auto it = by_module.find(e.module); it != by_module.end())
                for (const Range* r : it->second)
                    if (e.offset >= r->offset && e.offset - r->offset < r->end - r->start) {
                        found.push_back({{r->start + (e.offset - r->offset), static_cast<uint32_t>(e.fpcr_bits) << 19}, e.threads});
                        mapped = true;
                        break;
                    }
            if (!mapped) still.push_back(e);
        }
        group.pending.swap(still);
        if (found.empty()) continue;
        std::lock_guard<std::mutex> held(group.lock);
        for (const auto& [block, threads] : found) {
            Known& k = group.known[block_key(block.pc, block.fpcr)];
            // Threads that executed it already in this run count against the profile's.
            k.wanted = threads > k.threads ? static_cast<uint8_t>(threads - k.threads) : 0;
            if (!k.wanted) continue;
            k.ready_index = static_cast<uint32_t>(group.ready.size());
            group.ready.push_back(block);
        }
        group.ready_size.store(group.ready.size(), std::memory_order_release);
    }
}

// Takes the threads' queued blocks (the translator thread, regularly).
void drain_events() {
    std::vector<std::pair<uint32_t, std::vector<GuestThread::JitEvent>>> taken;
    for_each_cpu_thread([&](GuestThread& thread) {
        std::lock_guard<std::mutex> held(thread.jit_events_lock);
        if (thread.jit_events.empty()) return;
        taken.push_back({static_cast<uint32_t>(thread.tid), {}});
        taken.back().second.swap(thread.jit_events);
    });
    std::unordered_map<uint32_t, size_t> frontiers;  // tid -> profile blocks executed
    for (auto& [tid, events] : taken)
        for (const GuestThread::JitEvent& e : events) {
            if (e.group < 0 || static_cast<size_t>(e.group) >= g_group_count.load(std::memory_order_acquire)) continue;
            Group& group = *g_groups[e.group];
            std::lock_guard<std::mutex> held(group.lock);
            Known& k = group.known[block_key(e.pc, e.fpcr)];
            if (!e.ran_ahead_block && k.wanted) --k.wanted;  // the thread compiled it itself: one less to do ahead
            executed(group, k, tid, e.pc, e.fpcr);
            if (k.ready_index != UINT32_MAX) ++frontiers[tid];
        }
    if (frontiers.empty()) return;
    for_each_cpu_thread([&](GuestThread& thread) {
        auto it = frontiers.find(static_cast<uint32_t>(thread.tid));
        if (it != frontiers.end()) thread.jit_profile_frontier.fetch_add(it->second, std::memory_order_relaxed);
    });
}

// --- compiling ahead of the threads --------------------------------------------

constexpr auto kVisitBudget = std::chrono::microseconds(2000);
constexpr size_t kBatch = 64;
// Profile blocks (in the order the previous runs first executed them) are
// compiled this far ahead of the number the thread executed: far enough to stay
// ahead of it, without the memory for code it reaches much later, if at all.
constexpr size_t kLookahead = 30000;

size_t ready_limit(const GuestThread& thread, size_t size) {
    return std::min(size, thread.jit_profile_frontier.load(std::memory_order_relaxed) + kLookahead);
}

bool has_work(GuestThread& thread) {
    const int g = thread.jit_group.load(std::memory_order_acquire);
    if (g < 0) return false;
    if (thread.jit_warm_group != g) return true;
    const Group& group = *g_groups[g];
    return thread.jit_warm_shared < group.shared_size.load(std::memory_order_acquire) ||
           thread.jit_warm_ready < ready_limit(thread, group.ready_size.load(std::memory_order_acquire));
}

// Compiles blocks of `list` from `cursor` on; false when the time is up or the
// thread needs its translator. Profile blocks are skipped once enough threads
// have them, and wait until the thread got close to them.
bool compile_list(Group& group, const std::vector<Block>& list, bool profile, size_t& cursor, AheadCompiler& compiler,
                  Clock::time_point deadline, const GuestThread& thread) {
    for (;;) {
        Block batch[kBatch];
        size_t positions[kBatch];
        size_t n = 0, taken = 0;
        {
            std::lock_guard<std::mutex> held(group.lock);
            const size_t end = profile ? ready_limit(thread, list.size()) : list.size();
            for (; cursor + taken < end && n < kBatch; ++taken) {
                const Block& block = list[cursor + taken];
                if (profile && !group.known[block_key(block.pc, block.fpcr)].wanted) continue;
                positions[n] = cursor + taken;
                batch[n++] = block;
            }
        }
        if (taken == 0) return true;
        size_t i = 0;
        bool compiled[kBatch];
        for (; i < n && Clock::now() < deadline; ++i) {
            // Writable again since its mapping was looked at (the game patches
            // its code, or the address is another mapping's now): not ahead.
            if (g_settled_only && address_space().check(batch[i].pc, 4, PROT_WRITE_)) {
                compiled[i] = false;
                continue;
            }
            const auto result = compiler.compile(batch[i].pc, batch[i].fpcr);
            if (result == AheadCompiler::Busy) break;  // the thread compiles: come back later
            compiled[i] = result == AheadCompiler::Compiled;
            if (compiled[i]) group.ahead.fetch_add(1, std::memory_order_relaxed);
        }
        if (profile) {
            std::lock_guard<std::mutex> held(group.lock);
            for (size_t j = 0; j < i; ++j)
                if (compiled[j]) {
                    Known& k = group.known[block_key(batch[j].pc, batch[j].fpcr)];
                    if (k.wanted) --k.wanted;
                }
        }
        if (i < n) {
            cursor = positions[i];  // resume at the first block not compiled
            return false;
        }
        cursor += taken;
    }
}

void visit(GuestThread& thread, AheadCompiler& compiler) {
    const int g = thread.jit_group.load(std::memory_order_acquire);
    if (g < 0) return;
    if (thread.jit_warm_group != g) {
        thread.jit_warm_group = g;
        thread.jit_warm_shared = thread.jit_warm_ready = 0;
        thread.jit_profile_frontier.store(0, std::memory_order_relaxed);
    }
    Group& group = *g_groups[g];
    const auto deadline = Clock::now() + kVisitBudget;
    // What the group's other threads need in this run first, then the profile.
    if (compile_list(group, group.shared, false, thread.jit_warm_shared, compiler, deadline, thread))
        compile_list(group, group.ready, true, thread.jit_warm_ready, compiler, deadline, thread);
}

void report(int seconds, JitTotals& reported, std::array<std::pair<uint64_t, uint64_t>, kMaxGroups>& group_reported) {
    const JitTotals t = jit_totals();
    const size_t groups = g_group_count.load(std::memory_order_acquire);
    if (t.compiled != reported.compiled || t.precompiled != reported.precompiled) {
        // The thread groups that spent most time translating.
        std::vector<std::pair<uint64_t, size_t>> top;
        for (size_t gi = 0; gi < groups; ++gi) {
            const uint64_t ns = g_groups[gi]->compile_ns.load(std::memory_order_relaxed);
            if (ns > group_reported[gi].second) top.push_back({ns - group_reported[gi].second, gi});
        }
        std::sort(top.rbegin(), top.rend());
        std::string detail;
        for (size_t i = 0; i < top.size() && i < 4; ++i) {
            const Group& g = *g_groups[top[i].second];
            char item[96];
            std::snprintf(item, sizeof item, "%s\"%s\" %llu (%.0f ms)", i ? ", " : "; most in ", g.name.c_str(),
                          (unsigned long long)(g.compiled.load() - group_reported[top[i].second].first), top[i].first / 1e6);
            detail += item;
        }
        uint64_t used = 0;
        for (size_t gi = 0; gi < groups; ++gi) used += g_groups[gi]->ahead_used.load(std::memory_order_relaxed);
        if (std::getenv("AXRB_DIRECT_JIT_REPORT"))
            for (size_t gi = 0; gi < groups; ++gi) {
                const Group& g = *g_groups[gi];
                if (g.compiled.load() || g.ahead.load())
                    LOGI("jit", "  \"%s\": %llu translated while running, %llu ahead (%llu of them executed)", g.name.c_str(),
                         (unsigned long long)g.compiled.load(), (unsigned long long)g.ahead.load(), (unsigned long long)g.ahead_used.load());
            }
        LOGI("jit", "last %d s: %llu blocks translated while running (%.0f ms), %llu ahead of execution (%llu executed in all); %.0f MiB of code for %llu threads, %llu cache resets%s",
             seconds, (unsigned long long)(t.compiled - reported.compiled), (t.compile_ns - reported.compile_ns) / 1e6,
             (unsigned long long)(t.precompiled - reported.precompiled), (unsigned long long)used, t.code_bytes / 1048576.0, (unsigned long long)t.threads,
             (unsigned long long)t.cache_clears, detail.c_str());
    }
    reported = t;
    for (size_t gi = 0; gi < groups; ++gi) group_reported[gi] = {g_groups[gi]->compiled.load(), g_groups[gi]->compile_ns.load()};
}

// Further translator threads only compile.
void helper_main() {
    os::set_this_thread_name("AXRB translator");
    os::this_thread_is_background();
    for (;;)
        if (!visit_cpu(has_work, visit)) os::sleep_ms(2);
}

void translator_main(int helpers) {
    os::set_this_thread_name("AXRB translator");
    os::this_thread_is_background();
    if (!g_profile_path.empty()) open_profile();
    for (int i = 0; i < helpers; ++i) std::thread(helper_main).detach();
    JitTotals reported{};
    std::array<std::pair<uint64_t, uint64_t>, kMaxGroups> group_reported{};  // compiled, ns
    // AXRB_DIRECT_JIT_REPORT=<seconds> reports more often (default 30).
    const char* every = std::getenv("AXRB_DIRECT_JIT_REPORT");
    const int report_seconds = every && std::atoi(every) > 0 ? std::atoi(every) : 30;
    // Games end without notice (the process is terminated): record often.
    auto next_ranges = Clock::now(), next_record = Clock::now() + std::chrono::seconds(1),
         next_report = Clock::now() + std::chrono::seconds(report_seconds);
    for (;;) {
        const auto now = Clock::now();
        if (now >= next_ranges) {
            refresh_ranges();
            next_ranges = now + std::chrono::milliseconds(500);
        }
        drain_events();
        if (now >= next_record) {
            record_profile();
            next_record = now + std::chrono::seconds(2);
        }
        if (g_ranges_changed) {
            g_ranges_changed = false;
            resolve_pending();
        }
        if (now >= next_report) {
            report(report_seconds, reported, group_reported);
            next_report = now + std::chrono::seconds(report_seconds);
        }
        // Work for up to 20 ms, then look at the libraries and the profile again.
        const auto until = Clock::now() + std::chrono::milliseconds(20);
        bool worked = false;
        while (Clock::now() < until && visit_cpu(has_work, visit)) worked = true;
        if (!worked) os::sleep_ms(2);
    }
}

}  // namespace

void warm_start(const std::wstring& profile, const WarmOptions& options) {
    const char* setting = std::getenv("AXRB_DIRECT_JIT_WARM");
    if (setting && setting[0] == '0') return;
    g_settled_only = options.settled_code_only;
    // Each translator has its own profile: Dynarmic's blocks are keyed by FPCR
    // mode as well, and the two end their blocks at different instructions.
    const char* translator = std::getenv("AXRB_DIRECT_TRANSLATOR");
    const bool digitalis = translator && !std::strcmp(translator, "digitalis");
    g_profile_path = profile;
    if (digitalis && !profile.empty()) {
        const size_t dot = profile.rfind(L'.');
        g_profile_path = profile.substr(0, dot) + L".digitalis" + (dot == std::wstring::npos ? L"" : profile.substr(dot));
    }
    g_enabled.store(true, std::memory_order_release);
    // Below normal priority, they use cores the game leaves idle: one per four
    // logical processors, up to three (AXRB_DIRECT_JIT_THREADS=n for tests).
    const unsigned cores = std::thread::hardware_concurrency();
    int threads = static_cast<int>(std::clamp(cores / 4, 1u, 3u));
    if (const char* count = std::getenv("AXRB_DIRECT_JIT_THREADS")) threads = std::max(1, std::atoi(count));
    std::thread(translator_main, threads - 1).detach();
}

// The thread only queues the block: the translator thread does the rest, so
// that a thread that compiles never waits for a group's lock.
static void queue_event(GuestThread& thread, uint64_t pc, uint32_t fpcr, bool ran_ahead_block) {
    std::lock_guard<std::mutex> held(thread.jit_events_lock);
    thread.jit_events.push_back({pc, fpcr, static_cast<int16_t>(thread.jit_group.load(std::memory_order_relaxed)), ran_ahead_block});
}

void warm_block_compiled(GuestThread& thread, uint64_t pc, uint32_t fpcr, uint64_t nanoseconds) {
    if (!g_enabled.load(std::memory_order_relaxed)) return;
    Group* group = thread_group(thread);
    if (!group) return;
    group->compiled.fetch_add(1, std::memory_order_relaxed);
    group->compile_ns.fetch_add(nanoseconds, std::memory_order_relaxed);
    queue_event(thread, pc, fpcr, false);
}

void warm_block_used(GuestThread& thread, uint64_t pc, uint32_t fpcr) {
    if (!g_enabled.load(std::memory_order_relaxed)) return;
    Group* group = thread_group(thread);
    if (!group) return;
    group->ahead_used.fetch_add(1, std::memory_order_relaxed);
    queue_event(thread, pc, fpcr, true);
}

}  // namespace axrb
