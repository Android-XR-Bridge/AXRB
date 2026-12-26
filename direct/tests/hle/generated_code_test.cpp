// HLE runtime test: code an app generates while it runs, as a JavaScript
// engine or LuaJIT does (src/code_areas.h). An ARM64 shared library built with
// the NDK; run with
//   axrb-direct --hle libaxrb_generated_code_test.so --hle-entry axrb_generated_code_test
// In the build: the tests "generated-code", "generated-code-off" (with
// AXRB_DIRECT_CODE_AREAS=0) and "generated-code-warm" (AXRB_DIRECT_HLE_JIT_WARM=1).
//
// Some threads write, patch and remove random functions in areas that they make
// writable and executable again in many ways; others call them. A function's
// result is compared with that of an interpreter that runs a copy of its words
// kept elsewhere, so a stale translation shows as a wrong result.
// GENERATED_CODE_SECONDS (4), GENERATED_CODE_SEED (1), GENERATED_CODE_THREADS (4).
// It prints the first wrong results and returns the number of failures.

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <vector>

namespace {

std::atomic<int> failures{0};
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++failures <= 20) printf("FAIL %s:%d: %s (errno %d)\n", __FILE__, __LINE__, #condition, errno); \
            fflush(stdout); \
        } \
    } while (0)

long number(const char* name, long value) {
    const char* text = getenv(name);
    return text ? atol(text) : value;
}
double now() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

struct Random {
    uint64_t state;
    uint64_t next() {
        state ^= state << 13, state ^= state >> 7, state ^= state << 17;
        return state * 0x2545F4914F6CDD1Dull;
    }
    uint32_t below(uint64_t n) { return static_cast<uint32_t>((next() >> 20) % n); }
    bool one_in(uint32_t n) { return below(n) == 0; }
};

// Functions have a slot of 64 words: up to 56 instructions, then constants.
// Registers x0-x7 are theirs, x9 chooses the way at far branches, x16 is free.
constexpr int kSlotWords = 64, kCode = 56, kRegisters = 8;
constexpr int kAreas = 4, kSlots = 96;
constexpr size_t kAreaBytes = kSlots * kSlotWords * 4;  // 24 KiB, six pages
static_assert(kAreaBytes % 4096 == 0);

struct Area {
    uint32_t* code = nullptr;          // where it runs
    uint32_t model[kSlots * kSlotWords];  // what is there
    bool present[kSlots];              // a function, not removed
    pthread_rwlock_t gate = PTHREAD_RWLOCK_INITIALIZER;  // nobody runs here while it is written
    std::atomic<int> writers{0};       // at the gate; they go first
} areas[kAreas];
std::atomic<bool> stop{false};
std::atomic<uint64_t> calls{0}, changes{0};
// Held while a part of an area is not mapped, and by whoever maps new memory,
// which would land there.
pthread_mutex_t mappings = PTHREAD_MUTEX_INITIALIZER;

constexpr uint32_t kRet = 0xd65f03c0u, kNop = 0xd503201fu, kBrk = 0xd4200000u;
constexpr uint32_t kReadId = 0xd53807e0u;  // mrs xN, S3_0_C0_C7_7: an unused ID register, 0. Not translated but interpreted.

// --- the interpreter: the instructions below, on the copies --------------------

struct State {
    uint64_t x[32];
    bool n, z, c, v;
};
int64_t signed_bits(uint32_t value, int bits) { return static_cast<int64_t>(static_cast<uint64_t>(value) << (64 - bits)) >> (64 - bits); }

bool holds(const State& s, uint32_t condition) {
    bool r = true;
    switch (condition >> 1) {
        case 0: r = s.z; break;
        case 1: r = s.c; break;
        case 2: r = s.n; break;
        case 3: r = s.v; break;
        case 4: r = s.c && !s.z; break;
        case 5: r = s.n == s.v; break;
        case 6: r = s.n == s.v && !s.z; break;
        default: return true;
    }
    return (condition & 1) ? !r : r;
}
void compare(State& s, uint64_t a, uint64_t b) {
    const uint64_t r = a - b;
    s.n = r >> 63, s.z = r == 0, s.c = a >= b, s.v = ((a ^ b) & (a ^ r)) >> 63;
}

