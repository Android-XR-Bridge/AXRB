// Host-side test of mremap and madvise (memory.cpp) on ranges that are not
// exactly one mapping, or whose pages cannot be read: random calls against a
// model page by page of what Linux does.
//   axrb-remap-test [SECONDS [SEED]]
//   axrb-remap-test --system [SECONDS [SEED]]   the model against Linux itself
// In the build: the target axrb-remap-test, the test "remap".
// Prints REMAP_PASS, or one line per failed check and a nonzero exit code.

#include "files.h"
#include "linux.h"
#include "memory.h"
#include "platform/faults.h"
#include "platform/pages.h"

#ifdef __linux__
#include <errno.h>
#include <sys/mman.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

using namespace axrb;
using namespace axrb::linux_abi;

// The parts of an OpenFile that nothing here calls (files.cpp is not in this program).
namespace axrb {
std::atomic<uint64_t> g_syscall_counts[512];
int64_t OpenFile::pread_host(void*, uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::pwrite_host(const void*, uint64_t, uint64_t) { return -EINVAL_; }
}  // namespace axrb

namespace {

int failures = 0;
uint64_t g_seed = 0;
int g_step = 0;
bool g_system = false;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++failures <= 20) std::printf("FAIL line %d (seed %llu, step %d): %s\n", __LINE__, (unsigned long long)g_seed, g_step, #condition); \
            std::fflush(stdout); \
        } \
    } while (0)

constexpr uint32_t R = PROT_READ_, RW = PROT_READ_ | PROT_WRITE_, NONE = PROT_NONE_;
constexpr uint64_t kPages = 48;  // of the range everything happens in

// The calls: those of the runtime, or this system's own.
int64_t map(uint64_t at, uint64_t bytes, uint32_t prot, uint32_t flags) {
#ifdef __linux__
    if (g_system) {
        void* got = mmap(reinterpret_cast<void*>(at), bytes, static_cast<int>(prot), static_cast<int>(flags), -1, 0);
        return got == MAP_FAILED ? -errno : reinterpret_cast<int64_t>(got);
    }
#endif
    return address_space().mmap(at, bytes, prot, flags, nullptr, 0);
}
int64_t unmap(uint64_t at, uint64_t bytes) {
#ifdef __linux__
    if (g_system) return munmap(reinterpret_cast<void*>(at), bytes) ? -errno : 0;
#endif
    return address_space().munmap(at, bytes);
}
int64_t protect(uint64_t at, uint64_t bytes, uint32_t prot) {
#ifdef __linux__
    if (g_system) return mprotect(reinterpret_cast<void*>(at), bytes, static_cast<int>(prot)) ? -errno : 0;
#endif
    return address_space().mprotect(at, bytes, prot);
}
int64_t discard(uint64_t at, uint64_t bytes) {
#ifdef __linux__
    if (g_system) return madvise(reinterpret_cast<void*>(at), bytes, MADV_DONTNEED_) ? -errno : 0;
#endif
    return address_space().madvise(at, bytes, MADV_DONTNEED_);
}
int64_t remap(uint64_t at, uint64_t bytes, uint64_t wanted, uint32_t flags, uint64_t to) {
#ifdef __linux__
    if (g_system) {
        void* got = mremap(reinterpret_cast<void*>(at), bytes, wanted, static_cast<int>(flags), reinterpret_cast<void*>(to));
        return got == MAP_FAILED ? -errno : reinterpret_cast<int64_t>(got);
    }
#endif
    return address_space().mremap(at, bytes, wanted, flags, to);
}

// Whether a page has the protection it was given, and not that of a neighbour on
// the same host page as well (Apple Silicon).
bool exact() {
#ifndef _WIN32
    if (!g_system) return pages::granule() == kPageSize;
#endif
    return true;
}

// Linux does not join all neighbours that differ in nothing: two that got pages
// while something else lay between them stay two. It says so here.
bool several([[maybe_unused]] uint64_t at, [[maybe_unused]] uint64_t bytes) {
    int found = 0;
#ifdef __linux__
    std::FILE* maps = std::fopen("/proc/self/maps", "r");
    unsigned long long from, to;
    for (char line[512]; maps && std::fgets(line, sizeof line, maps);)
        if (std::sscanf(line, "%llx-%llx", &from, &to) == 2 && from < at + bytes && at < to) ++found;
    if (maps) std::fclose(maps);
#endif
    return found > 1;
}

struct Page {
    bool mapped = false;
    uint32_t prot = NONE;
    uint64_t value = 0;  // what is in it
    int call = 0;        // the mmap() it comes from, and which page of that: Linux
    uint64_t index = 0;  // joins only what was made or could have been made together
};

