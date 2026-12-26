// What src/platform promises of the host's operating system. The same checks
// run on Windows, macOS and Linux; with AXRB_DIRECT_PAGE_GRANULE=16384 the page
// tests see a 4 KiB host the way Apple Silicon is.
#include "platform/atomics.h"
#include "platform/dir_watch.h"
#include "platform/faults.h"
#include "platform/host_fs.h"
#include "platform/os.h"
#include "platform/pages.h"
#include "platform/sockets.h"
#include "platform/text.h"
#include "vfs.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

using namespace axrb;

namespace {

std::atomic<int> failures{0};
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++failures; \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
            std::fflush(stdout); \
        } \
    } while (0)

constexpr int64_t kMs = 1'000'000;
int64_t now_ns() { return static_cast<int64_t>(static_cast<double>(os::ticks_now()) * 1e9 / static_cast<double>(os::ticks_per_second())); }

void test_time() {
    CHECK(os::ticks_per_second() > 1'000'000);
    int64_t start = now_ns();
    os::sleep_ms(20);
    CHECK(now_ns() - start >= 19 * kMs);
    // A frame's pacing needs waits that end soon after they should.
    int64_t late = 0;
    for (int i = 0; i < 20; ++i) {
        start = now_ns();
        os::sleep_ns(2 * kMs);
        const int64_t over = now_ns() - start - 2 * kMs;
        CHECK(over > -kMs);
        late = i ? std::min(late, over) : over;
    }
    CHECK(late < 2 * kMs);
    const int64_t since_1970 = os::realtime_ns() / 1'000'000'000;
    CHECK(since_1970 > 1'700'000'000 && since_1970 < 4'000'000'000);
    const int64_t cpu = os::thread_cpu_ns();
    volatile uint64_t sink = 0;
    for (start = now_ns(); now_ns() - start < 60 * kMs;)
        for (int i = 0; i < 1000; ++i) sink = sink + static_cast<uint64_t>(i);
    CHECK(os::thread_cpu_ns() - cpu > 10 * kMs);
    const int64_t before_sleep = os::thread_cpu_ns();
    os::sleep_ms(60);
    CHECK(os::thread_cpu_ns() - before_sleep < 30 * kMs);
}