// Runs from (area, index) until the last return. False: not a valid program.
bool interpret(int area, int index, State& s) {
    int back_area = -1, back = 0;  // one level of calls
    s.x[30] = 0;                   // 0: returns to the caller, 1: into the function itself
    for (int steps = 0; steps < 4000; ++steps) {
        if (index < 0 || index >= kSlots * kSlotWords) return false;
        const uint32_t i = areas[area].model[index];
        const uint32_t d = i & 31, n = (i >> 5) & 31, m = (i >> 16) & 31;
        const auto jump = [&](int64_t words) {
            const uint32_t* to = areas[area].code + index + words;
            for (int a = 0; a < kAreas; ++a)
                if (to >= areas[a].code && to < areas[a].code + kSlots * kSlotWords) {
                    area = a, index = static_cast<int>(to - areas[a].code);
                    return true;
                }
            return false;
        };
        const auto put = [&](uint64_t value) { if (d != 31) s.x[d] = value; };
        const auto reg = [&](uint32_t r) { return r == 31 ? 0 : s.x[r]; };
        if (i == kRet) {
            if (back_area < 0) return s.x[30] == 0;
            area = back_area, index = back, back_area = -1;
            continue;
        } else if (i == kNop) {
        } else if ((i & ~31u) == kReadId) put(0);
        else if ((i & 0xffc00000u) == 0x91000000u) put(reg(n) + ((i >> 10) & 0xfff));         // add imm
        else if ((i & 0xffc00000u) == 0xd1000000u) put(reg(n) - ((i >> 10) & 0xfff));           // sub imm
        else if ((i & 0xffc0001fu) == 0xf100001fu) compare(s, reg(n), (i >> 10) & 0xfff);       // cmp imm
        else if ((i & 0xffe0fc1fu) == 0xeb00001fu) compare(s, reg(n), reg(m));                  // cmp
        else if ((i & 0xffe0fc00u) == 0x8b000000u) put(reg(n) + reg(m));
        else if ((i & 0xffe0fc00u) == 0xcb000000u) put(reg(n) - reg(m));
        else if ((i & 0xffe0fc00u) == 0xca000000u) put(reg(n) ^ reg(m));
        else if ((i & 0xffe0fc00u) == 0x8a000000u) put(reg(n) & reg(m));
        else if ((i & 0xffe0fc00u) == 0xaa000000u) put(reg(n) | reg(m));           // and mov
        else if ((i & 0xffe0fc00u) == 0x9b007c00u) put(reg(n) * reg(m));
        else if ((i & 0xffe0fc00u) == 0x9ac02400u) put(reg(n) >> (reg(m) & 63));                // lsrv
        else if ((i & 0xffe00c00u) == 0x9a800000u) put(holds(s, (i >> 12) & 15) ? reg(n) : reg(m));      // csel
        else if ((i & 0xffe00c00u) == 0x9a800400u) put(holds(s, (i >> 12) & 15) ? reg(n) : reg(m) + 1);  // csinc
        else if ((i & 0xffe00000u) == 0xd2800000u) put((i >> 5) & 0xffff);                      // movz
        else if ((i & 0xffe00000u) == 0xf2a00000u) put((reg(d) & ~0xffff0000ull) | (static_cast<uint64_t>((i >> 5) & 0xffff) << 16));  // movk #16
        else if ((i & 0xff000000u) == 0x58000000u) {                                            // ldr literal
            const int at = index + static_cast<int>(signed_bits((i >> 5) & 0x7ffff, 19));
            if (at < 0 || at + 1 >= kSlots * kSlotWords) return false;
            uint64_t value;
            memcpy(&value, &areas[area].model[at], 8);
            put(value);
        } else if ((i & 0xfffffc1fu) == 0xd61f0000u) return false;
        else if ((i & 0x7e000000u) == 0x34000000u && (i >> 31)) {                              // cbz, cbnz
            if ((reg(d) == 0) != ((i >> 24) & 1)) {
                if (!jump(signed_bits((i >> 5) & 0x7ffff, 19))) return false;
                continue;
            }
        } else if ((i & 0xff000010u) == 0x54000000u) {                                          // b.cond
            if (holds(s, i & 15)) {
                if (!jump(signed_bits((i >> 5) & 0x7ffff, 19))) return false;
                continue;
            }
        } else if ((i & 0xfc000000u) == 0x14000000u) {                                          // b
            if (!jump(signed_bits(i & 0x3ffffff, 26))) return false;
            continue;
        } else if ((i & 0xfc000000u) == 0x94000000u) {                                          // bl
            if (back_area >= 0) return false;
            back_area = area, back = index + 1, s.x[30] = 1;
            if (!jump(signed_bits(i & 0x3ffffff, 26))) return false;
            continue;
        } else return false;
        ++index;
    }
    return false;
}