struct Model {
    explicit Model(uint64_t seed) : random(seed) {
        // One more page at either end, which stays unmapped.
        const int64_t got = map(0, (kPages + 2) * kPageSize, NONE, MAP_PRIVATE_ | MAP_ANONYMOUS_);
        CHECK(got > 0);
        CHECK(unmap(static_cast<uint64_t>(got), (kPages + 2) * kPageSize) == 0);
        base = static_cast<uint64_t>(got) + kPageSize;
        pages.resize(kPages);
    }
    ~Model() { unmap(base, kPages * kPageSize); }

    uint64_t pick(uint64_t n) { return random() % n; }
    uint64_t address(uint64_t page) const { return base + page * kPageSize; }
    void check(uint64_t at, const Page& p) {
        uint64_t got = 0;
        const bool readable = p.mapped && p.prot != NONE;
        if (readable || exact()) CHECK(faults::copy(&got, reinterpret_cast<void*>(at + 128), 8) == readable);
        if (readable) CHECK(got == p.value);
        const uint64_t same = p.value;
        if (readable && !(p.prot & PROT_WRITE_) && exact()) CHECK(!faults::copy(reinterpret_cast<void*>(at + 128), &same, 8));
    }

    void write(uint64_t n) {
        Page& p = pages[n];
        if (!p.mapped || !(p.prot & PROT_WRITE_)) return;
        p.value = random();
        CHECK(faults::copy(reinterpret_cast<void*>(address(n) + 128), &p.value, 8));
    }

    // Whether [first, last) is one mapping to Linux: 1 yes, 0 no, -1 it depends
    // on what else it once was.
    int one(uint64_t first, uint64_t last) const {
        int answer = 1;
        for (uint64_t n = first; n < last; ++n) {
            if (!pages[n].mapped || pages[n].prot != pages[first].prot) return 0;
            if (pages[n].call != pages[first].call || pages[n].index != pages[first].index + (n - first)) answer = -1;
        }
        return answer;
    }

    void move(uint64_t first, uint64_t count) {
        const uint64_t wanted = 1 + pick(count + 8);
        const bool fixed = pick(3) == 0, may_move = fixed || pick(4);
        const uint32_t flags = (may_move ? MREMAP_MAYMOVE_ : 0u) | (fixed ? MREMAP_FIXED_ : 0u);
        const uint64_t to = fixed ? pick(kPages) : 0;
        if ((fixed ? to : first) + wanted > kPages) return;
        const auto call = [&] { return remap(address(first), count * kPageSize, wanted * kPageSize, flags, address(to)); };
        if (fixed && to < first + count && first < to + wanted) {
            CHECK(call() == -EINVAL_);
            return;
        }
        if (!pages[first].mapped) {
            CHECK(call() == -EFAULT_);
            return;
        }
        if (!fixed && wanted <= count) {  // it only unmaps
            CHECK(call() == static_cast<int64_t>(address(first)));
            for (uint64_t n = first + wanted; n < first + count; ++n) pages[n] = Page{};
            return;
        }
        const int whole = one(first, first + count);
        // The model does not know; or it differs between kernels: newer ones
        // than Android's move several mappings if their size stays the same.
        if (g_system && (whole < 0 || (!whole && fixed))) return;
        if (!whole) {
            CHECK(call() == -EFAULT_);
            return;
        }
        std::vector<Page> moved(pages.begin() + static_cast<ptrdiff_t>(first), pages.begin() + static_cast<ptrdiff_t>(first + count));
        moved.resize(wanted, Page{true, moved[0].prot});
        ++calls;
        for (uint64_t i = 0; i < wanted; ++i) moved[i].call = calls, moved[i].index = i;
        bool room = !fixed;  // to grow where it is
        for (uint64_t n = first + count; n < first + wanted && room; ++n) room = !pages[n].mapped;
        const int64_t got = call();
        if (g_system && got == -EFAULT_ && several(address(first), count * kPageSize)) {
            if (!fixed) return;
            CHECK(unmap(address(to), wanted * kPageSize) == 0);  // some kernels have done so
            for (uint64_t n = to; n < to + wanted; ++n) pages[n] = Page{};
            return;
        }
        if (!may_move && !room) {
            CHECK(got == -ENOMEM_);
            return;
        }
        CHECK(got > 0 && (!room || got == static_cast<int64_t>(address(first))) && (!fixed || got == static_cast<int64_t>(address(to))));
        if (got <= 0) return;
        for (uint64_t n = first; n < first + count; ++n) pages[n] = Page{};
        const uint64_t now = static_cast<uint64_t>(got);
        for (uint64_t i = 0; i < wanted; ++i) check(now + i * kPageSize, moved[i]);
        if (now >= base && now + wanted * kPageSize <= address(kPages)) {
            std::copy(moved.begin(), moved.end(), pages.begin() + static_cast<ptrdiff_t>((now - base) / kPageSize));
            return;
        }
        // Elsewhere: what could not be read has its content as well.
        CHECK(protect(now, wanted * kPageSize, RW) == 0);
        for (Page& p : moved) p.prot = RW;
        for (uint64_t i = 0; i < wanted; ++i) check(now + i * kPageSize, moved[i]);
        CHECK(unmap(now, wanted * kPageSize) == 0);
    }