void test_events() {
    const os::Event automatic = os::event_create(), manual = os::event_create(true), set = os::event_create(false, true);
    CHECK(!os::event_wait(automatic, 0));
    os::event_set(automatic);
    os::event_set(automatic);
    CHECK(os::event_wait(automatic, 0));   // remembered, once
    CHECK(!os::event_wait(automatic, 0));  // and used up
    os::event_set(manual);
    CHECK(os::event_wait(manual, 0) && os::event_wait(manual, 0));
    os::event_reset(manual);
    CHECK(!os::event_wait(manual, 0));
    CHECK(os::event_wait(set, 0) && !os::event_wait(set, 0));
    const int64_t start = now_ns();
    CHECK(!os::event_wait(automatic, 30 * kMs));
    CHECK(now_ns() - start >= 28 * kMs);

    // Of several the first that is set, and only that one is used up.
    const os::Event both[] = {automatic, manual, set};
    os::event_set(set);
    os::event_set(manual);
    CHECK(os::wait_any(both, 3, 0) == 1 && os::wait_any(both, 3, 0) == 1);
    os::event_reset(manual);
    CHECK(os::wait_any(both, 3, 0) == 2 && os::wait_any(both, 3, 0) == -1);

    // The copy of a handle is the same event, and outlives the original.
    const os::Event original = os::event_create();
    const os::Event copy = os::event_duplicate(original);
    os::event_set(original);
    os::event_close(original);
    CHECK(os::event_wait(copy, 0) && !os::event_wait(copy, 0));
    os::event_close(copy);

    // Every set of an auto-reset event lets exactly one of the waiters through.
    std::atomic<int> through{0};
    std::vector<std::thread> waiters;
    for (int i = 0; i < 6; ++i)
        waiters.emplace_back([&] {
            const os::Event any[] = {manual, automatic};
            if (os::wait_any(any, 2, 20'000 * kMs) == 1) ++through;
        });
    for (int i = 0; i < 4; ++i) {
        os::event_set(automatic);
        for (int t = 0; t < 5000 && through.load() <= i; ++t) os::sleep_ms(1);
        CHECK(through.load() == i + 1);
    }
    os::event_set(manual);  // the other two
    for (std::thread& t : waiters) t.join();
    CHECK(through.load() == 4);

    // No wakeup is lost between two threads that take turns.
    const os::Event ping = os::event_create(), pong = os::event_create();
    std::thread partner([&] {
        for (int i = 0; i < 20000; ++i) {
            if (!os::event_wait(ping, 20'000 * kMs)) return;
            os::event_set(pong);
        }
    });
    int turns = 0;
    for (; turns < 20000; ++turns) {
        os::event_set(ping);
        if (!os::event_wait(pong, 20'000 * kMs)) break;
    }
    CHECK(turns == 20000);
    partner.join();
    for (const os::Event e : {automatic, manual, set, ping, pong}) os::event_close(e);
}

void test_locks() {
    os::SharedLock lock;
    CHECK(lock.try_lock());
    CHECK(!lock.try_lock());
    lock.unlock();
    lock.lock_shared();
    lock.lock_shared();
    CHECK(!lock.try_lock());
    lock.unlock_shared();
    CHECK(!lock.try_lock());
    lock.unlock_shared();
    CHECK(lock.try_lock());
    std::thread([&] { lock.unlock(); }).join();  // it has no owner

    int64_t a = 0, b = 0;
    std::atomic<bool> torn{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i)
        threads.emplace_back([&, i] {
            for (int n = 0; n < 20000; ++n) {
                if ((n + i) % 4 == 0) {
                    std::lock_guard<os::SharedLock> held(lock);
                    ++a;
                    ++b;
                } else {
                    std::shared_lock<os::SharedLock> held(lock);
                    if (a != b) torn = true;
                }
            }
        });
    for (std::thread& t : threads) t.join();
    CHECK(!torn && a == 20000 && b == 20000);
}

struct Started {
    std::atomic<int> ran{0};
    os::ThreadId id = 0;
    bool big_stack = false;
};
#ifdef _MSC_VER
#pragma warning(disable : 4717)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int use_stack(int depth) {
    volatile char room[64 << 10];
    std::memset(const_cast<char*>(room), depth, sizeof room);
    return depth ? use_stack(depth - 1) + room[100] : room[5];
}

void test_threads() {
    Started started;
    os::ThreadId id = 0;
    const os::Thread thread = os::thread_start(
        [](void* p) {
            auto& s = *static_cast<Started*>(p);
            os::set_this_thread_name("axrb test");
            os::this_thread_is_interactive();
            s.id = os::thread_id();
            s.big_stack = use_stack(256) != 12345;  // 16 MiB of the 32
            ++s.ran;
        },
        &started, 32u << 20, true, &id);
    CHECK(thread != nullptr);
    os::sleep_ms(30);
    CHECK(started.ran.load() == 0);  // suspended
    os::thread_resume(thread);
    os::thread_wait(thread);
    CHECK(started.ran.load() == 1 && started.big_stack && started.id != os::thread_id());
#ifdef _WIN32
    CHECK(started.id == id);
#endif
    os::thread_wait(thread);  // it has ended: at once
    os::thread_close(thread);

    // Closing the handle of a running thread leaves it running.
    static std::atomic<int> finished{0};
    for (int i = 0; i < 50; ++i)
        os::thread_close(os::thread_start([](void*) { ++finished; }, nullptr, 256u << 10, false, nullptr));
    for (int t = 0; t < 5000 && finished.load() < 50; ++t) os::sleep_ms(1);
    CHECK(finished.load() == 50);

    const os::Thread self = os::thread_self();
    volatile uint64_t sink = 0;
    for (const int64_t start = now_ns(); now_ns() - start < 40 * kMs;) sink = sink + 1;
    const os::CpuTimes times = os::thread_times(self);
    CHECK(times.user_ns + times.kernel_ns > 10 * kMs);
    os::thread_close(self);
    CHECK(os::processor_count() >= 1);

    // The Dekker pattern with a barrier on one side only (membarrier's use).
    std::atomic<int> x{0}, y{0};
    std::atomic<int> round{0}, done{0};
    int seen_by_other = 0;
    bool both_missed = false;
    std::thread fast([&] {
        for (int i = 1; i <= 2000; ++i) {
            while (round.load(std::memory_order_acquire) < i) os::cpu_relax();
            x.store(1, std::memory_order_relaxed);
            std::atomic_signal_fence(std::memory_order_seq_cst);
            seen_by_other = y.load(std::memory_order_relaxed);
            done.store(i, std::memory_order_release);
        }
    });
    for (int i = 1; i <= 2000; ++i) {
        x.store(0);
        y.store(0);
        round.store(i, std::memory_order_release);
        y.store(1, std::memory_order_relaxed);
        os::barrier_all_threads();
        const int seen = x.load(std::memory_order_relaxed);
        while (done.load(std::memory_order_acquire) < i) os::cpu_relax();
        if (!seen && !seen_by_other) both_missed = true;
    }
    fast.join();
    CHECK(!both_missed);
}

void* no_access_pages(size_t bytes) {
#ifdef _WIN32
    return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
#else
    return mmap(nullptr, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
}

void test_faults() {
    auto* bad = static_cast<char*>(no_access_pages(64 << 10));
    const uint64_t bad_address = reinterpret_cast<uint64_t>(bad);
    char good[256] = "hello";
    CHECK(faults::copy(good + 100, good, 6) && !std::strcmp(good + 100, "hello"));
    for (const size_t bytes : {1, 2, 3, 7, 8, 9, 15, 16, 17, 31, 33, 64, 100}) {
        std::vector<char> from(bytes + 2), to(bytes + 2, 'x');
        for (size_t i = 0; i < from.size(); ++i) from[i] = static_cast<char>(i * 7 + 1);
        CHECK(faults::copy(to.data() + 1, from.data() + 1, bytes));
        CHECK(!std::memcmp(to.data() + 1, from.data() + 1, bytes) && to[0] == 'x' && to[bytes + 1] == 'x');
        CHECK(!faults::copy(to.data(), bad, bytes) && !faults::copy(bad + 5, from.data(), bytes));
    }
    CHECK(!faults::copy(good, reinterpret_cast<void*>(16), 8));
    CHECK(!faults::touch(bad_address, bad_address + 4096, 4096));
    CHECK(faults::touch(reinterpret_cast<uint64_t>(good), reinterpret_cast<uint64_t>(good) + 256, 64));
    size_t length = 0;
    CHECK(faults::string_length(good, 200, &length) && length == 5);
    CHECK(!faults::string_length(bad, 200, &length));

    uint64_t at = 0;
    volatile int reached = 0;
    CHECK(!faults::guarded([&] {
        reached = 1;
        *reinterpret_cast<volatile int*>(bad_address + 64) = 1;
        reached = 2;
    }, &at));
    CHECK(reached == 1 && at == bad_address + 64);
    // One inside another; and the outer one still works after the inner one's fault.
    bool inner = true;
    CHECK(!faults::guarded([&] {
        inner = faults::guarded([&] { (void)*reinterpret_cast<volatile int*>(bad_address); });
        (void)*reinterpret_cast<volatile int*>(bad_address + 128);
    }, &at));
    CHECK(!inner && at == bad_address + 128);
    // In many threads at once, many times over.
    std::vector<std::thread> threads;
    std::atomic<int> caught{0};
    for (int i = 0; i < 4; ++i)
        threads.emplace_back([&] {
            for (int n = 0; n < 2000; ++n) caught += !faults::guarded([&] { *reinterpret_cast<volatile char*>(bad_address + static_cast<uint64_t>(n)) = 1; });
        });
    for (std::thread& t : threads) t.join();
    CHECK(caught.load() == 8000);
}

void test_atomics() {
    alignas(16) uint64_t cell[2] = {5, 6};
    const uint64_t at = reinterpret_cast<uint64_t>(cell);
    CHECK(atomics::compare_exchange(at, 5, 0x1122334455667788, 8) == 5 && cell[0] == 0x1122334455667788);
    CHECK(atomics::compare_exchange(at, 5, 9, 8) == 0x1122334455667788);
    CHECK(atomics::compare_exchange(at, 0x88, 0xff, 1) == 0x88 && cell[0] == 0x11223344556677ff);
    CHECK(atomics::compare_exchange(at + 2, 0x5566, 0xabcd, 2) == 0x5566 && cell[0] == 0x11223344abcd77ff);
    CHECK(atomics::exchange(at + 4, 0xdeadbeef, 4) == 0x11223344 && cell[0] == 0xdeadbeefabcd77ff);
    uint64_t expected[2] = {1, 2};
    CHECK(!atomics::compare_exchange_pair(at, expected, 7, 8) && expected[0] == cell[0] && expected[1] == 6);
    CHECK(atomics::compare_exchange_pair(at, expected, 7, 8) && cell[0] == 7 && cell[1] == 8);
    atomics::store(at, 0x1234, 2);
    CHECK(atomics::load(at, 2) == 0x1234 && atomics::load(at, 8) == 0x1234);
}

bool readable(uint64_t address) {
    return faults::guarded([&] { (void)*reinterpret_cast<volatile char*>(address); });
}
bool writable(uint64_t address) {
    return faults::guarded([&] { *reinterpret_cast<volatile char*>(address) = *reinterpret_cast<volatile char*>(address); });
}

void test_pages() {
    using pages::Access;
    uint64_t base = 0, end = 0;
    CHECK(pages::reserve(uint64_t{1} << 37, uint64_t{1} << 38, base, end));
    CHECK(end - base >= (uint64_t{32} << 30));
    constexpr uint64_t P = pages::kGuestPage;
    auto byte = [](uint64_t at) -> volatile char& { return *reinterpret_cast<volatile char*>(at); };
    CHECK(!pages::present(base) && !readable(base) && !readable(end - 1));
#ifdef _WIN32
    CHECK(pages::commit(base, base + 4 * P) && pages::present(base + 3 * P) && !pages::present(base + 4 * P));
    CHECK(byte(base + P) == 0 && writable(base));
    pages::protect(base, base + P, Access::Read);
    CHECK(pages::access(base) == Access::Read && readable(base) && !writable(base) && writable(base + P));
    pages::release(base, base + 4 * P);
    CHECK(!pages::present(base) && !readable(base));
#else
    const uint64_t G = pages::granule();
    CHECK(G >= P && G % static_cast<uint64_t>(sysconf(_SC_PAGESIZE)) == 0);
    // Zeros in two granules.
    CHECK(pages::publish(base, base + 2 * G, {{base, base + 2 * G, Access::Write}}, nullptr));
    CHECK(pages::present(base) && pages::present(base + 2 * G - P) && !pages::present(base + 2 * G));
    CHECK(byte(base + G + 5) == 0 && writable(base) && writable(base + 2 * G - 1) && !readable(base + 2 * G));
    byte(base) = 'a';
    byte(base + 2 * G - 1) = 'z';
    pages::protect(base, base + G, Access::Read);
    CHECK(readable(base) && !writable(base) && writable(base + G) && pages::access(base) == Access::Read);
    pages::protect(base, base + G, Access::None);
    CHECK(!readable(base) && pages::present(base));
    pages::protect(base, base + G, Access::Write);
    CHECK(byte(base) == 'a');

    // Content that comes with its access, and pages left out of a granule.
    const uint64_t c = base + 8 * G;
    std::vector<uint8_t> content(3 * G);
    for (size_t i = 0; i < content.size(); ++i) content[i] = static_cast<uint8_t>(i / P + i);
    CHECK(pages::publish(c, c + 3 * G, {{c, c + G, Access::Read}, {c + G, c + 2 * G, Access::Write}, {c + 2 * G, c + 2 * G + P, Access::Read}},
                         content.data()));
    CHECK(!std::memcmp(reinterpret_cast<void*>(c), content.data(), 2 * G + P));
    CHECK(!writable(c) && writable(c + G) && !writable(c + 2 * G));
    CHECK(pages::present(c + 2 * G) && (G == P || !pages::present(c + 2 * G + P)) && !readable(c - 1) && !readable(c + 3 * G));

    if (G > P) {
        // A page that joins others of its granule; the widest access holds for all of them.
        pages::publish_page(c + 2 * G + P, Access::Write, [](uint8_t* page) { std::memset(page, 0x42, P); });
        CHECK(pages::present(c + 2 * G + P) && byte(c + 2 * G + P) == 0x42 && byte(c + 2 * G + 2 * P - 1) == 0x42);
        CHECK(writable(c + 2 * G + P) && byte(c + 2 * G) == static_cast<char>(content[2 * G]));
        // Releasing it leaves its neighbour as it was, and read-only again.
        pages::release(c + 2 * G + P, c + 2 * G + 2 * P);
        CHECK(!pages::present(c + 2 * G + P) && pages::present(c + 2 * G) && readable(c + 2 * G) && !writable(c + 2 * G));
        CHECK(byte(c + 2 * G + 7) == static_cast<char>(content[2 * G + 7]));
        // The last page takes the granule with it.
        pages::release(c + 2 * G, c + 2 * G + P);
        CHECK(!readable(c + 2 * G));
    }
    std::string runs;
    pages::for_each_run(base, base + 4 * G, [&](uint64_t from, uint64_t to, bool present) {
        runs += std::to_string((from - base) / G) + "-" + std::to_string((to - base) / G) + (present ? "p " : "a ");
    });
    CHECK(runs == "0-2p 2-4a ");
    // Released memory is zeros when it comes back.
    pages::release(base, base + 2 * G);
    CHECK(!pages::present(base) && !readable(base));
    CHECK(pages::publish(base, base + G, {{base, base + G, Access::Write}}, nullptr) && byte(base) == 0);

    // First touch: the handler is asked, makes the page present, and the access goes on.
    static uint64_t touched_start;
    touched_start = base + 32 * G;
    faults::install([](uint64_t address, bool) {
        if (address < touched_start || address >= touched_start + 64 * pages::granule()) return false;
        static os::SharedLock lock;
        std::lock_guard<os::SharedLock> held(lock);
        const uint64_t home = pages::granule_down(address);
        return pages::present(home) || pages::publish(home, home + pages::granule(), {{home, home + pages::granule(), Access::Write}}, nullptr);
    });
    std::vector<std::thread> threads;
    std::atomic<int> sum{0};
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (uint64_t i = 0; i < 64; ++i) {
                auto* word = reinterpret_cast<std::atomic<int>*>(touched_start + i * G + 64);
                word->fetch_add(t + 1);
            }
        });
    for (std::thread& t : threads) t.join();
    for (uint64_t i = 0; i < 64; ++i) sum += reinterpret_cast<std::atomic<int>*>(touched_start + i * G + 64)->load();
    CHECK(sum.load() == 64 * 10);
    char from_kernel_copy[8] = "abc";
    CHECK(faults::copy(reinterpret_cast<void*>(base + 40 * G + 512), from_kernel_copy, 8) && !faults::copy(from_kernel_copy, reinterpret_cast<void*>(base + 200 * G), 4));
#endif
}

void test_code() {
#if defined(__aarch64__) || defined(_M_ARM64)
    constexpr uint32_t first[] = {0x528000e0, 0xd65f03c0}, second[] = {0x52800120, 0xd65f03c0};  // mov w0, #7 / #9; ret
#else
    constexpr uint8_t first[] = {0xb8, 7, 0, 0, 0, 0xc3}, second[] = {0xb8, 9, 0, 0, 0, 0xc3};  // mov eax, 7 / 9; ret
#endif
    void* code = os::code_allocate(65536);
    CHECK(code != nullptr);
    if (!code) return;
    os::write_code(code, first, sizeof first);
    CHECK(reinterpret_cast<int (*)()>(code)() == 7);
    os::write_code(code, second, sizeof second);
    CHECK(reinterpret_cast<int (*)()>(code)() == 9);
    int elsewhere = 0;
    std::thread([&] { elsewhere = reinterpret_cast<int (*)()>(code)(); }).join();
    CHECK(elsewhere == 9);
}

std::wstring operator/(const std::wstring& a, const wchar_t* b) { return a + os::kSeparator + b; }

void test_files() {
    const std::wstring root = os::temporary_directory() + L"axrb platform t\u00e4st " + std::to_wstring(os::process_id());
    std::error_code ec;
    std::filesystem::remove_all(os::fs_path(root), ec);
    os::make_directories(root / L"a" / L"b");
    bool directory = false;
    CHECK(os::path_exists(root / L"a" / L"b", &directory) && directory);
    // Either separator, as the runtime's own paths have both.
    CHECK(os::path_exists(root + L"\\a/b"));
    CHECK(os::make_directory(root / L"a") == -17);  // EEXIST

    const std::wstring path = root / L"file \u4e2d.bin";
    os::File file = os::kNoFile, again = os::kNoFile;
    os::OpenHow how;
    how.read = true;
    CHECK(os::file_open(path, how, file) == -2);  // ENOENT
    how.write = how.create = true;
    CHECK(os::file_open(path, how, file) == 0);
    CHECK(os::file_write(file, "0123456789", 10, 0) == 10 && os::file_write(file, "XY", 2, 12) == 2);
    CHECK(os::file_size(file) == 14);
    char text[32] = {};
    CHECK(os::file_read(file, text, 32, 0) == 14 && !std::memcmp(text, "0123456789\0\0XY", 14));
    CHECK(os::file_read(file, text, 32, 14) == 0 && os::file_read(file, text, 4, 3) == 4 && !std::memcmp(text, "3456", 4));
    CHECK(os::file_resize(file, 5) == 0 && os::file_size(file) == 5);
    // At the end, whoever has written there since.
    CHECK(os::file_open(path, how, again) == 0);
    CHECK(os::file_write(file, "ab", 2, os::kFileEnd) == 2 && os::file_write(again, "cd", 2, os::kFileEnd) == 2);
    CHECK(os::file_write(file, "e", 1, os::kFileEnd) == 1 && os::file_write(file, "", 0, os::kFileEnd) == 0);
    CHECK(os::file_read(file, text, 32, 0) == 10 && !std::memcmp(text, "01234abcde", 10));
    os::file_close(again);
    CHECK(os::file_resize(file, 5) == 0);
    how.exclusive = true;
    CHECK(os::file_open(path, how, again) == -17);
    os::FileInfo info;
    CHECK(os::file_info(file, info) == 0 && info.size == 5 && !info.directory && info.links == 1);
    CHECK(info.modified_ns / 1'000'000'000 > 1'700'000'000);
    CHECK(os::path_info(root, info) == 0 && info.directory);
    // Removed and renamed while it is open; the handle keeps working.
    CHECK(os::rename_path(path, root / L"renamed", false) == 0 && !os::path_exists(path));
    CHECK(os::write_file_atomically(root / L"temp", root / L"other", "other", 5));
    CHECK(os::rename_path(root / L"other", root / L"renamed", false) == -17);
    CHECK(os::rename_path(root / L"other", root / L"renamed", true) == 0);
    CHECK(os::file_read(file, text, 5, 0) == 5 && !std::memcmp(text, "01234", 5));
    std::string content;
    CHECK(os::read_file(root / L"renamed", 100, content) && content == "other");
    CHECK(!os::read_file(root / L"renamed", 4, content));
    CHECK(os::remove_file(root / L"renamed") == 0 && !os::path_exists(root / L"renamed"));
    CHECK(os::remove_file(root / L"renamed") == -2);
    os::file_close(file);
    CHECK(os::write_file_atomically(root / L"temp", root / L"a" / L"one", "1", 1));
    CHECK(!os::path_exists(root / L"temp"));
    CHECK(os::remove_empty_directory(root / L"a") == -39);  // ENOTEMPTY
    std::string names;
    os::list_directory(root / L"a", [&](const std::wstring& name, bool is_directory) { names += narrow(name) + (is_directory ? "/;" : ";"); });
    CHECK(names == "b/;one;" || names == "one;b/;");
    std::wstring temporary;
    CHECK(os::file_temporary(file, temporary) == 0 && os::file_write(file, "x", 1, 0) == 1);
    os::file_close(file);
    CHECK(!os::path_exists(temporary));
    // Others read it while it is open here, and it goes with this process.
    CHECK(os::file_until_exit(root / L"while open", file) == 0 && os::file_write(file, "seen", 4, 0) == 4);
    how = {};
    how.read = true;
    CHECK(os::file_open(root / L"while open", how, again) == 0 && os::file_read(again, text, 32, 0) == 4 && !std::memcmp(text, "seen", 4));
    os::file_close(again);
    CHECK(os::path_exists(root / L"while open"));
    os::file_close(file);
#ifdef _WIN32
    CHECK(!os::path_exists(root / L"while open"));
#endif
    CHECK(os::full_path(root / L"a" / L".." / L"q") == os::full_path(root / L"q"));
    if (std::FILE* f = os::open_stdio(root / L"stdio", "wb")) {
        std::fputs("text", f);
        std::fclose(f);
    }
    CHECK(os::read_file(root / L"stdio", 100, content) && content == "text");
    const os::DiskSpace space = os::disk_space();
    CHECK(space.total > 0 && space.free <= space.total && space.available <= space.total);
    std::filesystem::remove_all(os::fs_path(root), ec);
    CHECK(!os::path_exists(root));
}

// Reads in order, anywhere and from several threads at once, as one file has
// them in games: Windows takes different handles for them.
void file_reads(bool read_ahead) {
    os::set_file_read_ahead(read_ahead);
    const std::wstring path = os::temporary_directory() + L"axrb platform reads " + std::to_wstring(os::process_id());
    constexpr uint64_t kSize = (1u << 20) + 1234;  // and as much again that the writer below owns
    const auto byte_at = [](uint64_t at) { return static_cast<uint8_t>(at * 7 + (at >> 12) * 13); };
    std::vector<uint8_t> content(2 * kSize);
    for (uint64_t i = 0; i < content.size(); ++i) content[i] = byte_at(i);
    const auto right = [&](const uint8_t* data, uint64_t bytes, uint64_t offset) { return !std::memcmp(data, &content[offset], bytes); };
    // The whole file in small pieces, up to its end.
    const auto in_order = [&](os::File file, uint64_t size, uint64_t piece) {
        std::vector<uint8_t> data(piece);
        for (uint64_t at = 0;;) {
            const int64_t got = os::file_read(file, data.data(), piece, at);
            if (got <= 0 || !right(data.data(), static_cast<uint64_t>(got), at)) return got == 0 && at == size;
            at += static_cast<uint64_t>(got);
        }
    };
    enum State { Named, Renamed, Removed, Temporary };
    for (const bool write : {false, true})
        for (const State state : {Named, Renamed, Removed, Temporary}) {
            os::File file = os::kNoFile;
            std::wstring name = path;
            if (state == Temporary) {
                if (!write) continue;
                CHECK(os::file_temporary(file, name) == 0);
                CHECK(os::file_write(file, content.data(), content.size(), 0) == static_cast<int64_t>(content.size()));
            } else {
                CHECK(os::write_file_atomically(path + L".new", path, content.data(), content.size()));
                CHECK(os::file_open(path, {.read = true, .write = write}, file) == 0);
            }
            if (state == Renamed) {
                name = path + L".renamed";
                CHECK(os::rename_path(path, name, true) == 0);
            }
            if (state == Removed) CHECK(os::remove_file(path) == 0);
            // A file keeps what it was opened with.
            os::set_file_read_ahead(!read_ahead);
            std::vector<std::thread> threads;
            for (uint32_t t = 0; t < 6; ++t)
                threads.emplace_back([&, t] {
                    if (t < 2) CHECK(in_order(file, content.size(), t ? 4096 : 10000));
                    std::vector<uint8_t> data(70000);
                    uint32_t random = t + 1;
                    for (int i = 0; i < 1000; ++i) {
                        random = random * 1664525 + 1013904223;
                        const uint64_t at = random % kSize, bytes = (random >> 8) % data.size();
                        CHECK(os::file_read(file, data.data(), bytes, at) == static_cast<int64_t>(bytes) && right(data.data(), bytes, at));
                    }
                });
            threads.emplace_back([&] {
                for (uint64_t i = 0; i < 200; ++i) {
                    os::FileInfo info;
                    CHECK(os::file_size(file) == static_cast<int64_t>(content.size()));
                    CHECK(os::file_info(file, info) == 0 && info.size == content.size());
                    const uint64_t at = kSize + i * 4999;
                    const int64_t wrote = os::file_write(file, &content[at], 3000, at);
                    CHECK(write ? wrote == 3000 : wrote < 0);
                }
            });
            for (std::thread& t : threads) t.join();
            CHECK(in_order(file, content.size(), 65536));
            os::file_close(file);
            CHECK(os::path_exists(name) == (state == Named || state == Renamed));
            if (state != Temporary) os::remove_file(name);
            os::set_file_read_ahead(read_ahead);
        }

    // What was written since is there for the next read, and in the size and
    // the time of change at once; so is what was cut off.
    CHECK(os::write_file_atomically(path + L".new", path, content.data(), 16384));
    os::File file = os::kNoFile, reader = os::kNoFile;
    CHECK(os::file_open(path, {.read = true, .write = true}, file) == 0 && os::file_open(path, {.read = true}, reader) == 0);
    CHECK(in_order(file, 16384, 1000) && in_order(reader, 16384, 1000));
    os::FileInfo before, after;
    CHECK(os::file_info(file, before) == 0);
    os::sleep_ms(30);
    for (uint64_t at = 16384; at < 80000; at += 777) {
        CHECK(os::file_write(file, &content[at], 777, at) == 777);
        CHECK(in_order(file, at + 777, 9000) && in_order(reader, at + 777, 9000));
    }
    CHECK(os::file_info(file, after) == 0 && after.modified_ns > before.modified_ns);
    CHECK(os::file_resize(file, 5000) == 0 && in_order(file, 5000, 4096) && in_order(reader, 5000, 4096));
    os::file_close(reader);
    os::file_close(file);
    // Reading what is open only for writing stays an error.
    CHECK(os::file_open(path, {.write = true}, file) == 0);
    uint8_t data[64];
    for (uint64_t at = 0; at < sizeof data * 4; at += sizeof data) CHECK(os::file_read(file, data, sizeof data, at) < 0);
    os::file_close(file);
    CHECK(os::remove_file(path) == 0 && !os::path_exists(path));
    os::set_file_read_ahead(false);
}

// As the other runtimes read (one handle), and as the HLE runtime does.
void test_file_reads() { file_reads(false); }
void test_file_read_ahead() { file_reads(true); }

// The quick calls say what the others do, and who can rely on it.
void test_quick_queries() {
    const std::wstring root = os::temporary_directory() + L"axrb quick t\u00e4st " + std::to_wstring(os::process_id());
    std::error_code ec;
    std::filesystem::remove_all(os::fs_path(root), ec);
    os::make_directories(root / L"dir" / L"in");
    const auto certain = [](const std::wstring& path) {
        os::FileInfo a, b;
        bool certain = false, a_directory = false, b_directory = false;
        const int64_t error = os::path_info(path, a);
        CHECK(os::quick_path_info(path, b, &certain) == error && os::quick_path_info(path, b) == error);
        CHECK(a.directory == b.directory && (a.directory || a.size == b.size) && a.links == b.links && a.modified_ns == b.modified_ns &&
              a.accessed_ns == b.accessed_ns && a.created_ns == b.created_ns);
        CHECK(os::path_exists(path, &a_directory) == os::quick_path_exists(path, &b_directory) && a_directory == b_directory);
        return certain;
    };
    const std::wstring file = root / L"File \u4e2d.bin";
    CHECK(os::write_file_atomically(root / L"temp", file, "12345", 5));
    CHECK(certain(file) && certain(root) && certain(root / L"dir"));
    CHECK(certain(root / L"none") && certain(root / L"none" / L"below"));
    certain(file / L"below a file");
    certain(root + L"/dir/in");
    certain(root / L"FILE \u4e2d.BIN");
    certain(root / L"a:b");
    certain(root / L"a*b");
    certain(root / L"nul");
    certain(L"");
    // A size that grows through a handle, a name that goes while one is open.
    os::File open = os::kNoFile;
    CHECK(os::file_open(file, {.read = true, .write = true}, open) == 0);
    os::FileInfo info;
    for (uint64_t size : {5000, 100000, 3}) {
        if (size == 3) os::file_resize(open, size);
        else CHECK(os::file_write(open, "x", 1, size - 1) == 1);
        CHECK(certain(file) && os::quick_path_info(file, info) == 0 && info.size == size);
    }
    CHECK(os::remove_file(file) == 0 && certain(file) && !os::quick_path_exists(file));
    os::file_close(open);
    CHECK(os::write_file_atomically(root / L"temp", file, "again", 5) && certain(file) && os::quick_path_exists(file));
    // Links: Java follows them, path_info does not on Windows.
#ifdef _WIN32
    CHECK(_wsystem((L"mklink /J \"" + root + L"\\link\" \"" + root + L"\\dir\" >nul").c_str()) == 0);
    CHECK(!certain(root / L"link") && certain(root / L"link" / L"in"));
    CHECK(os::remove_empty_directory(root / L"dir" / L"in") == 0 && os::remove_empty_directory(root / L"dir") == 0);
    CHECK(!certain(root / L"link"));
    // Times that nanoseconds since 1970 do not hold.
    std::filesystem::last_write_time(file, std::filesystem::file_time_type(std::chrono::hours(24)), ec);
    CHECK(!ec && !certain(file));
    // Too long for these calls, not for Java.
    std::wstring deep = L"\\\\?\\" + root;
    while (deep.size() < 300) os::make_directory(deep = deep / L"a directory with a long name, one of several");
    CHECK(os::quick_path_exists(deep) && !certain(deep.substr(4)));
    std::filesystem::remove_all(L"\\\\?\\" + root, ec);
#else
    CHECK(symlink("dir", os::native_path(root / L"link").c_str()) == 0 && certain(root / L"link"));
    CHECK(symlink("gone", os::native_path(root / L"broken").c_str()) == 0 && certain(root / L"broken"));
    CHECK(mkfifo(os::native_path(root / L"pipe").c_str(), 0600) == 0 && !certain(root / L"pipe"));
    std::filesystem::remove_all(os::fs_path(root), ec);
#endif
    CHECK(!os::quick_path_exists(root));
}

// Guest paths resolve to the same with either way to ask the host.
void test_guest_paths() {
    const std::wstring root = os::temporary_directory() + L"axrb guest paths " + std::to_wstring(os::process_id());
    std::error_code ec;
    std::filesystem::remove_all(os::fs_path(root), ec);
    for (const wchar_t* dir : {L"system", L"data", L"sdcard"}) os::make_directories(root / dir);
    os::make_directories(root / L"system" / L"apex");
    CHECK(os::write_file_atomically(root / L"temp", root / L"data" / L"file", "1", 1));
    const auto all = [&](bool quick) {
        Vfs files;
        files.set_quick(quick);
        files.add_mount("/", root / L"system", true);
        files.add_mount("/data", root / L"data", false);
        files.add_mount("/storage/emulated/0", root / L"sdcard", false);
        files.add_mount("/apex/one", root / L"data", true);
        files.add_mount("/vendor/app.apk", root / L"data" / L"file", true, true);
        files.add_symlink("/sdcard", "/storage/emulated/0");
        files.add_symlink("/links/one", "/data/file");
        files.add_synthetic("/etc/made", [] { return std::string("made"); });
        files.add_synthetic_dir("/sys/some/dir", {"child"});
        files.add_device("/dev/null", "null");
        files.set_dynamic_dir("/proc/self", [&](const std::string& rest, Resolved& out) {
            out.kind = rest == "/fd/3" ? Resolved::None : Resolved::Synthetic;
            if (rest == "/fd/3") out.guest = "/data/file";
            return true;
        });
        std::string text;
        for (const char* path : {"/", "/data", "/data/file", "/data/file/below", "/data/none", "/data/none/below", "/storage", "/storage/emulated",
                                 "/storage/emulated/0", "/storage/none", "/sdcard", "/sdcard/none", "/apex", "/apex/one/file", "/vendor", "/vendor/app.apk",
                                 "/vendor/app.apk/below", "/vendor/none", "/links", "/links/one", "/etc", "/etc/made", "/etc/none", "/sys", "/sys/some",
                                 "/sys/some/dir", "/dev", "/dev/null", "/dev/none", "/proc", "/proc/self/fd/3", "/proc/self/status", "/stor", "/none"})
            for (const bool follow : {true, false}) {
                Resolved r;
                const int error = files.resolve(path, follow, r);
                text += std::string(path) + " " + std::to_string(error) + " " + std::to_string(r.kind) + (r.read_only ? " ro " : " ") + r.guest + " " + narrow(r.host) + "\n";
            }
        Resolved r;
        CHECK(files.resolve("/storage", true, r) == 0 && r.kind == Resolved::SyntheticDir);
        CHECK(files.resolve("/apex", true, r) == 0 && r.kind == Resolved::Host);
        CHECK(files.resolve("/data/none", true, r) == 0 && r.kind == Resolved::Host && !files.host_exists(r.host));
        os::FileInfo info;
        CHECK(files.resolve("/links/one", true, r) == 0 && files.host_info(r.host, info) == 0 && info.size == 1);
        return text;
    };
    CHECK(all(true) == all(false));
    std::filesystem::remove_all(os::fs_path(root), ec);
}

#ifdef _WIN32
// inotify tells a change of the guest's own once because the host's record of
// it is there when the call has returned, whichever thread waits for records,
// and loses none of the changes that others make at the same time.
void test_directory_watch() {
    const std::wstring root = os::temporary_directory() + L"axrb watch " + std::to_wstring(os::process_id());
    const std::wstring own = root + L"\\own", others = root + L"\\others";
    os::make_directories(own);
    os::make_directories(others);
    auto watch = os::DirectoryWatch::open(root);
    CHECK(os::DirectoryWatch::supported() && watch);
    if (!watch) return;
    std::mutex lock;
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0}, added{0}, removed{0};
    // With the lock: the changes in `own`; those in `others` are counted.
    const auto take = [&](bool all) {
        std::vector<os::DirectoryChange> changes, mine;
        CHECK(watch->take(changes, all));
        for (os::DirectoryChange& change : changes) {
            if (change.path.starts_with(own + L"\\")) mine.push_back(change);
            else if (change.kind == os::DirectoryChange::kAdded) ++added;
            else if (change.kind == os::DirectoryChange::kRemoved) ++removed;
        }
        return mine;
    };
    const auto unexpected = [&](const char* when, const std::vector<os::DirectoryChange>& changes) {
        ++wrong;
        std::printf("%s:", when);
        for (const os::DirectoryChange& c : changes) std::printf(" %d %s", c.kind, narrow(c.path.substr(own.size())).c_str());
        std::printf("\n");
    };
    std::thread waiting([&] {
        while (!stop) {
            watch->wait(-1);
            std::lock_guard<std::mutex> held(lock);
            if (const auto changes = take(false); !changes.empty()) unexpected("meanwhile", changes);
        }
    });
    const auto make = [](const std::wstring& path, os::File& file) {
        os::OpenHow how;
        how.write = how.create = how.exclusive = true;
        CHECK(os::file_open(path, how, file) == 0);
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            const std::wstring path = own + L"\\" + std::to_wstring(t);
            os::File file = os::kNoFile;
            const auto change = [&](auto&& work, os::DirectoryChange::Kind kind) {
                std::lock_guard<std::mutex> held(lock);
                if (const auto changes = take(true); !changes.empty()) unexpected("before", changes);
                work();
                auto changes = take(true);
                // Now and then Windows tells of written data twice.
                if (changes.size() == 2 && kind == os::DirectoryChange::kModified && changes[1].kind == kind) changes.pop_back();
                if (changes.size() != 1 || changes[0].kind != kind || changes[0].path != path) unexpected("after", changes);
            };
            for (int i = 0; i < 300; ++i) {
                change([&] { make(path, file); }, os::DirectoryChange::kAdded);
                CHECK(os::file_write(file, "x", 1, 0) == 1);
                if (i == 0) {
                    // Whoever closes a file makes the host record what others wrote to it.
                    change([&] { CHECK(os::file_in_use(path)); }, os::DirectoryChange::kModified);
                    CHECK(os::file_write(file, "y", 1, 1) == 1);
                }
                change([&] { os::file_close(file); }, os::DirectoryChange::kModified);
                if (i == 0) CHECK(!os::file_in_use(path));
                change([&] { os::remove_file(path); }, os::DirectoryChange::kRemoved);
            }
        });
    int made = 0;
    std::thread other([&] {
        for (; !stop; ++made) {
            const std::wstring path = others + L"\\" + std::to_wstring(made);
            os::File file = os::kNoFile;
            make(path, file);
            os::file_close(file);
            os::remove_file(path);
        }
    });
    for (std::thread& t : threads) t.join();
    stop = true;
    other.join();
    watch->wake();
    waiting.join();
    CHECK(take(true).empty() && wrong == 0);
    CHECK(made > 0 && added == made && removed == made);
    // A new one while the last one ends.
    for (int i = 0; i < 100 && watch; ++i) {
        std::thread end([last = std::move(watch)]() mutable { last.reset(); });
        watch = os::DirectoryWatch::open(root);
        end.join();
        CHECK(watch);
    }
    if (!watch) return;
    os::File file = os::kNoFile;
    make(own + L"\\last", file);
    os::file_close(file);
    os::remove_file(own + L"\\last");
    const auto last = take(true);
    CHECK(last.size() == 2 && last[0].kind == os::DirectoryChange::kAdded && last[1].kind == os::DirectoryChange::kRemoved);
    // The watch holds nothing below the directory.
    CHECK(os::remove_empty_directory(own) == 0 && os::remove_empty_directory(others) == 0);
    watch.reset();
    CHECK(os::remove_empty_directory(root) == 0);
}
#endif

// A socket and its watch, as net.cpp has them.
struct Watched {
    os::Socket socket = os::kNoSocket;
    std::atomic<int> changes{0}, connect_error{0};
    std::atomic<uint32_t> events{0};  // reported so far: 1 data, 0x10 any other change
    std::optional<os::SocketWatch> watch;

    Watched() = default;
    explicit Watched(int type) {
        CHECK(os::socket_open(AF_INET, type, 0, socket) == 0);
        start();
    }
    ~Watched() { close(); }
    void start() {
        watch.emplace(socket, [this](int error, uint32_t ready) {
            if (error) connect_error = error;
            events |= ready;
            ++changes;
        });
    }
    void close() {
        watch.reset();
        if (socket != os::kNoSocket) os::socket_close(socket);
        socket = os::kNoSocket;
    }
    // Until the watch reported something and `done` holds.
    template <class F>
    bool wait(F&& done) {
        for (const int64_t start = now_ns(); now_ns() - start < 5000 * kMs; os::sleep_ms(1))
            if (changes.load() && done(os::socket_state(socket))) return true;
        return false;
    }
};

// Local connects (use_linux_loopback): refused where nobody listens, whatever
// the address, and patient with a listener whose queue is full.
struct Client {
    Watched watched;
    explicit Client(int family) {
        CHECK(os::socket_open(family, SOCK_STREAM, 0, watched.socket) == 0);
        const int both = 0;
        if (family == AF_INET6) setsockopt(watched.socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&both), sizeof both);
        watched.start();
    }
    // 0 or Linux's errno, negative; 1: still connecting.
    int64_t connect(const sockaddr_storage& to) {
        const int64_t e = watched.watch->connect(reinterpret_cast<const sockaddr*>(&to),
                                                 to.ss_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in));
        return e == -115 ? state() : e;  // EINPROGRESS
    }
    int64_t state() {
        int error = watched.connect_error.load();
        if (!error && watched.watch->connecting()) return 1;
        os::AddressLength size = sizeof error;
        const os::SocketState now = os::socket_state(watched.socket);
        if (!error && now.failed) getsockopt(watched.socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size);
        if (error) return os::socket_errno(error);
        return now.writable && !now.failed ? 0 : 1;
    }
    int64_t outcome(int ms) {
        int64_t e = state();
        for (const int64_t start = now_ns(); e == 1 && now_ns() - start < ms * kMs; e = state()) os::sleep_ms(1);
        return e;
    }
};