// --- the generator ----------------------------------------------------------------

uint32_t any_register(Random& r) { return r.below(kRegisters); }

uint32_t plain_instruction(Random& r) {
    static const uint32_t kThree[] = {0x8b000000u, 0xcb000000u, 0xca000000u, 0x8a000000u, 0xaa000000u, 0x9b007c00u, 0x9ac02400u};
    const uint32_t d = any_register(r), n = any_register(r) << 5, m = any_register(r) << 16;
    switch (r.below(9)) {
        case 0: return 0x91000000u | r.below(4096) << 10 | n | d;
        case 1: return 0xd1000000u | r.below(4096) << 10 | n | d;
        case 2: return 0xd2800000u | r.below(65536) << 5 | d;
        case 3: return 0xf2a00000u | r.below(65536) << 5 | d;
        case 4: return 0xf100001fu | r.below(4096) << 10 | n;
        case 5: return 0xeb00001fu | m | n;
        case 6: return (r.below(2) ? 0x9a800000u : 0x9a800400u) | m | r.below(14) << 12 | n | d;
        default: return kThree[r.below(7)] | m | n | d;
    }
}
uint32_t imm19(int64_t words) { return (static_cast<uint32_t>(words) & 0x7ffff) << 5; }
uint32_t imm26(int64_t words) { return static_cast<uint32_t>(words) & 0x3ffffff; }

// Words from (area, slot, i) to the start of a function in another slot.
int64_t distance(int area, int slot, int i, int to_area, int to_slot) {
    return (areas[to_area].code + to_slot * kSlotWords) - (areas[area].code + slot * kSlotWords + i);
}

// A slot's kind is fixed by its number, so that calls never nest: the first
// half (leaves) call nothing, the others call leaves of this or a lower area.
bool is_leaf(int slot) { return slot < kSlots / 2; }

