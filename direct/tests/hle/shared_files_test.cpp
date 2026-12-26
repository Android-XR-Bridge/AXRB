// Host-side test of the file mappings of memory.cpp: random mmap, munmap,
// mprotect, mremap, madvise and msync, reads and writes through mappings and
// descriptors and changes of the files' sizes, against a model of what Linux
// does; private memory, with and without a file, comes to lie where views were
// and the other way round. Then threads that count through mappings while other
// views of the file come and go.
//   axrb-shared-files-test [SECONDS [SEED [SHARE]]]
// In the build: the target axrb-shared-files-test, the test "shared-files".
// Prints SHARED_FILES_PASS, or one line per failed check and a nonzero exit code.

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

int failures = 0;
uint64_t g_seed = 0;
int g_step = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            if (++failures <= 20) std::printf("FAIL line %d (seed %llu, step %d): %s\n", __LINE__, (unsigned long long)g_seed, g_step, #condition); \
            std::fflush(stdout); \
        } \
    } while (0)

constexpr uint32_t R = PROT_READ_, RW = PROT_READ_ | PROT_WRITE_, NONE = PROT_NONE_;

// A descriptor, with what files.cpp does when it cuts.
struct Descriptor : OpenFile {
    Descriptor(os::File file, bool writable) : file(file) {
        status_flags = writable ? O_RDWR_ : O_RDONLY_;
        path_ = "/data/file";
        os::file_id(file, id);
    }
    ~Descriptor() override { os::file_close(file); }
    int64_t pread_host(void* buf, uint64_t len, uint64_t offset) override { return os::file_read(file, buf, len, offset); }
    int64_t pwrite_host(const void* buf, uint64_t len, uint64_t offset) override { return os::file_write(file, buf, len, offset); }
    bool mappable() const override { return true; }
    os::File host_file() const override { return file; }
    int64_t resize(uint64_t bytes) {
        return address_space().has_file_views() ? address_space().resize_file(file, id, bytes) : os::file_resize(file, bytes);
    }
    os::File file;
    os::FileId id;
};

std::wstring g_folder;

struct TestFile {
    explicit TestFile(int number) {
        path = g_folder + L"axrb-shared-files-test-" + std::to_wstring(number) + L"-" +
               std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count());
        for (bool writable : {true, true, false}) {
            os::OpenHow how;
            how.read = true, how.write = how.create = writable;
            os::File file = os::kNoFile;
            if (os::file_open(path, how, file) != 0) std::printf("FAIL: no file for the test\n"), std::exit(1);
            open.push_back(std::make_shared<Descriptor>(file, writable));
        }
    }
    ~TestFile() {
        open.clear();
        os::remove_file(path);
    }
    std::wstring path;
    std::vector<std::shared_ptr<Descriptor>> open;  // the last can only read
    std::vector<uint8_t> bytes;                     // the model
};

constexpr uint64_t kPages = 96;      // of the range everything happens in
constexpr uint64_t kFilePages = 12;  // the largest file
constexpr uint64_t kFixedBytes = 50 * kPageSize + 1234;  // of the file that private mappings show

struct Page {
    bool mapped = false;
    uint32_t prot = NONE;
    TestFile* file = nullptr;  // shared: page `at` of it
    uint64_t at = 0;
    bool writable = true;      // the descriptor's
    std::vector<uint8_t> own = std::vector<uint8_t>(kPageSize);  // private
    std::vector<uint8_t> origin = own;  // what it holds before it is written
};

struct Model {
    explicit Model(uint64_t seed) : random(seed) {
        int64_t got = address_space().mmap(0, kPages * kPageSize, NONE, MAP_PRIVATE_ | MAP_ANONYMOUS_, nullptr, 0);
        CHECK(got > 0);
        base = static_cast<uint64_t>(got);
        pages.resize(kPages);
        for (Page& p : pages) p.mapped = true;
        for (int i = 0; i < 3; ++i) files.push_back(std::make_unique<TestFile>(i)), resize(*files.back(), pick(kFilePages * kPageSize));
        fixed.bytes.resize(kFixedBytes);
        for (uint8_t& b : fixed.bytes) b = static_cast<uint8_t>(random());
        CHECK(fixed.open[0]->pwrite_host(fixed.bytes.data(), kFixedBytes, 0) == static_cast<int64_t>(kFixedBytes));
    }
    ~Model() { address_space().munmap(base, kPages * kPageSize); }

