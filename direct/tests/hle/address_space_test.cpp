// Host-side test of memory.cpp: random mmap, munmap, mprotect, mremap, madvise
// and names against a model that keeps everything page by page. Compared are the
// results, what /proc/self/maps says, what mincore says, which pages can be read
// and written, and their content; with neighbouring mappings joined (the HLE
// runtime) and not.
//   axrb-address-space-test [SECONDS [SEED]]
// In the build: the target axrb-address-space-test, the test "address-space".
// Prints ADDRESS_SPACE_PASS, or one line per failed check and a nonzero exit code.

#include "files.h"
#include "linux.h"
#include "memory.h"
#include "platform/faults.h"
#include "platform/pages.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace axrb;
using namespace axrb::linux_abi;

// The parts of an OpenFile that nothing here calls (files.cpp is not in this program).
namespace axrb {
std::atomic<uint64_t> g_syscall_counts[512];
uint64_t WaitQueue::edges(uint32_t) const { return 0; }
int64_t OpenFile::read(GuestThread&, uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::write(GuestThread&, uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::pread(GuestThread&, uint64_t, uint64_t, int64_t) { return -EINVAL_; }
int64_t OpenFile::pwrite(GuestThread&, uint64_t, uint64_t, int64_t) { return -EINVAL_; }
int64_t OpenFile::readv(GuestThread&, const std::vector<kiovec>&) { return -EINVAL_; }
int64_t OpenFile::writev(GuestThread&, const std::vector<kiovec>&) { return -EINVAL_; }
int64_t OpenFile::lseek(int64_t, int) { return -EINVAL_; }
int64_t OpenFile::stat(kstat&) { return -EINVAL_; }
int64_t OpenFile::ioctl(GuestThread&, uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::getdents64(uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::truncate(int64_t) { return -EINVAL_; }
int64_t OpenFile::fallocate(int, int64_t, int64_t) { return -EINVAL_; }
int64_t OpenFile::pread_host(void*, uint64_t, uint64_t) { return -EINVAL_; }
int64_t OpenFile::pwrite_host(const void*, uint64_t, uint64_t) { return -EINVAL_; }
}  // namespace axrb

namespace {

int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++failures <= 20) std::printf("FAIL line %d (seed %llu, step %d): %s\n", __LINE__, (unsigned long long)g_seed, g_step, #condition); \
            std::fflush(stdout); \
        } \
    } while (0)
uint64_t g_seed = 0;
int g_step = 0;

// A file whose page n holds the number id * 1000 + n in every word.
struct TestFile : OpenFile {
    explicit TestFile(uint64_t id) : id(id) {
        path_ = "/data/file";  // both: one was replaced by the other
        inode_ = id;
    }
    int64_t pread_host(void* buf, uint64_t len, uint64_t offset) override {
        for (uint64_t i = 0; i < len / 8; ++i) static_cast<uint64_t*>(buf)[i] = id * 1000 + (offset + i * 8) / kPageSize;
        return static_cast<int64_t>(len);
    }
    bool mappable() const override { return true; }
    uint64_t id;
};

struct Page {
    bool mapped = false;
    uint32_t prot = 0;
    bool shared = false;
    std::shared_ptr<TestFile> file;
    uint64_t offset = 0;
    std::string name;
    uint64_t value = 0;  // of its first word
    uint64_t fresh() const { return file ? file->id * 1000 + offset / kPageSize : 0; }
};

constexpr int kPages = 96;
constexpr uint32_t kProts[] = {PROT_NONE_, PROT_READ_, PROT_READ_ | PROT_WRITE_, PROT_READ_ | PROT_WRITE_, PROT_READ_ | PROT_EXEC_};

struct Run {
    std::mt19937_64 random;
    uint64_t base;
    std::vector<Page> model{kPages};
    std::shared_ptr<TestFile> files[2] = {std::make_shared<TestFile>(1), std::make_shared<TestFile>(2)};
    const bool exact = pages_exact();  // else a neighbour's access may be the wider one

    static bool pages_exact() {
#ifdef _WIN32
        return true;
#else
        return pages::granule() == kPageSize;
#endif
    }
    uint64_t below(uint64_t n) { return random() % n; }
    uint64_t at(int page) const { return base + static_cast<uint64_t>(page) * kPageSize; }

    void map(int first, int count) {
        const uint32_t prot = kProts[below(5)];
        const uint64_t kind = below(6);  // two of private memory, shared memory, a file, named memory
        Page p;
        p.mapped = true, p.prot = prot, p.shared = kind == 2;
        if (kind == 3 || kind == 4) p.file = files[below(2)];
        const uint64_t offset = p.file ? below(8) * kPageSize : 0;
        const std::string name = kind == 5 ? "[anon:some]" : "";
        CHECK(address_space().mmap(at(first), count * kPageSize, prot,
                                   (p.shared ? MAP_SHARED_ : MAP_PRIVATE_) | MAP_FIXED_ | (p.file ? 0 : MAP_ANONYMOUS_), p.file, offset,
                                   name.c_str()) == static_cast<int64_t>(at(first)));
        p.name = p.file ? p.file->guest_path() : name;
        for (int i = 0; i < count; ++i) {
            p.offset = offset + (p.file ? i * kPageSize : 0);
            p.value = p.fresh();
            model[first + i] = p;
        }
    }
    void step() {
        const int first = static_cast<int>(below(kPages)), left = kPages - first;
        const int count = 1 + static_cast<int>(below(below(3) ? std::min(left, 6) : left));
        bool all = true;
        for (int i = first; i < first + count; ++i) all = all && model[i].mapped;
        switch (below(14)) {
            case 0: case 1: map(first, count); break;
            case 2:
                CHECK(address_space().munmap(at(first), count * kPageSize) == 0);
                for (int i = first; i < first + count; ++i) model[i] = {};
                break;
            case 3: {  // one page to another place, perhaps with one behind it
                const int to = static_cast<int>(below(kPages - 1)), size = 1 + static_cast<int>(below(2));
                if (!model[first].prot || (first >= to && first < to + size)) break;
                CHECK(address_space().mremap(at(first), kPageSize, size * kPageSize, MREMAP_MAYMOVE_ | MREMAP_FIXED_, at(to)) ==
                      static_cast<int64_t>(at(to)));
                const Page moved = model[first];
                model[first] = {};
                model[to] = moved;
                if (size == 2) {
                    Page& next = model[to + 1] = moved;
                    if (next.file) next.offset += kPageSize;
                    next.value = next.fresh();
                }
                break;
            }
            case 4:
                CHECK(address_space().madvise(at(first), count * kPageSize, MADV_DONTNEED_) == 0);
                for (int i = first; i < first + count; ++i)
                    if (model[i].mapped && !model[i].shared) model[i].value = model[i].fresh();
                break;
            case 5: {
                const std::string name = below(2) ? "[anon:some]" : "[anon:other]";
                if (!all) break;
                address_space().name_range(at(first), count * kPageSize, name);
                for (int i = first; i < first + count; ++i) model[i].name = name;
                break;
            }
            default: {
                const uint32_t prot = kProts[below(5)];
                const int64_t result = address_space().mprotect(at(first), count * kPageSize - below(2) * 100, prot);
                CHECK(result == (all ? 0 : -ENOMEM_));
                if (all) for (int i = first; i < first + count; ++i) model[i].prot = prot;
            }
        }
        for (int i = 0; i < 6; ++i) use(static_cast<int>(below(kPages)), below(2));
    }
    // Reads or writes the first word as the runtime does for the guest.
    void use(int page, bool write) {
        Page& p = model[page];
        uint64_t value = random();
        if (write) {
            const bool allowed = p.mapped && (p.prot & PROT_WRITE_), done = (allowed || exact) && guest_write(at(page), &value, 8);
            CHECK(done == allowed);
            if (allowed) p.value = value;
        } else {
            const bool allowed = p.mapped && p.prot, done = (allowed || exact) && guest_read(at(page), &value, 8);
            CHECK(done == allowed);
            CHECK(!allowed || value == p.value);
        }
    }
    void check_all() {
        const uint64_t end = base + kPages * kPageSize;
        // /proc/self/maps, page by page.
        std::vector<Page> said(kPages);
        std::istringstream maps(address_space().maps_text());
        uint64_t last = 0;
        for (std::string line; std::getline(maps, line);) {
            unsigned long long a, b, offset, inode;
            char prot[5];
            int name = 0;
            CHECK(std::sscanf(line.c_str(), "%llx-%llx %4s %llx %*s %llu%n", &a, &b, prot, &offset, &inode, &name) == 5);
            CHECK(a >= last && b > a);
            last = b;
            const size_t text = line.find_first_not_of(' ', name);
            for (uint64_t page = std::max<uint64_t>(a, base); page < std::min<uint64_t>(b, end); page += kPageSize) {
                Page& p = said[(page - base) / kPageSize];
                p.mapped = true;
                p.prot = (prot[0] == 'r' ? PROT_READ_ : 0) | (prot[1] == 'w' ? PROT_WRITE_ : 0) | (prot[2] == 'x' ? PROT_EXEC_ : 0);
                p.shared = prot[3] == 's';
                if (inode) p.file = files[inode - 1], p.offset = offset + (page - a);
                p.name = text == std::string::npos ? "" : line.substr(text);
            }
        }
        std::vector<uint8_t> core(kPages, 9);
        CHECK(address_space().mincore(base, kPages * kPageSize, core.data()) == 0);
        for (int i = 0; i < kPages; ++i) CHECK(core[i] == (pages::present(at(i)) ? 1 : 0));
        for (int i = 0; i < kPages; ++i) {
            const Page &a = model[i], &b = said[i];
            CHECK(a.mapped == b.mapped);
            CHECK(a.prot == b.prot && a.shared == b.shared && a.file == b.file && a.offset == b.offset && a.name == b.name);
            CHECK(address_space().check(at(i), 8, PROT_READ_) == (a.mapped && (a.prot & PROT_READ_)));
            CHECK(address_space().any_exec(at(i), kPageSize) == (a.mapped && (a.prot & PROT_EXEC_)));
            use(i, false);
            use(i, true);
        }
    }
};

long lines() {
    const std::string text = address_space().maps_text();
    return static_cast<long>(std::count(text.begin(), text.end(), '\n'));
}

// Changes page by page leave as many mappings as there were, and change what
// lies behind them all at once.
void test_joined(bool join) {
    constexpr uint64_t kSize = 256 * kPageSize;
    const long before = lines();
    const uint64_t a = static_cast<uint64_t>(address_space().mmap(0, kSize, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_, nullptr, 0));
    for (uint64_t at = a; at < a + kSize; at += kPageSize) {
        CHECK(address_space().mprotect(at, kPageSize, PROT_READ_) == 0);
        if (join && at > a && at < a + kSize - kPageSize) CHECK(lines() == before + 3);
        CHECK(address_space().mprotect(at, kPageSize, PROT_READ_ | PROT_WRITE_) == 0);
        if (join) CHECK(lines() == before + 1);
    }
    CHECK(lines() == before + (join ? 1 : 256));
    CHECK(address_space().mprotect(a, kSize, PROT_NONE_) == 0);
    CHECK(!address_space().check(a, 1, PROT_READ_) && !address_space().check(a + kSize - 1, 1, PROT_READ_));
    CHECK(address_space().munmap(a, kSize) == 0);
    CHECK(lines() == before);
}

#ifdef _WIN32
// What protect_if_present relies on: Windows refuses a range with an absent
// page, wherever it is, and changes no other.
void test_refusal(std::mt19937_64& random) {
    constexpr uint64_t kCount = 40;
    const uint64_t a = reinterpret_cast<uint64_t>(VirtualAlloc(nullptr, kCount * kPageSize, MEM_RESERVE, PAGE_NOACCESS));
    const auto state = [&] {
        std::vector<DWORD> all;
        for (uint64_t i = 0; i < kCount; ++i) {
            MEMORY_BASIC_INFORMATION info{};
            VirtualQuery(reinterpret_cast<void*>(a + i * kPageSize), &info, sizeof info);
            all.push_back(info.State == MEM_COMMIT ? info.Protect : 0);
        }
        return all;
    };
    const pages::Access kAccess[] = {pages::Access::None, pages::Access::Read, pages::Access::Write};
    for (int i = 0; i < 400; ++i) {
        const uint64_t absent = i % 3 ? random() % 4 : 0;
        for (uint64_t page = 0; page < kCount; ++page) {
            const uint64_t at = a + page * kPageSize;
            pages::commit(at, at + kPageSize);
            if (random() % 2) std::memset(reinterpret_cast<void*>(at), 1, 8);  // touched or not
            pages::protect(at, at + kPageSize, kAccess[random() % 3]);
        }
        for (uint64_t k = 0; k < absent; ++k) {
            const uint64_t at = a + random() % kCount * kPageSize;
            pages::release(at, at + kPageSize);
        }
        const uint64_t first = random() % kCount, last = first + 1 + random() % (kCount - first);
        const pages::Access access = kAccess[random() % 3];
        std::vector<DWORD> expected = state();
        const bool whole = std::count(expected.begin() + first, expected.begin() + last, 0u) == 0;
        CHECK(pages::protect_if_present(a + first * kPageSize, a + last * kPageSize, access) == whole);
        if (whole) std::fill(expected.begin() + first, expected.begin() + last, pages::host_protection(access));
        CHECK(state() == expected);
    }
    VirtualFree(reinterpret_cast<void*>(a), 0, MEM_RELEASE);
}

LONG CALLBACK first_touch(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    return address_space().handle_fault(record->ExceptionInformation[1], record->ExceptionInformation[0] == 1, false)
               ? EXCEPTION_CONTINUE_EXECUTION
               : EXCEPTION_CONTINUE_SEARCH;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const double seconds = argc > 1 ? std::atof(argv[1]) : 5;
    const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;
#ifdef _WIN32
    AddVectoredExceptionHandler(1, first_touch);
#else
    faults::install([](uint64_t address, bool write) { return address_space().handle_fault(address, write, false); });
#endif
    if (!address_space().init()) return 2;
    test_joined(false);
    address_space().set_join_mappings(true);
    test_joined(true);
#ifdef _WIN32
    std::mt19937_64 random(seed);
    test_refusal(random);
#endif
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    long runs = 0;
    for (; runs < 4 || std::chrono::steady_clock::now() < end; ++runs) {
        g_seed = seed * 1000000 + static_cast<uint64_t>(runs) / 2;  // every sequence both ways
        address_space().set_join_mappings(runs % 2 != 0);
        // In the middle of something mapped, as always in a program.
        constexpr uint64_t kAround = (kPages + 64) * kPageSize;
        const uint64_t around = static_cast<uint64_t>(
            address_space().mmap(0, kAround, PROT_NONE_, MAP_PRIVATE_ | MAP_ANONYMOUS_, nullptr, 0, "[anon:around]"));
        Run run{std::mt19937_64(g_seed), (around + 0x1ffff) & ~0xffffull};
        run.map(0, kPages);
        for (g_step = 0; g_step < 300; ++g_step) {
            run.step();
            if (g_step % 25 == 24) run.check_all();
        }
        CHECK(address_space().munmap(around, kAround) == 0);
    }
    std::printf("%ld sequences of 300 changes\n", runs);
    if (failures) std::printf("%d checks failed\n", failures);
    else std::puts("ADDRESS_SPACE_PASS");
    return failures != 0;
}