void generate(Random& r, int area, int slot, uint32_t* out) {
    const int length = 3 + static_cast<int>(r.below(r.one_in(3) ? kCode - 6 : 12));
    for (int i = 0; i < kSlotWords; ++i) out[i] = i < kCode ? kBrk : static_cast<uint32_t>(r.next());
    int i = 0;
    const bool leaf = is_leaf(slot);
    if (!leaf) out[i++] = 0xaa1e03f0u;  // mov x16, x30
    while (i < length) {
        const int left = length - i;
        switch (r.below(8)) {
            case 0:  // forwards over some
                out[i] = r.below(2) ? 0x54000000u | imm19(1 + r.below(left)) | r.below(14)
                                    : (r.below(2) ? 0xb4000000u : 0xb5000000u) | imm19(1 + r.below(left)) | any_register(r);
                break;
            case 1:
                out[i] = 0x58000000u | imm19(kCode + 2 * r.below((kSlotWords - kCode) / 2) - i) | any_register(r);
                break;
            case 2:
                out[i] = leaf ? plain_instruction(r) : 0x94000000u | imm26(distance(area, slot, i, r.below(area + 1), r.below(kSlots / 2)));
                break;
            case 3:
                // Far: taken only when the caller holds all areas (x9 is 0), but
                // translated, with a look at what is there, whenever this runs.
                if (r.one_in(4) && left >= 3) {
                    for (int n = 0; n < 3; ++n) out[i++] = kReadId | any_register(r);
                    continue;
                }
                out[i] = leaf && r.one_in(2) ? 0xb4000000u | imm19(distance(area, slot, i, r.below(kAreas), r.below(kSlots / 2))) | 9
                                             : plain_instruction(r);
                break;
            default:
                out[i] = plain_instruction(r);
        }
        ++i;
    }
    if (!leaf) out[i++] = 0xaa1003feu;  // mov x30, x16
    if (leaf && r.one_in(4)) out[i] = 0x14000000u | imm26(distance(area, slot, i, r.below(area + 1), r.below(kSlots / 2)));
    else out[i] = kRet;
}

// A small change of a function that leaves it one.
void patch(Random& r, int area, int slot) {
    uint32_t* words = areas[area].model + slot * kSlotWords;
    for (int tries = 0; tries < 8; ++tries) {
        const int i = r.below(kSlotWords);
        const uint32_t old = words[i];
        if (i >= kCode) words[i] ^= 1u << r.below(32);                                              // a constant
        else if ((old & 0xfc000000u) == 0x94000000u)
            words[i] = 0x94000000u | imm26(distance(area, slot, i, r.below(area + 1), r.below(kSlots / 2)));  // a call
        else if ((old & 0xff000010u) == 0x54000000u || old == kBrk || old == kRet || old == 0xaa1e03f0u || old == 0xaa1003feu ||
                 (old & 0xfc000000u) == 0x14000000u || (old & 0x7e000000u) == 0x34000000u)
            continue;
        else if (r.below(2)) words[i] = plain_instruction(r);
        else {  // one bit of a register's number
            const bool target = (old & 31) != 31 && ((old & ~31u) == kReadId || r.below(2));
            words[i] ^= 1u << (target ? r.below(3) : 5 + r.below(3));
        }
        return;
    }
}

// --- the threads --------------------------------------------------------------------

void read_locks(int areas_held) { for (int a = 0; a < areas_held; ++a) pthread_rwlock_rdlock(&areas[a].gate); }
void unlock(int areas_held) { for (int a = areas_held; a-- > 0;) pthread_rwlock_unlock(&areas[a].gate); }

// Calls the function with x0-x7 and x9 set; all of x0-x7 come back.
void call(const uint32_t* function, uint64_t* x, uint64_t way) {
    register uint64_t r0 asm("x0") = x[0], r1 asm("x1") = x[1], r2 asm("x2") = x[2], r3 asm("x3") = x[3];
    register uint64_t r4 asm("x4") = x[4], r5 asm("x5") = x[5], r6 asm("x6") = x[6], r7 asm("x7") = x[7];
    register uint64_t r9 asm("x9") = way;
    register const uint32_t* r10 asm("x10") = function;
    asm volatile("cmp xzr, xzr\n blr x10"
                 : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                 : "r"(r9), "r"(r10)
                 : "x16", "x30", "cc", "memory");
    x[0] = r0, x[1] = r1, x[2] = r2, x[3] = r3, x[4] = r4, x[5] = r5, x[6] = r6, x[7] = r7;
}