    uint64_t pick(uint64_t n) { return random() % n; }
    uint64_t address(uint64_t page) const { return base + page * kPageSize; }
    // Bytes of the page that exist: those behind the file's end are a SIGBUS, or in no file.
    uint64_t usable(const Page& p) const {
        if (!p.file) return kPageSize;
        const uint64_t start = p.at * kPageSize, size = p.file->bytes.size();
        return size <= start ? 0 : std::min(size - start, kPageSize);
    }
    uint8_t* content(Page& p) { return p.file ? p.file->bytes.data() + p.at * kPageSize : p.own.data(); }

    void resize(TestFile& f, uint64_t bytes) {
        CHECK(f.open[pick(2)]->resize(bytes) == 0);
        f.bytes.resize(bytes);
        CHECK(os::file_size(f.open[2]->file) == static_cast<int64_t>(bytes));
    }

    void check(uint64_t n) {
        Page& p = pages[n];
        const uint64_t bytes = usable(p);
        uint8_t got[kPageSize];
        if (!p.mapped || p.prot == NONE) {
            CHECK(!guest_read(address(n), got, 1));
            return;
        }
        if (!bytes) return;
        CHECK(guest_read(address(n), got, bytes));
        CHECK(std::memcmp(got, content(p), bytes) == 0);
        if (!(p.prot & PROT_WRITE_)) CHECK(!guest_write(address(n), got, 1));
    }

    void write(uint64_t n) {
        Page& p = pages[n];
        const uint64_t bytes = usable(p);
        if (!p.mapped || !(p.prot & PROT_WRITE_) || !bytes) return;
        const uint64_t from = pick(bytes), length = std::min(bytes - from, 1 + pick(200));
        uint8_t data[200];
        for (uint8_t& b : data) b = static_cast<uint8_t>(random());
        CHECK(guest_write(address(n) + from, data, length));
        std::memcpy(content(p) + from, data, length);
    }

    void through_descriptor() {
        TestFile& f = *files[pick(files.size())];
        const uint64_t offset = pick(kFilePages * kPageSize), length = 1 + pick(3 * kPageSize);
        std::vector<uint8_t> data(length);
        if (pick(2)) {
            const int64_t got = f.open[pick(3)]->pread_host(data.data(), length, offset);
            const uint64_t want = f.bytes.size() <= offset ? 0 : std::min<uint64_t>(length, f.bytes.size() - offset);
            CHECK(got == static_cast<int64_t>(want));
            CHECK(got <= 0 || std::memcmp(data.data(), f.bytes.data() + offset, want) == 0);
            return;
        }
        if (offset + length > kFilePages * kPageSize) return;
        for (uint8_t& b : data) b = static_cast<uint8_t>(random());
        CHECK(f.open[pick(2)]->pwrite_host(data.data(), length, offset) == static_cast<int64_t>(length));
        if (f.bytes.size() < offset + length) f.bytes.resize(offset + length);
        std::copy(data.begin(), data.end(), f.bytes.begin() + static_cast<ptrdiff_t>(offset));
    }

