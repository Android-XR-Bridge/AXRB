// Host-side test of the first touch of file mappings (memory.cpp) by several
// threads at once: a page must appear with its content. Threads read a mapping
// that nobody has touched, checking every word, or write to words of their own
// of it, none of which may be lost; also after madvise(MADV_DONTNEED), after
// PROT_NONE, and where a mapping took the place of another or was moved there.
//   axrb-first-touch-test [SECONDS [SEED [KIND]]]
//   axrb-first-touch-test --time MIB THREADS [ROUNDS]
// In the build: the target axrb-first-touch-test, the test "first-touch".
// Prints FIRST_TOUCH_PASS, or one line per failed check and a nonzero exit code.

#include "files.h"
#include "linux.h"
#include "memory.h"
#include "platform/faults.h"
#include "platform/pages.h"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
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

constexpr uint32_t R = PROT_READ_, RW = PROT_READ_ | PROT_WRITE_, NONE = PROT_NONE_;
constexpr uint64_t kWords = kPageSize / 8;

struct Descriptor : OpenFile {
    Descriptor(os::File file, bool writable) : file(file) {
        status_flags = writable ? O_RDWR_ : O_RDONLY_;
        path_ = "/data/file";
    }
    ~Descriptor() override { os::file_close(file); }
    int64_t pread_host(void* buf, uint64_t len, uint64_t offset) override { return os::file_read(file, buf, len, offset); }
    int64_t pwrite_host(const void* buf, uint64_t len, uint64_t offset) override { return os::file_write(file, buf, len, offset); }
    bool mappable() const override { return true; }
    os::File host_file() const override { return file; }
    os::File file;
};

// What word `n` of the file holds; never 0.
uint64_t word(uint64_t n) { return (n + 1) * 0x9e3779b97f4a7c15ull | 1; }

struct TestFile {
    explicit TestFile(uint64_t bytes) : bytes(bytes) {
        path = os::temporary_directory() + L"axrb-first-touch-test-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count());
        os::OpenHow how;
        how.read = how.write = how.create = true;
        os::File file = os::kNoFile;
        if (os::file_open(path, how, file) != 0) std::printf("FAIL: no file for the test\n"), std::exit(1);
        std::vector<uint64_t> data(1 << 17);
        for (uint64_t at = 0; at < bytes; at += data.size() * 8) {
            for (uint64_t i = 0; i < data.size(); ++i) data[i] = word(at / 8 + i);
            if (os::file_write(file, data.data(), std::min<uint64_t>(data.size() * 8, bytes - at), at) <= 0)
                std::printf("FAIL: the test's file cannot be written\n"), std::exit(1);
        }
        writable = std::make_shared<Descriptor>(file, true);
        os::OpenHow read;
        read.read = true;
        if (os::file_open(path, read, file) != 0) std::printf("FAIL: no file for the test\n"), std::exit(1);
        readable = std::make_shared<Descriptor>(file, false);
    }
    ~TestFile() {
        writable.reset(), readable.reset();
        os::remove_file(path);
    }
    std::wstring path;
    uint64_t bytes;
    std::shared_ptr<Descriptor> writable, readable;
};

std::atomic<uint64_t> wrong{0}, lost{0};

enum Kind { kSharedRead, kPrivateRead, kSharedWrite, kPrivateWrite, kDiscarded, kOpened, kReplaced, kMoved, kKinds };
const char* const kNames[] = {"shared, read", "private, read", "shared, written", "private, written", "after MADV_DONTNEED", "after PROT_NONE", "mapped over another", "moved over another"};