sockaddr_storage local_address(const char* ip, uint16_t port) {
    sockaddr_storage to{};
    const bool v6 = std::strchr(ip, ':') != nullptr;
    os::set_address_family(to, v6 ? AF_INET6 : AF_INET);
    CHECK(inet_pton(v6 ? AF_INET6 : AF_INET, ip,
                    v6 ? static_cast<void*>(&reinterpret_cast<sockaddr_in6&>(to).sin6_addr) : &reinterpret_cast<sockaddr_in&>(to).sin_addr) == 1);
    reinterpret_cast<sockaddr_in&>(to).sin_port = htons(port);  // (at the same place in both)
    return to;
}

// A listener at `ip`; the address it got goes back into `at`. False without IPv6.
bool listen_at(const char* ip, int backlog, Watched& listener, sockaddr_storage& at) {
    at = local_address(ip, 0);
    os::AddressLength length = at.ss_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
    if (os::socket_open(at.ss_family, SOCK_STREAM, 0, listener.socket) != 0) return false;
    if (bind(listener.socket, reinterpret_cast<sockaddr*>(&at), length) != 0) return false;
    CHECK(listen(listener.socket, backlog) == 0 && getsockname(listener.socket, reinterpret_cast<sockaddr*>(&at), &length) == 0);
    listener.start();
    return true;
}

