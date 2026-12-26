// HLE runtime test: code for the store of translated code (src/code_store.h).
// An ARM64 shared library built with the NDK; test_code_store.py runs it again
// and again as
//   axrb-direct --hle libaxrb_code_store_test.so --hle-entry axrb_code_store_test
// and compares. It prints what its functions return as a hash that is the same
// in every run, however their code came to be, and "code store test: N
// failure(s)". The parts that write code write different code in every run, to
// the same addresses. CODE_STORE_TEST_FOLDER is the store's folder on the host,
// which must be out of reach, and CODE_STORE_TEST_WAIT_MS how long to stay
// before the end, for the store to be written. CODE_STORE_TEST_CRASH=1 has it
// call address 16 after that.

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <utility>

namespace {

int failures = 0;
#define CHECK(condition)                                         \
    do {                                                         \
        if (!(condition)) {                                      \
            ++failures;                                          \
            printf("FAIL line %d: %s\n", __LINE__, #condition);  \
        }                                                        \
    } while (0)

// --- many functions, each with code of its own --------------------------------

struct Context {
    uint64_t words[64];
    double numbers[16];
    float lanes[8][4];
    std::atomic<uint64_t> counter;
    std::atomic<uint32_t> small;
};

template <int N>
__attribute__((noinline)) uint64_t work(uint64_t seed, Context& c) {
    uint64_t x = seed * (0x9E3779B97F4A7C15ull + 2 * N) + N;
    for (int i = 0; i < 3 + N % 5; ++i) {
        const uint64_t w = c.words[(x >> 7) & 63];
        if constexpr (N % 3 == 0) x = (x ^ w) + (x >> (1 + N % 29));
        if constexpr (N % 3 == 1) x = x * (w | 1) - static_cast<uint32_t>(x + N);
        if constexpr (N % 3 == 2) x = w > x ? x + N * 77 : __builtin_bswap64(x) ^ w;
        c.words[(x >> 13) & 63] += x;
    }
    switch ((x >> 5) % (4 + N % 9)) {
        case 0: x += N; break;
        case 1: x ^= 0x5555 + N; break;
        case 2: x = ~x; break;
        case 3: c.numbers[N % 16] = c.numbers[(N + 3) % 16] * 0.5 + static_cast<double>(x & 0xffff); break;
        case 4: x -= c.counter.fetch_add(N + 1, std::memory_order_acq_rel) & 0xff; break;
        case 5: {
            uint32_t expected = c.small.load(std::memory_order_acquire);
            while (!c.small.compare_exchange_weak(expected, expected * 3 + N)) {}
            x += expected;
            break;
        }
        case 6:
            for (int i = 0; i < 4; ++i) c.lanes[N % 8][i] = c.lanes[(N + 1) % 8][i] * 0.25f + static_cast<float>((x >> (8 * i)) & 0xff);
            break;
        case 7: memcpy(&c.words[N % 32], &c.words[32 + N % 16], 8 * (1 + N % 16)); break;
        default: x = x / (N + 3) + static_cast<uint64_t>(c.numbers[N % 16] > 100.0);
    }
    return x;
}

using Work = uint64_t (*)(uint64_t, Context&);
constexpr int kFunctions = 1500;
template <int... N>
const Work* table(std::integer_sequence<int, N...>) {
    static const Work functions[] = {work<N>...};
    return functions;
}

uint64_t run_all(int step) {
    const Work* functions = table(std::make_integer_sequence<int, kFunctions>{});
    Context c{};
    uint64_t hash = 0;
    for (uint64_t i = 0; i < 64; ++i) c.words[i] = i * 0x123456789ABCDEFull;
    for (int i = 0; i < kFunctions; i += step) hash = (hash ^ functions[i](hash + static_cast<uint64_t>(i), c)) * 0x100000001B3ull;
    for (const uint64_t w : c.words) hash = (hash ^ w) * 0x100000001B3ull;
    for (const double d : c.numbers) hash = (hash ^ static_cast<uint64_t>(static_cast<int64_t>(d))) * 0x100000001B3ull;
    for (const auto& lane : c.lanes)
        for (const float f : lane) hash = (hash ^ static_cast<uint64_t>(static_cast<int64_t>(f * 16))) * 0x100000001B3ull;
    return hash ^ c.counter.load() ^ c.small.load();
}

// --- code that is written --------------------------------------------------------

uint32_t mov_w0(uint32_t value) { return 0x52800000u | (value & 0xffff) << 5; }
constexpr uint32_t kRet = 0xd65f03c0u;

// Returns `value` + 1, in two blocks.
void write_function(uint32_t* at, uint32_t value) {
    const uint32_t code[] = {mov_w0(value), 0x14000002u, 0xd4200000u, 0x11000400u, kRet};  // mov; b +8; brk; add w0, w0, #1; ret
    memcpy(at, code, sizeof code);
    __builtin___clear_cache(reinterpret_cast<char*>(at), reinterpret_cast<char*>(at) + sizeof code);
}

void anonymous_code(uint32_t run) {
    const size_t page = 4096;
    void* at = mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(at != MAP_FAILED);
    for (uint32_t i = 0; i < 40; ++i) {
        CHECK(mprotect(at, page, PROT_READ | PROT_WRITE) == 0);
        write_function(static_cast<uint32_t*>(at), run + i);
        CHECK(mprotect(at, page, PROT_READ | PROT_EXEC) == 0);
        CHECK(reinterpret_cast<uint32_t (*)()>(at)() == ((run + i) & 0xffff) + 1);
    }
    // Writable all the time.
    CHECK(mprotect(at, page, PROT_READ | PROT_WRITE | PROT_EXEC) == 0);
    for (uint32_t i = 0; i < 40; ++i) {
        write_function(static_cast<uint32_t*>(at), run * 3 + i);
        CHECK(reinterpret_cast<uint32_t (*)()>(at)() == ((run * 3 + i) & 0xffff) + 1);
    }
    munmap(at, page);
}

// A file with code, mapped as a library's is, at one address with one content
// after the other: the runtime cannot tell it from a library.
void file_code(uint32_t run) {
    // Other instances have the same folder.
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    char path[96];
    snprintf(path, sizeof path, "/data/local/tmp/code_store_test-%d-%lld.bin", getpid(), now.tv_sec * 1000000000ll + now.tv_nsec);
    void* place = mmap(nullptr, 65536, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(place != MAP_FAILED);
    for (uint32_t i = 0; i < 12; ++i) {
        uint32_t code[1024] = {};
        write_function(code, run * 5 + i);
        unlink(path);
        const int file = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(file >= 0 && write(file, code, sizeof code) == static_cast<ssize_t>(sizeof code));
        void* at = mmap(place, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, file, 0);
        close(file);
        CHECK(at == place);
        for (int again = 0; again < 3; ++again) CHECK(reinterpret_cast<uint32_t (*)()>(at)() == ((run * 5 + i) & 0xffff) + 1);
        if (i % 3 == 2) CHECK(mmap(place, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == place);
    }
    unlink(path);
    munmap(place, 65536);
}

// A file's code, the same in every run, so that it comes from the store; then
// memory that the app writes takes its place, at first with the same code. No
// block of the store may be used for that, or outlive the next change.
void replaced_code(uint32_t run) {
    char path[96];
    snprintf(path, sizeof path, "/data/local/tmp/code_store_replaced-%d-%u.bin", getpid(), run);
    const int file = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    uint32_t words[1024] = {};
    write_function(words, 4711);
    CHECK(file >= 0 && write(file, words, sizeof words) == static_cast<ssize_t>(sizeof words));
    void* place = mmap(nullptr, 65536, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(place != MAP_FAILED);
    const auto call = [&] { return reinterpret_cast<uint32_t (*)()>(place)(); };
    for (uint32_t i = 0; i < 6; ++i) {
        CHECK(mmap(place, 4096, PROT_READ | PROT_EXEC, (i % 3 == 2 ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED, file, 0) == place);
        for (int again = 0; again < 3; ++again) CHECK(call() == 4712);
        if (i % 2) CHECK(munmap(place, 4096) == 0);
        CHECK(mmap(place, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == place);
        for (uint32_t change = 0; change < 5; ++change) {
            const uint32_t value = change % 2 ? (run * 7 + i * 8 + change) & 0xffff : 4711;
            CHECK(mprotect(place, 4096, PROT_READ | PROT_WRITE) == 0);
            write_function(static_cast<uint32_t*>(place), value);
            CHECK(mprotect(place, 4096, PROT_READ | PROT_EXEC) == 0);
            for (int again = 0; again < 2; ++again) CHECK(call() == value + 1);
        }
    }
    close(file);
    unlink(path);
    munmap(place, 65536);
}

__attribute__((noinline, aligned(4096))) uint32_t patched() {
    uint32_t value;
    asm volatile("mov %w0, #1234" : "=r"(value));
    return value + 1;
}

// This library's own code, changed and changed back as hooks do.
void patched_library(uint32_t run) {
    auto* code = reinterpret_cast<uint32_t*>(&patched);
    CHECK(patched() == 1235);
    uint32_t* move = nullptr;
    for (int i = 0; i < 8 && !move; ++i)
        if ((code[i] & 0xffffffe0u) == mov_w0(1234)) move = &code[i];
    CHECK(move);
    if (!move) return;
    const uint32_t original = *move;
    void* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(code) & ~uintptr_t{4095});
    for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t value = 2000 + run % 1000 + i;
        for (const uint32_t word : {mov_w0(value) | (original & 31), original}) {
            CHECK(mprotect(page, 4096, PROT_READ | PROT_WRITE) == 0);
            *move = word;
            CHECK(mprotect(page, 4096, PROT_READ | PROT_EXEC) == 0);
            __builtin___clear_cache(reinterpret_cast<char*>(move), reinterpret_cast<char*>(move + 1));
            CHECK(patched() == (word == original ? 1235 : value + 1));
        }
    }
}

// The driver changes this number in the library file, and nothing else.
__attribute__((noinline)) uint32_t version() {
    uint32_t value;
    asm volatile("mov %w0, #0x4321" : "=r"(value));
    return value;
}

// The store holds code that runs natively: nothing the app can name leads to it.
void out_of_reach(std::string folder) {
    const auto unreachable = [](const std::string& path) {
        if (DIR* found = opendir(path.c_str())) {
            printf("FAIL: %s can be opened\n", path.c_str());
            closedir(found);
            ++failures;
        }
        const std::string file = path + "/planted";
        const int made = open(file.c_str(), O_RDWR | O_CREAT, 0600);
        if (made >= 0) {
            printf("FAIL: %s can be made\n", file.c_str());
            close(made);
            ++failures;
        }
    };
    for (const char* place : {"/code-cache", "/../code-cache", "/data/../code-cache", "/data/../../code-cache", "/data/local/tmp/../../../../code-cache",
                              "/sdcard/../code-cache", "/storage/emulated/0/../code-cache", "/storage/emulated/0/../../../code-cache"})
        unreachable(place);
    const char* const link = "/data/local/tmp/code_store_link";
    std::string slashes = folder, mounted = folder;
    for (char& c : slashes)
        if (c == '\\') c = '/';
    if (folder.size() > 2) mounted = std::string("/") + folder[0] + slashes.substr(2);  // /c/...
    for (const std::string& target : {std::string("../../../code-cache"), std::string("/data/../code-cache"), folder, slashes, mounted, "/" + slashes,
                                      "//?/" + slashes, "\\\\?\\" + folder, "\\??\\" + folder}) {
        unreachable(target);
        unlink(link);
        if (symlink(target.c_str(), link) == 0) unreachable(link);
    }
    unlink(link);
    // Nor by a name Windows would take apart itself.
    for (const char* place : {"/data/..\\code-cache", "/data/local\\..\\..\\code-cache", "/data/local/tmp/..\\..\\..\\..\\code-cache", "/data/.. /code-cache",
                              "/data/.. ./code-cache"})
        unreachable(place);
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_code_store_test() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    const uint32_t run = static_cast<uint32_t>(now.tv_nsec / 1000 ^ now.tv_sec) & 0x3fff;

    const uint64_t all = run_all(1);
    CHECK(run_all(1) == all);

    // Threads that live only for a moment, each with a translator of its own.
    static const uint64_t some = run_all(7);
    static std::atomic<int> wrong{0};
    for (int round = 0; round < 5; ++round) {
        pthread_t threads[10];
        for (pthread_t& t : threads) CHECK(pthread_create(&t, nullptr, [](void*) -> void* {
            if (run_all(7) != some) ++wrong;
            return nullptr;
        }, nullptr) == 0);
        for (pthread_t t : threads) pthread_join(t, nullptr);
    }
    CHECK(wrong == 0);

    for (int i = 0; i < 3; ++i) {
        anonymous_code(run + i);
        file_code(run + i);
        replaced_code(run + i);
        patched_library(run + i);
    }
    CHECK(run_all(1) == all);
    if (const char* folder = getenv("CODE_STORE_TEST_FOLDER")) out_of_reach(folder);
    if (const char* wait = getenv("CODE_STORE_TEST_WAIT_MS")) usleep(static_cast<useconds_t>(atoi(wait)) * 1000);
    if (const char* crash = getenv("CODE_STORE_TEST_CRASH"); crash && *crash == '1') reinterpret_cast<void (*)()>(16)();
    printf("version %x\n", version());
    printf("hash %016llx\n", static_cast<unsigned long long>(all));
    printf("code store test: %d failure(s)\n", failures);
    return failures;
}