    void step() {
        const uint64_t first = pick(kPages), count = std::min(kPages - first, 1 + pick(pick(4) ? 6 : 40)), last = first + count;
        const uint32_t prots[] = {NONE, R, RW, RW, RW};
        const uint32_t prot = prots[pick(5)];
        AddressSpace& space = address_space();
        switch (pick(16)) {
            case 0: case 1: case 2: {  // a shared mapping
                TestFile& f = *files[pick(files.size())];
                const size_t which = pick(3);
                const uint32_t allowed = which == 2 ? prot & ~PROT_WRITE_ : prot;
                const uint64_t at = pick(kFilePages);
                CHECK(space.mmap(address(first), count * kPageSize, allowed, MAP_SHARED_ | MAP_FIXED_, f.open[which], at * kPageSize) ==
                      static_cast<int64_t>(address(first)));
                for (uint64_t n = first; n < last; ++n) {
                    pages[n] = Page{true, allowed, &f, at + n - first, which != 2};
                }
                break;
            }
            case 3: {  // a private mapping of a file
                const uint64_t at = pick(kFixedBytes / kPageSize + 1), n = std::min(count, kFixedBytes / kPageSize + 1 - at);
                CHECK(space.mmap(address(first), n * kPageSize, prot, MAP_PRIVATE_ | MAP_FIXED_, fixed.open[pick(3)], at * kPageSize) ==
                      static_cast<int64_t>(address(first)));
                for (uint64_t i = 0; i < n; ++i) {
                    Page& p = pages[first + i] = Page{true, prot};
                    const uint64_t from = (at + i) * kPageSize;
                    std::copy_n(fixed.bytes.begin() + static_cast<ptrdiff_t>(from), std::min(kPageSize, kFixedBytes - from), p.own.begin());
                    p.origin = p.own;
                }
                break;
            }
            case 4: {  // private memory
                CHECK(space.mmap(address(first), count * kPageSize, prot, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_FIXED_, nullptr, 0) ==
                      static_cast<int64_t>(address(first)));
                for (uint64_t n = first; n < last; ++n) pages[n] = Page{true, prot};
                break;
            }
            case 5:
                CHECK(space.munmap(address(first), count * kPageSize) == 0);
                for (uint64_t n = first; n < last; ++n) pages[n] = Page{};
                break;
            case 6: case 7: {
                bool mapped = true, allowed = true;
                for (uint64_t n = first; n < last; ++n) mapped = mapped && pages[n].mapped, allowed = allowed && pages[n].writable;
                if ((prot & PROT_WRITE_) && !allowed) break;
                CHECK(space.mprotect(address(first), count * kPageSize, prot) == (mapped ? 0 : -ENOMEM_));
                if (mapped) for (uint64_t n = first; n < last; ++n) pages[n].prot = prot;
                break;
            }
            case 8: {  // move, or map once more, what is one mapping for certain: a page
                const uint64_t to = pick(kPages);
                // (Windows: moving a copy that cannot be read hangs.)
                if (!pages[first].mapped || to == first || pages[first].prot == NONE) break;
                const bool second = pages[first].file && pick(2);
                CHECK(space.mremap(address(first), second ? 0 : kPageSize, kPageSize, MREMAP_MAYMOVE_ | MREMAP_FIXED_, address(to)) ==
                      static_cast<int64_t>(address(to)));
                pages[to] = pages[first];
                if (!second) pages[first] = Page{};
                break;
            }
            case 9:
                if (!pages[first].mapped) break;
                CHECK(space.madvise(address(first), count * kPageSize, MADV_DONTNEED_) == 0);
                for (uint64_t n = first; n < last; ++n) if (!pages[n].file) pages[n].own = pages[n].origin;
                break;
            case 10: {
                bool mapped = true;
                for (uint64_t n = first; n < last; ++n) mapped = mapped && pages[n].mapped;
                CHECK(space.msync(address(first), count * kPageSize, 4) == (mapped ? 0 : -ENOMEM_));
                break;
            }
            case 11: resize(*files[pick(files.size())], pick(kFilePages * kPageSize)); break;
            case 12: case 13: through_descriptor(); break;
            case 14:  // another file, now and then
                if (pick(8) == 0) {
                    const size_t which = pick(files.size());
                    for (uint64_t n = 0; n < kPages; ++n)
                        if (pages[n].file == files[which].get()) {
                            CHECK(space.munmap(address(n), kPageSize) == 0);
                            pages[n] = Page{};
                        }
                    for (const auto& d : files[which]->open) CHECK(d.use_count() == 1);
                    files[which] = std::make_unique<TestFile>(static_cast<int>(which));
                }
                break;
            default: {  // as system calls do; not behind the end of a file, where Linux has no memory
                bool mapped = true, exists = true;
                for (uint64_t n = first; n < last; ++n) mapped = mapped && pages[n].mapped, exists = exists && usable(pages[n]);
                if (exists) CHECK(space.populate(address(first), count * kPageSize) == mapped);
            }
        }
        for (int i = 0; i < 6; ++i) write(pick(kPages));
        for (int i = 0; i < 4; ++i) check(pick(kPages));
    }