// One round: `pages` pages from `offset` of the file, touched by all threads at once.
void round_of(Kind kind, TestFile& file, uint64_t offset, uint64_t pages, int threads, uint64_t seed) {
    AddressSpace& space = address_space();
    const uint64_t bytes = pages * kPageSize;
    const bool writes = kind == kSharedWrite || kind == kPrivateWrite;
    const uint32_t shared = kind == kSharedRead || kind == kSharedWrite ? MAP_SHARED_ : MAP_PRIVATE_;
    const uint32_t prot = kind == kSharedRead || kind == kPrivateRead ? R : RW;
    const auto map = [&](uint64_t at, uint32_t p, uint32_t flags) {
        const int64_t got = space.mmap(at, bytes, p, flags, file.writable, offset);
        if (got <= 0) std::printf("FAIL: mmap\n"), std::exit(1);
        return static_cast<uint64_t>(got);
    };
    uint64_t base = map(0, kind == kOpened ? NONE : prot, shared);
    if (kind == kDiscarded) space.madvise(base, bytes, MADV_DONTNEED_);
    if (kind == kOpened) space.mprotect(base, bytes, prot);
    const uint64_t other = kind == kMoved ? map(0, prot, shared) : 0;
    if (kind == kMoved && seed % 2) {  // what is moved there comes to lie on several mappings
        const uint64_t page = seed / 2 % pages * kPageSize;
        if (space.mmap(base + page, kPageSize, prot, shared | MAP_FIXED_, file.writable, offset + page) <= 0) std::printf("FAIL: mmap\n"), std::exit(1);
    }
    std::barrier start(threads + 1);
    std::vector<std::thread> running;
    for (int t = 0; t < threads; ++t)
        running.emplace_back([&, t] {
            std::mt19937_64 random(seed * 100 + static_cast<uint64_t>(t));
            start.arrive_and_wait();
            const uint64_t first = random() % 4;
            for (uint64_t i = 0; i < pages; ++i) {
                // All in the same order, a page or two apart.
                const uint64_t page = (i + first) % pages;
                volatile uint64_t* words = reinterpret_cast<volatile uint64_t*>(base + page * kPageSize);
                const uint64_t from = (offset + page * kPageSize) / 8;
                // The last words first: they are the last to be filled in.
                if (writes) words[kWords - 1 - static_cast<uint64_t>(t)] = page + 1;
                for (uint64_t n = kWords - 1 - static_cast<uint64_t>(threads);; n -= 73) {
                    if (words[n] != word(from + n)) wrong.fetch_add(1);
                    if (n < 73) break;
                }
            }
        });
    start.arrive_and_wait();
    // The same file again in the place of its mapping, which is in use.
    if (kind == kReplaced) map(base, prot, shared | MAP_FIXED_);
    if (kind == kMoved && space.mremap(other, bytes, bytes, MREMAP_MAYMOVE_ | MREMAP_FIXED_, base) != static_cast<int64_t>(base))
        std::printf("FAIL: mremap\n"), std::exit(1);
    for (std::thread& t : running) t.join();
    if (writes)
        for (uint64_t page = 0; page < pages; ++page)
            for (int t = 0; t < threads; ++t)
                if (reinterpret_cast<uint64_t*>(base + page * kPageSize)[kWords - 1 - static_cast<uint64_t>(t)] != page + 1) lost.fetch_add(1);
    space.munmap(base, bytes);
    if (kind != kSharedWrite) return;
    // What the next round reads.
    for (uint64_t page = 0; page < pages; ++page) {
        uint64_t words[16];
        const uint64_t at = offset + (page + 1) * kPageSize - sizeof words;
        for (uint64_t i = 0; i < 16; ++i) words[i] = word(at / 8 + i);
        file.writable->pwrite_host(words, sizeof words, at);
    }
}