    void step() {
        const uint64_t first = pick(kPages), count = std::min(kPages - first, 1 + pick(pick(4) ? 6 : 40)), last = first + count;
        const uint32_t prots[] = {NONE, R, RW, RW, RW};
        const uint32_t prot = prots[pick(5)];
        switch (pick(9)) {
            case 0: case 1:
                CHECK(map(address(first), count * kPageSize, prot, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_FIXED_) == static_cast<int64_t>(address(first)));
                ++calls;
                for (uint64_t n = first; n < last; ++n) pages[n] = Page{true, prot, 0, calls, n - first};
                break;
            case 2:
                CHECK(unmap(address(first), count * kPageSize) == 0);
                for (uint64_t n = first; n < last; ++n) pages[n] = Page{};
                break;
            case 3: {
                bool mapped = true;
                for (uint64_t n = first; n < last; ++n) mapped = mapped && pages[n].mapped;
                if (!mapped) break;
                CHECK(protect(address(first), count * kPageSize, prot) == 0);
                for (uint64_t n = first; n < last; ++n) pages[n].prot = prot;
                break;
            }
            case 4: case 5: {
                bool mapped = true;
                for (uint64_t n = first; n < last; ++n) mapped = mapped && pages[n].mapped;
                CHECK(discard(address(first), count * kPageSize) == (mapped ? 0 : -ENOMEM_));
                for (uint64_t n = first; n < last; ++n) pages[n].value = 0;
                break;
            }
            default: move(first, count);
        }
        for (int i = 0; i < 8; ++i) write(pick(kPages));
        for (int i = 0; i < 4; ++i) {
            const uint64_t n = pick(kPages);
            check(address(n), pages[n]);
        }
    }

    void finish() {
        for (uint64_t n = 0; n < kPages; ++n) check(address(n), pages[n]);
        for (uint64_t n = 0; n < kPages; ++n) {
            if (!pages[n].mapped) continue;
            CHECK(protect(address(n), kPageSize, RW) == 0);
            pages[n].prot = RW;
            check(address(n), pages[n]);
        }
    }

    std::mt19937_64 random;
    uint64_t base = 0;
    int calls = 0;
    std::vector<Page> pages;
};

#ifdef _WIN32
LONG CALLBACK on_fault(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& r = *info->ExceptionRecord;
    if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r.NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    return address_space().handle_fault(r.ExceptionInformation[1], r.ExceptionInformation[0] == 1, false) ? EXCEPTION_CONTINUE_EXECUTION
                                                                                                        : EXCEPTION_CONTINUE_SEARCH;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "--system")) {
#ifdef __linux__
        g_system = true;
        --argc, ++argv;
#else
        std::printf("FAIL: --system needs Linux\n");
        return 1;
#endif
    }
    const double seconds = argc > 1 ? std::atof(argv[1]) : 5;
    const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
    if (!address_space().init()) return 1;
    address_space().set_linux_ranges(!std::getenv("REMAP_OLD_WAY"));  // to see it fail
#ifdef _WIN32
    SetErrorMode(SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(1, on_fault);
#else
    faults::install([](uint64_t address, bool write) { return address_space().handle_fault(address, write, false); });
#endif
    const auto start = std::chrono::steady_clock::now();
    int sequences = 0;
    for (; std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < seconds && failures == 0; ++sequences) {
        g_seed = seed * 1000000 + static_cast<uint64_t>(sequences);
        Model model(g_seed);
        for (g_step = 0; g_step < 200 && failures == 0; ++g_step) model.step();
        model.finish();
    }
    std::printf("%d sequences of 200 calls, %d failures\n", sequences, failures);
    if (failures) return 1;
    std::printf("REMAP_PASS\n");
    return 0;
}