    // Everything, and what is in the files once the mappings are gone.
    void finish() {
        for (uint64_t n = 0; n < kPages; ++n) check(n);
        CHECK(address_space().munmap(base, kPages * kPageSize) == 0);
        for (const auto& f : files) {
            std::vector<uint8_t> data(f->bytes.size() + 100);
            CHECK(f->open[0]->pread_host(data.data(), data.size(), 0) == static_cast<int64_t>(f->bytes.size()));
            CHECK(std::equal(f->bytes.begin(), f->bytes.end(), data.begin()));
        }
        // Private memory over all of it: one call for several allocations.
        CHECK(address_space().mmap(base, kPages * kPageSize, RW, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_FIXED_, nullptr, 0) == static_cast<int64_t>(base));
        for (Page& p : pages) p = Page{true, RW};
        for (uint64_t n = 0; n < kPages; ++n) check(n), write(n), check(n);
        CHECK(address_space().mprotect(base, kPages * kPageSize, R) == 0);
        for (Page& p : pages) p.prot = R;
        for (uint64_t n = 0; n < kPages; ++n) check(n);
    }

    std::mt19937_64 random;
    uint64_t base = 0;
    std::vector<Page> pages;
    std::vector<std::unique_ptr<TestFile>> files;
    TestFile fixed{9};
};

// Threads count through one mapping, which nobody has touched before; meanwhile
// there is a second one, and neighbouring views come and go. No count may be lost.
void test_threads(int round) {
    g_step = round;
    TestFile f(round % 100);
    CHECK(f.open[0]->resize(4 * kPageSize) == 0);
    const auto map = [&](uint64_t bytes) {
        return static_cast<uint64_t>(address_space().mmap(0, bytes, RW, MAP_SHARED_, f.open[0], 0));
    };
    const uint64_t a = map(8 * kPageSize);
    std::atomic<uint64_t> other{0};
    std::atomic<int> running{0};
    constexpr int kThreads = 3, kCounts = 60000;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            ++running;
            for (int i = 0; i < kCounts; ++i) {
                const uint64_t second = other.load(std::memory_order_acquire);
                const uint64_t home = second && (i & 1) ? second : a;
                const uint64_t where = home + static_cast<uint64_t>(i % 4) * kPageSize;
                reinterpret_cast<std::atomic<uint64_t>*>(where)->fetch_add(1, std::memory_order_relaxed);
                reinterpret_cast<std::atomic<uint64_t>*>(where + 8 + static_cast<uint64_t>(t) * 8)->fetch_add(1, std::memory_order_relaxed);
            }
        });
    while (running < kThreads) std::this_thread::yield();
    for (int spin = 0; spin < round % 50 * 200; ++spin) std::atomic_signal_fence(std::memory_order_seq_cst);
    uint64_t first = 0;
    if (round % 3 == 0) f.open[1]->pread_host(&first, 8, 0);
    const uint64_t b = map(4 * kPageSize);
    other = b;
    for (int i = 0; i < 20; ++i) {
        const uint64_t bytes = (1 + static_cast<uint64_t>(i) % 4) * kPageSize, c = map(bytes);
        reinterpret_cast<std::atomic<uint64_t>*>(c)->fetch_add(0);
        address_space().munmap(c, bytes);
    }
    for (std::thread& t : threads) t.join();
    for (uint64_t home : {a, b}) {
        uint64_t all = 0;
        for (uint64_t page = 0; page < 4; ++page) {
            const auto* words = reinterpret_cast<const uint64_t*>(home + page * kPageSize);
            all += words[0];
            CHECK(words[0] == words[1] + words[2] + words[3]);
        }
        CHECK(all == static_cast<uint64_t>(kThreads) * kCounts);
    }
    address_space().munmap(a, 8 * kPageSize);
    address_space().munmap(b, 4 * kPageSize);
    uint64_t in_file = 0;
    CHECK(f.open[2]->pread_host(&in_file, 8, 0) == 8 && in_file >= first && in_file == static_cast<uint64_t>(kThreads) * kCounts / 4);
}