// `clients` at once at a listener with a queue of 1; how many it turns away.
int refused_by_full_queue(const char* ip, int clients) {
    Watched listener;
    sockaddr_storage at;
    if (!listen_at(ip, 1, listener, at)) return 0;
    std::vector<std::unique_ptr<Client>> all;
    for (int i = 0; i < clients; ++i) {
        all.push_back(std::make_unique<Client>(at.ss_family));
        all.back()->connect(at);
    }
    os::sleep_ms(50);
    std::vector<os::Socket> accepted;
    int refused = 0, waiting = clients;
    for (const int64_t start = now_ns(); waiting && now_ns() - start < 12000 * kMs; os::sleep_ms(1)) {
        os::Socket one = os::kNoSocket;
        sockaddr_storage from;
        os::AddressLength length;
        while (os::socket_accept(listener.socket, one, from, length) == 0) accepted.push_back(one);
        refused = waiting = 0;
        for (auto& c : all) {
            const int64_t state = c->state();
            refused += state < 0;
            waiting += state == 1;
        }
    }
    CHECK(waiting == 0);
    for (const os::Socket s : accepted) os::socket_close(s);
    return refused;
}

// Clients that wait at a full queue: some go away while they are being tried
// again, and the others are refused once the listener has closed.
void leave_full_queue() {
    Watched listener;
    sockaddr_storage at;
    if (!listen_at("127.0.0.1", 1, listener, at)) return;
    std::vector<std::unique_ptr<Client>> all;
    for (int i = 0; i < 60; ++i) {
        all.push_back(std::make_unique<Client>(at.ss_family));
        all.back()->connect(at);
    }
    os::sleep_ms(20);
    for (int i = 0; i < 50; ++i) {
        all.erase(all.begin() + i % static_cast<int>(all.size()));
        os::sleep_ms(1);
    }
    std::erase_if(all, [](auto& c) { return c->state() != 1; });  // those in the queue
    CHECK(!all.empty());
    listener.close();
    for (auto& c : all) CHECK(c->outcome(8000) == -111);  // ECONNREFUSED
}