void report(int area, int slot, const State& before, const uint64_t* got, const State& expected) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    if (++failures > 5) return;
    pthread_mutex_lock(&lock);
    printf("FAIL area %d slot %d at %p, x9 = %d\n", area, slot, static_cast<void*>(areas[area].code + slot * kSlotWords), static_cast<int>(before.x[9]));
    for (int i = 0; i < kRegisters; ++i)
        printf("  x%d: %016llx -> %016llx, expected %016llx\n", i, static_cast<unsigned long long>(before.x[i]),
               static_cast<unsigned long long>(got[i]), static_cast<unsigned long long>(expected.x[i]));
    const bool same = memcmp(areas[area].code + slot * kSlotWords, areas[area].model + slot * kSlotWords, kSlotWords * 4) == 0;
    printf("  the words in memory are %s\n", same ? "as expected" : "NOT as expected");
    fflush(stdout);
    pthread_mutex_unlock(&lock);
}

void call_some(Random& r, int count) {
    // Mostly without the higher areas, which are written meanwhile.
    const bool far = r.one_in(4);
    const int area = r.below(kAreas), held = far ? kAreas : area + 1;
    for (int a = 0; a < held; ++a)
        if (areas[a].writers && !r.one_in(16)) {
            sched_yield();
            return;
        }
    read_locks(held);
    for (int i = 0; i < count; ++i) {
        // Again and again the same few, so that they have been translated.
        const int slot = (r.below(2) ? 0 : kSlots / 2) + r.below(r.one_in(4) ? kSlots / 2 : 12);
        if (!areas[area].present[slot]) continue;
        State s{};
        for (int k = 0; k < kRegisters; ++k) s.x[k] = r.one_in(3) ? r.below(4) : r.next();
        s.x[9] = far ? r.below(2) : 1;
        s.z = s.c = true;  // cmp xzr, xzr
        const State before = s;
        if (!interpret(area, slot * kSlotWords, s)) continue;  // runs into a removed function
        uint64_t got[kRegisters];
        memcpy(got, before.x, sizeof got);
        call(areas[area].code + slot * kSlotWords, got, before.x[9]);
        calls.fetch_add(1, std::memory_order_relaxed);
        if (memcmp(got, s.x, sizeof got) != 0) report(area, slot, before, got, s);
    }
    unlock(held);
}

void* run_calls(void* seed) {
    Random r{reinterpret_cast<uint64_t>(seed) * 0x9e3779b97f4a7c15ull | 1};
    for (int i = 0, life = 100 + r.below(3000); i < life && !stop; ++i) call_some(r, 1 + r.below(40));
    return nullptr;
}
// Threads that end and are replaced: a new one has translated nothing.
void* keep_calling(void* seed) {
    for (uint64_t i = 1; !stop; ++i) {
        pthread_t thread;
        pthread_mutex_lock(&mappings);
        CHECK(pthread_create(&thread, nullptr, run_calls, reinterpret_cast<void*>(reinterpret_cast<uint64_t>(seed) * 1000 + i)) == 0);
        pthread_mutex_unlock(&mappings);
        pthread_join(thread, nullptr);
    }
    return nullptr;
}

void flush(void* from, size_t bytes) { __builtin___clear_cache(static_cast<char*>(from), static_cast<char*>(from) + bytes); }

// Copies [first, last) words of the model to the area, by the app's own stores,
// by libc's memcpy or by the kernel (read).
void store(Random& r, Area& area, int first, int last, int pipe_in, int pipe_out) {
    const size_t bytes = static_cast<size_t>(last - first) * 4;
    switch (r.below(4)) {
        case 0:
            memcpy(area.code + first, area.model + first, bytes);
            break;
        case 1:
            if (bytes <= 4096) {
                CHECK(write(pipe_out, area.model + first, bytes) == static_cast<ssize_t>(bytes));
                CHECK(read(pipe_in, area.code + first, bytes) == static_cast<ssize_t>(bytes));
                break;
            }
            [[fallthrough]];
        default:
            for (int i = first; i < last; ++i) {
                // Something else in between, for whoever looks now.
                if (r.one_in(16)) *const_cast<volatile uint32_t*>(area.code + i) = plain_instruction(r);
                *const_cast<volatile uint32_t*>(area.code + i) = area.model[i];
            }
    }
}