void test_rules() {
    AddressSpace& space = address_space();
    {
        // Writes reach the file at once, and those to the file its mappings.
        TestFile f(0);
        CHECK(f.open[0]->resize(100) == 0);
        const uint64_t a = static_cast<uint64_t>(space.mmap(0, 2 * kPageSize, RW, MAP_SHARED_, f.open[0], 0));
        *reinterpret_cast<uint32_t*>(a) = 5;
        uint32_t v = 0;
        CHECK(f.open[1]->pread_host(&v, 4, 0) == 4 && v == 5);
        CHECK(space.munmap(a, 2 * kPageSize) == 0);
        CHECK(os::file_size(f.open[0]->file) == 100);  // no longer than before
        const uint64_t b = static_cast<uint64_t>(space.mmap(0, kPageSize, R, MAP_SHARED_, f.open[2], 0));
        const uint64_t c = static_cast<uint64_t>(space.mmap(0, kPageSize, R, MAP_SHARED_, f.open[2], 0));
        CHECK(*reinterpret_cast<uint32_t*>(b) == 5 && *reinterpret_cast<uint32_t*>(c) == 5);
        v = 6;
        CHECK(f.open[1]->pwrite_host(&v, 4, 0) == 4);
        CHECK(*reinterpret_cast<uint32_t*>(b) == 6 && *reinterpret_cast<uint32_t*>(c) == 6);
        CHECK(space.mprotect(b, kPageSize, RW) == -EACCES_);  // as on Linux: the descriptor can only read
        CHECK(space.munmap(b, kPageSize) == 0 && space.munmap(c, kPageSize) == 0);
    }
    {
        // A private mapping begins with what the only shared one holds.
        TestFile f(3);
        CHECK(f.open[0]->resize(2 * kPageSize) == 0);
        const uint64_t a = static_cast<uint64_t>(space.mmap(0, 2 * kPageSize, RW, MAP_SHARED_, f.open[0], 0));
        *reinterpret_cast<uint32_t*>(a + kPageSize) = 8;
        const uint64_t b = static_cast<uint64_t>(space.mmap(0, kPageSize, RW, MAP_PRIVATE_, f.open[2], kPageSize));
        CHECK(*reinterpret_cast<uint32_t*>(b) == 8);
        *reinterpret_cast<uint32_t*>(b) = 9;
        CHECK(*reinterpret_cast<uint32_t*>(a + kPageSize) == 8);
        CHECK(space.munmap(a, 2 * kPageSize) == 0 && space.munmap(b, kPageSize) == 0);
    }
    {
        // Written, then made read-only: it still goes to the file.
        TestFile f(1);
        CHECK(f.open[0]->resize(kPageSize) == 0);
        const uint64_t a = static_cast<uint64_t>(space.mmap(0, kPageSize, RW, MAP_SHARED_, f.open[0], 0));
        *reinterpret_cast<uint32_t*>(a) = 7;
        CHECK(space.mprotect(a, kPageSize, NONE) == 0);
        const uint64_t b = static_cast<uint64_t>(space.mmap(0, kPageSize, R, MAP_SHARED_, f.open[2], 0));
        CHECK(*reinterpret_cast<uint32_t*>(b) == 7);
        CHECK(space.munmap(a, kPageSize) == 0 && space.munmap(b, kPageSize) == 0);
    }
    {
        // A large private mapping that is only read is a view as well: the file
        // can be cut all the same, and what is written after mprotect is its own.
        TestFile f(4);
        CHECK(f.open[0]->resize(70ull << 20) == 0);
        for (uint32_t i = 0; i < 70; ++i) CHECK(f.open[0]->pwrite_host(&i, 4, uint64_t{i} << 20) == 4);
        const uint64_t a = static_cast<uint64_t>(space.mmap(0, 70ull << 20, R, MAP_PRIVATE_, f.open[2], 0));
        const auto at = [&](uint64_t mib) { return reinterpret_cast<uint32_t*>(a + (mib << 20)); };
        for (uint32_t i = 0; i < 70; ++i) CHECK(*at(i) == i);
        uint32_t v = 1;
        CHECK(!guest_write(a, &v, 4));
        for (uint32_t now : {1234u, 3u}) {  // as a breakpoint is set and taken away
            CHECK(space.patch(a + (3ull << 20), &now, 4) && *at(3) == now && *at(4) == 4 && !guest_write(a + (3ull << 20), &v, 4));
            CHECK(f.open[1]->pread_host(&v, 4, 3ull << 20) == 4 && v == 3);
        }
        CHECK(space.mprotect(a + (20ull << 20), 2ull << 20, RW) == 0);
        CHECK(*at(20) == 20 && *at(21) == 21 && *at(19) == 19 && *at(69) == 69);
        *at(20) = 1000;
        CHECK(f.open[1]->pread_host(&v, 4, 20ull << 20) == 4 && v == 20);
        CHECK(f.open[1]->resize(50ull << 20) == 0 && os::file_size(f.open[2]->file) == 50ll << 20);
        for (uint32_t i = 0; i < 50; ++i) CHECK(*at(i) == (i == 20 ? 1000 : i));
        CHECK(space.madvise(a, 70ull << 20, MADV_DONTNEED_) == 0);
        for (uint32_t i = 0; i < 50; ++i) CHECK(*at(i) == i);
        CHECK(space.munmap(a, 70ull << 20) == 0);
    }
    {
        // The executable view of what is flushed at the other address, and only that.
        TestFile f(2);
        CHECK(f.open[0]->resize(4 * kPageSize) == 0);
        const uint64_t w = static_cast<uint64_t>(space.mmap(0, 4 * kPageSize, RW, MAP_SHARED_, f.open[0], 0));
        const uint64_t x = static_cast<uint64_t>(space.mmap(0, 2 * kPageSize, R | PROT_EXEC_, MAP_SHARED_, f.open[0], kPageSize));
        std::vector<std::pair<uint64_t, uint64_t>> got;
        const auto look = [&](uint64_t at, uint64_t bytes) {
            got.clear();
            space.executable_views(at, bytes, [&](uint64_t to, uint64_t n) { got.push_back({to, n}); });
            return got;
        };
        CHECK(look(w + kPageSize + 64, 64) == (std::vector<std::pair<uint64_t, uint64_t>>{{x + 64, 64}}));
        CHECK(look(w + kPageSize - 64, 128) == (std::vector<std::pair<uint64_t, uint64_t>>{{x, 64}}));
        CHECK(look(w, 64).empty() && look(w + 3 * kPageSize, 64).empty() && look(x, 64).empty());
        CHECK(space.munmap(w, 4 * kPageSize) == 0 && space.munmap(x, 2 * kPageSize) == 0);
    }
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
    const double seconds = argc > 1 ? std::atof(argv[1]) : 6;
    const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
    if (!address_space().init(false, true)) return 1;
#ifdef _WIN32
    SetErrorMode(SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(1, on_fault);
#else
    faults::install([](uint64_t address, bool write) { return address_space().handle_fault(address, write, false); });
#endif
    if (!pages::can_view()) {
        std::printf("SKIPPED: no views of files on this system\nSHARED_FILES_PASS\n");
        return 0;
    }
    g_folder = os::temporary_directory();
    const auto start = std::chrono::steady_clock::now();
    const auto spent = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    test_rules();
    int sequences = 0, rounds = 0;
    const double share = argc > 3 ? std::atof(argv[3]) : 0.7;  // of the time for the sequences
    for (; spent() < seconds * share && failures == 0; ++sequences) {
        g_seed = seed * 1000000 + static_cast<uint64_t>(sequences);
        Model model(g_seed);
        for (g_step = 0; g_step < 250 && failures == 0; ++g_step) model.step();
        model.finish();
    }
    for (; spent() < seconds && failures == 0; ++rounds) test_threads(rounds);
    std::printf("%d sequences of 250 changes, %d rounds with threads, %d failures\n", sequences, rounds, failures);
    if (failures) return 1;
    std::printf("SHARED_FILES_PASS\n");
    return 0;
}