void test_loopback() {
#ifdef _WIN32
    CHECK(refused_by_full_queue("127.0.0.1", 8) > 0);  // as long as the switch is off
#endif
    os::use_linux_loopback();
    std::vector<const char*> addresses{"127.0.0.1", "::1", "::ffff:127.0.0.1"};
#ifndef __APPLE__  // has only 127.0.0.1
    addresses.push_back("127.8.9.10");
#endif
    for (const char* ip : addresses) {
        // The port was free a moment ago.
        sockaddr_storage at;
        {
            Watched listener;
            if (!listen_at(std::strchr(ip, '.') ? "127.0.0.1" : ip, 1, listener, at)) continue;
        }
        const sockaddr_storage to = local_address(ip, ntohs(reinterpret_cast<sockaddr_in&>(at).sin_port));
        Client client(to.ss_family);
        int64_t e = client.connect(to);
        if (e == 1) e = client.outcome(5000);
        CHECK(e == -111);  // ECONNREFUSED
    }
    CHECK(refused_by_full_queue("127.0.0.1", 8) == 0);
    CHECK(refused_by_full_queue("::1", 8) == 0);
    leave_full_queue();
    // A listener for every address, and for both families.
    for (const char* any : {"0.0.0.0", "::"}) {
        Watched listener;
        sockaddr_storage at;
        if (!listen_at(any, 4, listener, at)) continue;
        const sockaddr_storage to = local_address(any[0] == ':' ? "::1" : "127.0.0.1", ntohs(reinterpret_cast<sockaddr_in&>(at).sin_port));
        Client client(to.ss_family);
        int64_t e = client.connect(to);
        if (e == 1) e = client.outcome(5000);
        CHECK(e == 0);
    }
}