void change_area(Random& r, int index, int pipe_in, int pipe_out) {
    constexpr int RW = PROT_READ | PROT_WRITE, RX = PROT_READ | PROT_EXEC;
    Area& area = areas[index];
    ++area.writers;
    pthread_rwlock_wrlock(&area.gate);
    --area.writers;
    changes.fetch_add(1, std::memory_order_relaxed);
    // What becomes writable: the whole area, or the pages of a few functions.
    int first_slot = 0, slots = kSlots;
    if (r.one_in(3)) first_slot = r.below(6) * 16, slots = 16 * (1 + r.below((kSlots - first_slot) / 16));
    uint32_t* const from = area.code + first_slot * kSlotWords;
    const size_t bytes = static_cast<size_t>(slots) * kSlotWords * 4;
    const int first = first_slot * kSlotWords, last = first + slots * kSlotWords;
    const bool both = r.one_in(12);
    bool all = false;  // everything has to be written
    const uint32_t way = r.below(24);
    if (way < 2 && r.one_in(2)) CHECK(mprotect(from, bytes, RW) == 0);
    switch (way) {
        case 0:  // another mapping in its place
            CHECK(mmap(from, bytes, both ? RW | PROT_EXEC : RW, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == from);
            all = true;
            break;
        case 1:
            pthread_mutex_lock(&mappings);
            CHECK(munmap(from, bytes) == 0);
            CHECK(mmap(from, bytes, RW, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == from);
            pthread_mutex_unlock(&mappings);
            all = true;
            break;
        case 2: {  // somewhere else and back
            pthread_mutex_lock(&mappings);
            // Page by page: mremap takes one mapping, and changes of parts leave several.
            char* const away = static_cast<char*>(mmap(nullptr, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
            char* const here = reinterpret_cast<char*>(from);
            CHECK(away != MAP_FAILED);
            for (size_t at = 0; at < bytes; at += 4096)
                CHECK(mremap(here + at, 4096, 4096, MREMAP_MAYMOVE | MREMAP_FIXED, away + at) == away + at);
            for (size_t at = 0; at < bytes; at += 4096)
                CHECK(mremap(away + at, 4096, 4096, MREMAP_MAYMOVE | MREMAP_FIXED, here + at) == here + at);
            pthread_mutex_unlock(&mappings);
            CHECK(mprotect(from, bytes, RW) == 0);
            break;
        }
        case 3:  // given back: zeros
            CHECK(mprotect(from, bytes, RW) == 0);
            CHECK(madvise(from, bytes, MADV_DONTNEED) == 0);
            all = true;
            break;
        case 4:  // without libc
            CHECK(syscall(SYS_mprotect, from, bytes, RW) == 0);
            break;
        default:
            CHECK(mprotect(from, bytes, both ? RW | PROT_EXEC : RW) == 0);
    }
    const auto write_slot = [&](int slot) { store(r, area, slot * kSlotWords, (slot + 1) * kSlotWords, pipe_in, pipe_out); };
    for (int n = r.below(5); n-- > 0;) {
        const int slot = first_slot + r.below(r.one_in(2) ? slots : (slots < 12 ? slots : 12));
        uint32_t* const model = area.model + slot * kSlotWords;
        switch (r.below(8)) {
            case 0:  // removed
                for (int i = 0; i < kSlotWords; ++i) model[i] = kBrk;
                area.present[slot] = false;
                break;
            case 1: case 2: case 3:
                generate(r, index, slot, model);
                area.present[slot] = true;
                break;
            case 4: {  // changed and changed back
                uint32_t kept[kSlotWords];
                memcpy(kept, model, sizeof kept);
                generate(r, index, slot, model);
                write_slot(slot);
                memcpy(model, kept, sizeof kept);
                break;
            }
            default:
                if (area.present[slot]) patch(r, index, slot);
        }
        write_slot(slot);
    }
    if (all) store(r, area, first, last, pipe_in, pipe_out);
    // Areas need no flush where the protection changes: Linux sees to it.
    if (both || r.one_in(2)) flush(from, bytes);
    if (!both) {
        if (r.one_in(8)) CHECK(mprotect(from, bytes, r.below(2) ? PROT_NONE : PROT_READ) == 0);
        if (r.one_in(8) && slots > 16) {  // in two parts
            CHECK(mprotect(from + 16 * kSlotWords, bytes - 4096, RX) == 0);
            CHECK(mprotect(from, 4096, RX) == 0);
        } else if (r.one_in(12)) {
            CHECK(syscall(SYS_mprotect, from, bytes, RX) == 0);
        } else {
            CHECK(mprotect(from, bytes, RX) == 0);
        }
        if (r.one_in(4)) flush(from, bytes);
    }
    CHECK(memcmp(area.code, area.model, kAreaBytes) == 0);  // the mappings themselves
    pthread_rwlock_unlock(&area.gate);
}

void* run_changes(void* seed) {
    Random r{reinterpret_cast<uint64_t>(seed) * 0xd1342543de82ef95ull | 1};
    int ends[2];
    CHECK(pipe(ends) == 0);
    while (!stop) {
        change_area(r, r.below(kAreas), ends[0], ends[1]);
        if (r.one_in(8)) usleep(200);
        // As an engine does: what it made, it calls.
        call_some(r, 4);
    }
    close(ends[0]), close(ends[1]);
    return nullptr;
}

}  // namespace

extern "C" int axrb_generated_code_test(int, char**) {
    const double seconds = static_cast<double>(number("GENERATED_CODE_SECONDS", 4));
    const uint64_t seed = static_cast<uint64_t>(number("GENERATED_CODE_SEED", 1));
    const int callers = static_cast<int>(number("GENERATED_CODE_THREADS", 4));
    Random r{seed * 0x9e3779b97f4a7c15ull | 1};
    // Side by side, so that calls and branches reach every area.
    char* base = static_cast<char*>(mmap(nullptr, kAreas * (kAreaBytes + 4096), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(base != MAP_FAILED);
    for (int a = 0; a < kAreas; ++a) areas[a].code = reinterpret_cast<uint32_t*>(base + a * (kAreaBytes + 4096));
    for (int a = 0; a < kAreas; ++a) {
        for (int slot = 0; slot < kSlots; ++slot) generate(r, a, slot, areas[a].model + slot * kSlotWords), areas[a].present[slot] = true;
        CHECK(mprotect(areas[a].code, kAreaBytes, PROT_READ | PROT_WRITE) == 0);
        memcpy(areas[a].code, areas[a].model, kAreaBytes);
        CHECK(mprotect(areas[a].code, kAreaBytes, PROT_READ | PROT_EXEC) == 0);
        flush(areas[a].code, kAreaBytes);
    }
    const double end = now() + seconds;
    std::vector<pthread_t> threads(callers + 2);
    for (int i = 0; i < callers + 2; ++i)
        CHECK(pthread_create(&threads[i], nullptr, i < callers ? keep_calling : run_changes, reinterpret_cast<void*>(seed * 100 + i)) == 0);
    while (now() < end) usleep(20000);
    stop = true;
    for (pthread_t thread : threads) pthread_join(thread, nullptr);
    CHECK(changes > 0 && calls > 0);
    printf("generated code test: %llu changes, %llu calls\n", static_cast<unsigned long long>(changes), static_cast<unsigned long long>(calls));
    printf("generated code test: %d failures\n", failures.load());
    fflush(stdout);
    return failures ? 1 : 0;
}