// How long threads take to read a mapping for the first time, a word per page.
int time_it(uint64_t mib, int threads, int rounds) {
    TestFile file(mib << 20);
    for (int kind = 0; kind < 3; ++kind) {
        const uint32_t flags = kind == 1 ? MAP_SHARED_ : MAP_PRIVATE_, prot = kind == 2 ? RW : R;
        std::vector<double> ms;
        for (int round = 0; round < rounds; ++round) {
            const uint64_t base = static_cast<uint64_t>(address_space().mmap(0, file.bytes, prot, flags, file.readable, 0));
            const auto start = std::chrono::steady_clock::now();
            std::atomic<uint64_t> next{0};
            std::vector<std::thread> running;
            for (int t = 0; t < threads; ++t)
                running.emplace_back([&] {
                    for (uint64_t at; (at = next.fetch_add(1 << 20)) < file.bytes;)
                        for (uint64_t page = at; page < at + (1 << 20); page += kPageSize)
                            if (*reinterpret_cast<volatile uint64_t*>(base + page) != word(page / 8)) wrong.fetch_add(1);
                });
            for (std::thread& t : running) t.join();
            const auto touched = std::chrono::steady_clock::now();
            address_space().munmap(base, file.bytes);
            ms.push_back(std::chrono::duration<double, std::milli>(touched - start).count());
            ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - touched).count());
        }
        std::vector<double> touch, unmap;
        for (size_t i = 0; i < ms.size(); i += 2) touch.push_back(ms[i]), unmap.push_back(ms[i + 1]);
        std::sort(touch.begin(), touch.end()), std::sort(unmap.begin(), unmap.end());
        std::printf("%-17s %llu MiB, %d thread(s): touch %.1f ms (%.1f-%.1f), munmap %.1f ms, wrong %llu\n", kind == 0 ? "private" : kind == 1 ? "shared" : "private, writable",
                    (unsigned long long)mib, threads, touch[touch.size() / 2], touch.front(), touch.back(), unmap[unmap.size() / 2], (unsigned long long)wrong.load());
    }
    return 0;
}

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
    const bool old_way = std::getenv("FIRST_TOUCH_OLD_WAY") != nullptr;  // to see it fail
    if (!address_space().init(false, !old_way)) return 1;
#ifdef _WIN32
    SetErrorMode(SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(1, on_fault);
#else
    faults::install([](uint64_t address, bool write) { return address_space().handle_fault(address, write, false); });
#endif
    if (argc > 3 && !std::strcmp(argv[1], "--time")) return time_it(std::strtoull(argv[2], nullptr, 0), std::atoi(argv[3]), argc > 4 ? std::atoi(argv[4]) : 5);
    const double seconds = argc > 1 ? std::atof(argv[1]) : 6;
    const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
    const int only = argc > 3 ? std::atoi(argv[3]) : -1;
    if (!old_way && !pages::can_view()) {
        std::printf("SKIPPED: this system has no way to do it\nFIRST_TOUCH_PASS\n");
        return 0;
    }
    std::mt19937_64 random(seed);
    // Larger than what mmap() reads at once.
    TestFile file(80ull << 20);
    uint64_t failures = 0;
    for (int kind = 0; kind < kKinds; ++kind) {
        if (only >= 0 && kind != only) continue;
        const auto start = std::chrono::steady_clock::now();
        const double share = seconds / (only >= 0 ? 1 : kKinds);
        uint64_t touched = 0;
        int rounds = 0;
        wrong = lost = 0;
        for (; std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < share; ++rounds) {
            // Private mappings of up to 64 MiB are read by mmap().
            const bool large = kind == kPrivateRead || kind == kPrivateWrite;
            const uint64_t pages = large ? (65ull << 20) / kPageSize : 1 + random() % 300;
            const uint64_t offset = random() % ((file.bytes / kPageSize) - pages) * kPageSize;
            round_of(static_cast<Kind>(kind), file, offset, pages, 2 + static_cast<int>(random() % 7), random());
            touched += pages;
        }
        std::printf("%-20s %6d rounds, %8llu pages: %llu words read wrong, %llu writes lost\n", kNames[kind], rounds, (unsigned long long)touched,
                    (unsigned long long)wrong.load(), (unsigned long long)lost.load());
        std::fflush(stdout);
        failures += wrong + lost;
    }
    if (failures) {
        std::printf("FAIL\n");
        return 1;
    }
    std::printf("FIRST_TOUCH_PASS\n");
    return 0;
}