void test_sockets() {
    os::sockets_init();
    sockaddr_storage address{};
    os::set_address_family(address, AF_INET);
    auto& in = reinterpret_cast<sockaddr_in&>(address);
    in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    os::AddressLength length = sizeof in;
    sockaddr_storage from{};
    os::AddressLength from_length = 0;
    char one[2], rest[8];
    const os::SocketBuffer into[] = {{one, 2}, {rest, 8}};
    {
        Watched listener(SOCK_STREAM), client(SOCK_STREAM);
        os::Socket accepted = os::kNoSocket;
        CHECK(bind(listener.socket, reinterpret_cast<sockaddr*>(&in), length) == 0 && listen(listener.socket, 4) == 0);
        CHECK(getsockname(listener.socket, reinterpret_cast<sockaddr*>(&in), &length) == 0 && in.sin_port != 0);
        CHECK(os::socket_accept(listener.socket, accepted, from, from_length) == -11);  // EAGAIN
        listener.changes = client.changes = 0;
        const int64_t e = os::socket_connect(client.socket, reinterpret_cast<sockaddr*>(&in), sizeof in);
        CHECK(e == 0 || e == -115);  // EINPROGRESS
        CHECK(listener.wait([](os::SocketState s) { return s.readable; }));
        CHECK(client.wait([](os::SocketState s) { return s.writable && !s.failed; }));
        CHECK(os::socket_accept(listener.socket, accepted, from, from_length) == 0 && from.ss_family == AF_INET);
        Watched server;
        server.socket = accepted;
        server.start();
        CHECK(os::socket_receive(server.socket, into, 2, 0, nullptr, nullptr, nullptr) == -11);
        server.changes = 0;
        server.events = 0;
        char hello[] = "hel", low[] = "lo";
        const os::SocketBuffer parts[] = {{hello, 3}, {low, 2}};
        CHECK(os::socket_send(client.socket, parts, 2, 0, nullptr, 0) == 5);
        CHECK(server.wait([&](os::SocketState s) { return s.readable && os::socket_available(server.socket) == 5; }));
        CHECK((server.events & 0x11) == 1);
        CHECK(os::socket_receive(server.socket, into, 2, 0, nullptr, nullptr, nullptr) == 5 && !std::memcmp(one, "he", 2) &&
              !std::memcmp(rest, "llo", 3));
        CHECK(os::socket_receive(server.socket, into, 2, 0, nullptr, nullptr, nullptr) == -11);
        server.changes = 0;
        CHECK(os::socket_shutdown(client.socket, false, true) == 0);
        CHECK(server.wait([](os::SocketState s) { return s.readable || s.hung_up; }));
        CHECK(server.events & 0x10);
        CHECK(os::socket_receive(server.socket, into, 2, 0, nullptr, nullptr, nullptr) == 0);  // the end
    }
    {
        // Nobody listens there any more: the connection is refused, and that arrives.
        Watched client(SOCK_STREAM);
        client.changes = 0;
        int64_t e = os::socket_connect(client.socket, reinterpret_cast<sockaddr*>(&in), sizeof in);
        if (e == -115) {
            CHECK(client.wait([&](os::SocketState s) { return s.failed || client.connect_error.load(); }));
            int error = client.connect_error.load();
            os::AddressLength size = sizeof error;
            if (!error) getsockopt(client.socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size);
            e = os::socket_errno(error);
        }
        CHECK(e == -111);  // ECONNREFUSED
    }
    {
        Watched a(SOCK_DGRAM), b(SOCK_DGRAM);
        in.sin_port = 0;
        CHECK(bind(a.socket, reinterpret_cast<sockaddr*>(&in), sizeof in) == 0);
        length = sizeof in;
        CHECK(getsockname(a.socket, reinterpret_cast<sockaddr*>(&in), &length) == 0);
        a.changes = 0;
        char data[] = "datagram";
        const os::SocketBuffer whole{data, 8}, small{rest, 4};
        CHECK(os::socket_send(b.socket, &whole, 1, 0, reinterpret_cast<sockaddr*>(&in), sizeof in) == 8);
        CHECK(a.wait([](os::SocketState s) { return s.readable; }));
        bool truncated = false;
        from_length = sizeof from;
        from = {};
        CHECK(os::socket_receive(a.socket, &small, 1, 0, &from, &from_length, &truncated) == 4 && truncated && !std::memcmp(rest, "data", 4));
        CHECK(from.ss_family == AF_INET);
    }
    test_loopback();
}

void test_text_and_process() {
    const std::string utf8 = "gr\xc3\xbc\xc3\x9f \xe4\xb8\xad \xf0\x9f\x98\x80";
    CHECK(narrow(widen(utf8)) == utf8);
    const std::u16string utf16 = to_utf16(widen(utf8));
    CHECK(utf16 == u"gr\u00fc\u00df \u4e2d \U0001f600" && utf16.size() == 9);
    CHECK(narrow(from_utf16(utf16.data(), utf16.size())) == utf8);
    CHECK(compare_no_case("Accept", "aCCEPT") == 0 && compare_no_case("a", "b") < 0 && compare_no_case("abcX", "ABCy", 3) == 0);

#ifndef _WIN32  // (there set_environment takes the ANSI code page)
    os::set_environment("AXRB_PLATFORM_TEST", "v\xc3\xa4lue");
    CHECK(os::environment(L"AXRB_PLATFORM_TEST") == L"v\u00e4lue");
#endif
    os::set_environment("AXRB_PLATFORM_TEST", "value");
    CHECK(os::environment(L"AXRB_PLATFORM_TEST") == L"value");
    os::set_environment("AXRB_PLATFORM_TEST", nullptr);
    CHECK(os::environment(L"AXRB_PLATFORM_TEST").empty());
    uint8_t random[32] = {}, more[32] = {};
    os::random_bytes(random, sizeof random);
    os::random_bytes(more, sizeof more);
    CHECK(std::memcmp(random, more, sizeof random) != 0);
    const os::MemoryStatus memory = os::memory_status();
    CHECK(memory.total > (uint64_t{1} << 30) && memory.available <= memory.total && memory.process_resident > (1 << 20) &&
          memory.process_resident < memory.total);
    const os::ZoneOffsets offsets = os::zone_offsets();
    CHECK(offsets.standard >= -14 * 3600 && offsets.standard <= 15 * 3600 && offsets.summer - offsets.standard <= 7200);
    CHECK(!os::time_zone().empty() && os::locales().find('_') == std::string::npos);
    CHECK(os::compare_text(u"apple", 5, u"banana", 6) < 0 && os::compare_text(u"b", 1, u"b", 1) == 0);
#if defined(_WIN32) || defined(__APPLE__)  // elsewhere the process may have no language
    CHECK(!os::locales().empty() && os::compare_text(u"B", 1, u"a", 1) > 0);
#endif
    // Taken and in effect, or refused by a Windows that does not know it; twice is no error.
    const bool kept = os::keep_timer_resolution_when_hidden();
    CHECK(os::keep_timer_resolution_when_hidden() == kept);
#ifdef _WIN32
    PROCESS_POWER_THROTTLING_STATE power{PROCESS_POWER_THROTTLING_CURRENT_VERSION};
    if (kept && GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &power, sizeof power))
        CHECK((power.ControlMask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION) && !(power.StateMask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION));
#else
    CHECK(kept);
#endif
    CHECK(os::path_exists(os::program_directory()));
    CHECK(!os::application_data_directory().empty());
    CHECK(os::process_running(os::process_id()) && !os::process_running(0x7ffffffc));

    std::string error;
    CHECK(os::library_open(os::program_directory() + os::library_file_name(L"axrb-no-such"), &error) == nullptr && !error.empty());
#ifdef _WIN32
    void* library = os::library_open(L"kernel32.dll");
    CHECK(library && os::library_symbol(library, "GetTickCount64") && !os::library_symbol(library, "axrb_no_such"));
#else
#ifdef __APPLE__
    void* library = os::library_open(L"/usr/lib/libSystem.B.dylib");
#else
    void* library = os::library_open(L"libc.so.6");
#endif
    CHECK(library && os::library_symbol(library, "getpid") && !os::library_symbol(library, "axrb_no_such"));
    CHECK(os::run_program(L"/bin/sh", {L"-c", L"exit $#", L"a b", L"1", L"2 3"}) == 2);
    CHECK(os::run_program(L"/no/such/program", {}, &error) == -1);
#endif
    if (library) os::library_close(library);
}

}  // namespace

int main() {
#ifndef _WIN32
    faults::install([](uint64_t, bool) { return false; });
#endif
    const struct {
        const char* name;
        void (*test)();
    } tests[] = {
        {"time", test_time},       {"events", test_events}, {"locks", test_locks}, {"threads", test_threads},
        {"faults", test_faults},   {"atomics", test_atomics}, {"pages", test_pages}, {"code", test_code},
        {"files", test_files},     {"file reads", test_file_reads}, {"file read-ahead", test_file_read_ahead},
        {"quick queries", test_quick_queries}, {"guest paths", test_guest_paths},
        {"sockets", test_sockets}, {"text and process", test_text_and_process},
#ifdef _WIN32
        {"directory watch", test_directory_watch},
#endif
    };
    for (const auto& t : tests) {
        const int before = failures.load();
        const int64_t start = now_ns();
        t.test();
        std::printf("%s %s (%lld ms)\n", failures.load() == before ? "ok  " : "FAIL", t.name, static_cast<long long>((now_ns() - start) / kMs));
        std::fflush(stdout);
    }
    if (failures.load()) return 1;
    std::puts("PLATFORM_PASS");
    return 0;
}
