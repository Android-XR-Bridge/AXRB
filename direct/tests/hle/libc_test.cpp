// HLE runtime test: an ARM64 shared library exercising the host libc the way
// game engines do. Built with the NDK (static libc++, so C++ runtime code runs
// as guest code too); run with
//   axrb-direct --hle libhle_test.so --hle-entry axrb_test
// It prints one line per check and returns the number of failures.

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <setjmp.h>
#include <signal.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <zlib.h>

#include <atomic>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;
void check(bool ok, const char* what);

int sign(int v) { return (v > 0) - (v < 0); }

// The memory and string routines against plain loops: every short length, at
// different alignments, and up to the end of a page that has none behind it.
void string_routines() {
    using Bytes = unsigned char;
    const long page = sysconf(_SC_PAGESIZE);
    auto* const map = static_cast<Bytes*>(mmap(nullptr, 6 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    mprotect(map + 2 * page, page, PROT_NONE);
    mprotect(map + 5 * page, page, PROT_NONE);
    Bytes* const end_a = map + 2 * page;  // the unreadable pages start here
    Bytes* const end_b = map + 5 * page;
    unsigned random = 1;
    const auto next = [&] { return random = random * 1103515245u + 12345u, (random >> 16) & 0x7fff; };
    // (Calls through pointers: the compiler must not know the functions.)
    void* (*volatile copy)(void*, const void*, size_t) = memcpy;
    void* (*volatile move)(void*, const void*, size_t) = memmove;
    void* (*volatile fill)(void*, int, size_t) = memset;
    int (*volatile compare)(const void*, const void*, size_t) = memcmp;
    const void* (*volatile find)(const void*, int, size_t) = memchr;
    size_t (*volatile length)(const char*) = strlen;
    int (*volatile string_compare)(const char*, const char*) = strcmp;
    int (*volatile string_compare_n)(const char*, const char*, size_t) = strncmp;
    const char* (*volatile string_find)(const char*, int) = strchr;
    char* (*volatile string_copy)(char*, const char*) = strcpy;

    bool copies = true, moves = true, fills = true, compares = true, finds = true;
    for (size_t n = 0; n <= 300; ++n) {
        for (int round = 0; round < 6; ++round) {
            // The source or the destination ends with its page.
            Bytes* const s = end_a - n - (round & 1 ? 0 : next() % 40);
            Bytes* const d = end_b - n - (round & 2 ? 0 : next() % 40);
            for (size_t i = 0; i < n; ++i) s[i] = static_cast<Bytes>(next());
            const Bytes before = d[-1];
            copies &= copy(d, s, n) == d && d[-1] == before;
            for (size_t i = 0; i < n; ++i) copies &= d[i] == s[i];

            compares &= compare(s, d, n) == 0;
            if (n) {
                const size_t at = next() % n;
                const Bytes old = d[at];
                d[at] = static_cast<Bytes>(old + 1 + next() % 255);
                compares &= sign(compare(s, d, n)) == sign(static_cast<int>(s[at]) - static_cast<int>(d[at]));
                const Bytes wanted = d[at];
                size_t first = 0;
                while (d[first] != wanted) ++first;
                finds &= find(d, wanted, n) == d + first;
                for (size_t i = 0; i < n; ++i)
                    if (d[i] == 7) d[i] = 8;
                finds &= find(d, 7, n) == nullptr;
            }

            const int value = static_cast<int>(next()) * 257;
            fills &= fill(d, value, n) == d && d[-1] == before;
            for (size_t i = 0; i < n; ++i) fills &= d[i] == static_cast<Bytes>(value);

            // Overlapping, by any distance in both directions.
            const long distance = static_cast<long>(next() % 81) - 40;
            Bytes* const from = map + page + 100;
            std::vector<Bytes> expected(n);
            for (size_t i = 0; i < n; ++i) expected[i] = from[i] = static_cast<Bytes>(next());
            moves &= move(from + distance, from, n) == from + distance;
            for (size_t i = 0; i < n; ++i) moves &= from[distance + static_cast<long>(i)] == expected[i];
        }
    }
    check(copies, "memcpy: every length to 300");
    check(moves, "memmove: overlapping");
    check(fills, "memset: every length to 300");
    check(compares, "memcmp: every length to 300");
    check(finds, "memchr: every length to 300");

    bool lengths = true, orders = true, limited = true, searches = true, duplicates = true;
    for (size_t n = 0; n <= 200; ++n) {
        for (int round = 0; round < 8; ++round) {
            // Strings of n characters whose terminator may be the page's last byte.
            char* const a = reinterpret_cast<char*>(end_a) - n - 1 - (round & 1 ? 0 : next() % 40);
            char* const b = reinterpret_cast<char*>(end_b) - n - 1 - (round & 2 ? 0 : next() % 40);
            for (size_t i = 0; i < n; ++i) a[i] = b[i] = static_cast<char>(1 + next() % 255);
            a[n] = b[n] = 0;
            lengths &= length(a) == n;
            orders &= string_compare(a, b) == 0;
            limited &= string_compare_n(a, b, n + 50) == 0 && string_compare_n(a, b, n) == 0;
            if (n) {
                const size_t at = next() % n;
                const char old = b[at];
                b[at] = round & 4 ? 0 : static_cast<char>(static_cast<unsigned char>(old) % 255 + 1);
                const int expected = sign(static_cast<int>(static_cast<Bytes>(a[at])) - static_cast<int>(static_cast<Bytes>(b[at])));
                orders &= sign(string_compare(a, b)) == expected && sign(string_compare(b, a)) == -expected;
                limited &= sign(string_compare_n(a, b, at + 1)) == expected && string_compare_n(a, b, at) == 0 &&
                           sign(string_compare_n(a, b, at + 20)) == expected;
                b[at] = old;
                size_t first = 0;
                while (a[first] != a[at]) ++first;
                searches &= string_find(a, a[at]) == a + first;
            }
            searches &= string_find(a, 0) == a + n;
            for (size_t i = 0; i < n; ++i)
                if (a[i] == 'q') a[i] = 'r';
            searches &= string_find(a, 'q') == nullptr;
            char* const target = reinterpret_cast<char*>(map + 3 * page + 64 + next() % 16);
            target[-1] = 'L';
            target[n + 1] = 'R';
            duplicates &= string_copy(target, a) == target && target[-1] == 'L' && target[n + 1] == 'R';
            for (size_t i = 0; i <= n; ++i) duplicates &= target[i] == a[i];
        }
    }
    check(lengths, "strlen: to the end of a page");
    check(orders, "strcmp: differences and ends anywhere");
    check(limited, "strncmp: differences, ends and limits anywhere");
    check(searches, "strchr: found, not found and the terminator");
    check(duplicates, "strcpy: nothing beyond the terminator");
    munmap(map, 6 * page);
}

void check(bool ok, const char* what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

void check_str(const char* got, const char* want, const char* what) {
    const bool ok = strcmp(got, want) == 0;
    if (!ok) printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got, want);
    else printf("ok   %s\n", what);
    if (!ok) ++failures;
}

struct Constructed {
    int value = 0;
    Constructed() { value = 42; }
};
Constructed g_constructed;

__thread int t_value = 7;
thread_local std::string t_string = "thread";

int compare_ints(const void* a, const void* b) { return *static_cast<const int*>(a) - *static_cast<const int*>(b); }

std::string vformat(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char buffer[256];
    vsnprintf(buffer, sizeof buffer, fmt, args);
    va_end(args);
    return buffer;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_test(int argc, char** argv, char**) {
    printf("hle test: argc %d, argv[0] %s\n", argc, argc > 0 ? argv[0] : "?");
    check(g_constructed.value == 42, "static constructors ran");

    // Formatting.
    char buffer[256];
    snprintf(buffer, sizeof buffer, "%d %5.2f %s %x %lld %c %%", -12, 3.14159, "str", 255u, -9000000000ll, 'z');
    check_str(buffer, "-12  3.14 str ff -9000000000 z %", "snprintf mixed");
    snprintf(buffer, sizeof buffer, "%08.3e|%-6s|%+d|%p", 12345.678, "ab", 5, reinterpret_cast<void*>(0x1234));
    check_str(buffer, "1.235e+04|ab    |+5|0x1234", "snprintf flags");
    snprintf(buffer, sizeof buffer, "%Lf %zu %hhd", 2.5L, sizeof(long), 300);
    check_str(buffer, "2.500000 8 44", "snprintf long double, size_t, char");
    check_str(vformat("%s-%d-%.1f", "v", 3, 0.25).c_str(), "v-3-0.2", "vsnprintf (va_list)");
    snprintf(buffer, sizeof buffer, "%d %d %d %d %d %d %d %d %d %d", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
    check_str(buffer, "1 2 3 4 5 6 7 8 9 10", "snprintf with stack arguments");
    snprintf(buffer, sizeof buffer, "%ls", L"wide");
    check_str(buffer, "wide", "%ls");
    int a = 0, b = 0;
    char word[32];
    double d = 0;
    check(sscanf("17 0x1f word 2.5", "%d %x %31s %lf", &a, &b, word, &d) == 4 && a == 17 && b == 31 && strcmp(word, "word") == 0 && d == 2.5,
          "sscanf");

    // Strings and conversions.
    check(strtol("  -0x10", nullptr, 0) == -16, "strtol hex");
    check(strtoull("18446744073709551615", nullptr, 10) == 18446744073709551615ull, "strtoull max");
    errno = 0;
    strtol("99999999999999999999", nullptr, 10);
    check(errno == ERANGE, "strtol overflow sets ERANGE");
    check(fabs(strtod("1e-3", nullptr) - 0.001) < 1e-12, "strtod");
    check(strlen("hello") == 5 && strcmp("a", "b") < 0 && strstr("haystack", "st") != nullptr, "string basics");
    check(wcslen(L"wide") == 4 && sizeof(wchar_t) == 4, "wchar_t is 32-bit");

    // Memory.
    std::vector<void*> blocks;
    for (int i = 0; i < 1000; ++i) blocks.push_back(malloc(16 + i * 7));
    bool distinct = true;
    for (size_t i = 1; i < blocks.size(); ++i) distinct &= blocks[i] != blocks[i - 1];
    for (void* p : blocks) free(p);
    check(distinct, "malloc/free 1000 blocks");
    void* aligned = nullptr;
    check(posix_memalign(&aligned, 4096, 100) == 0 && (reinterpret_cast<uintptr_t>(aligned) & 4095) == 0, "posix_memalign");
    free(aligned);
    check(reinterpret_cast<uintptr_t>(malloc(8)) < (1ull << 39), "heap pointers below 2^39");
    void* m = mmap(nullptr, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(m != MAP_FAILED && (memset(m, 1, 1 << 20), munmap(m, 1 << 20) == 0), "mmap/munmap");

    // qsort (comparator is guest code).
    int values[] = {5, 3, 9, 1, 7};
    qsort(values, 5, sizeof(int), compare_ints);
    check(values[0] == 1 && values[4] == 9, "qsort with a guest comparator");

    // C++: exceptions unwind through guest frames (libunwind uses dl_iterate_phdr).
    bool caught = false;
    try {
        throw std::runtime_error("boom");
    } catch (const std::exception& e) {
        caught = strcmp(e.what(), "boom") == 0;
    }
    check(caught, "C++ exception thrown and caught");
    std::map<std::string, int> map{{"a", 1}, {"b", 2}};
    check(map["b"] == 2, "std::map");

    // Threads, TLS, mutex, condition variable.
    t_value = 1;
    std::atomic<int> counter{0};
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    long shared = 0;
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&] {
            if (t_value != 7 || t_string != "thread") {
                printf("     thread TLS: t_value %d, t_string \"%s\" (%zu)\n", t_value, t_string.c_str(), t_string.size());
                counter += 1000;
            }
            t_value = 3;
            for (int k = 0; k < 10000; ++k) {
                pthread_mutex_lock(&mutex);
                ++shared;
                pthread_mutex_unlock(&mutex);
            }
            ++counter;
        });
    for (auto& t : threads) t.join();
    check(counter == 8, "8 threads with fresh TLS");
    check(shared == 80000, "mutex contention");
    check(t_value == 1, "main thread TLS unchanged");

    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    bool ready = false;
    std::thread waiter([&] {
        pthread_mutex_lock(&mutex);
        while (!ready) pthread_cond_wait(&cond, &mutex);
        pthread_mutex_unlock(&mutex);
    });
    usleep(10000);
    pthread_mutex_lock(&mutex);
    ready = true;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&mutex);
    waiter.join();
    check(true, "condition variable");

    pthread_key_t key;
    pthread_key_create(&key, nullptr);
    pthread_setspecific(key, reinterpret_cast<void*>(0x55));
    void* other = nullptr;
    std::thread([&] { other = pthread_getspecific(key); }).join();
    check(pthread_getspecific(key) == reinterpret_cast<void*>(0x55) && other == nullptr, "pthread keys");

    static pthread_once_t once = PTHREAD_ONCE_INIT;
    static int once_count = 0;
    pthread_once(&once, [] { ++once_count; });
    pthread_once(&once, [] { ++once_count; });
    check(once_count == 1, "pthread_once");

    sem_t sem;
    sem_init(&sem, 0, 0);
    std::thread poster([&] { sem_post(&sem); });
    sem_wait(&sem);
    poster.join();
    check(true, "semaphore");

    pthread_attr_t attr;
    pthread_getattr_np(pthread_self(), &attr);
    void* stack_base = nullptr;
    size_t stack_size = 0;
    pthread_attr_getstack(&attr, &stack_base, &stack_size);
    int local = 0;
    check(reinterpret_cast<char*>(&local) > static_cast<char*>(stack_base) &&
              reinterpret_cast<char*>(&local) < static_cast<char*>(stack_base) + stack_size,
          "pthread_getattr_np covers the main stack");

    // Files.
    const char* path = "/data/local/tmp/hle_test.txt";
    FILE* f = fopen(path, "w");
    check(f != nullptr, "fopen for writing");
    if (f) {
        fprintf(f, "line %d\nsecond\n", 1);
        fclose(f);
    }
    f = fopen(path, "r");
    char line[64] = {};
    check(f && fgets(line, sizeof line, f) && strcmp(line, "line 1\n") == 0, "fgets");
    if (f) fclose(f);
    struct stat st{};
    check(stat(path, &st) == 0 && st.st_size == 14, "stat size");
    check(unlink(path) == 0 && access(path, F_OK) != 0 && errno == ENOENT, "unlink + ENOENT");
    check(open("/nonexistent/x", O_RDONLY) < 0 && errno == ENOENT, "open missing file");

    // Time.
    timespec t1{}, t2{};
    clock_gettime(CLOCK_MONOTONIC, &t1);
    usleep(20000);
    clock_gettime(CLOCK_MONOTONIC, &t2);
    const long elapsed = (t2.tv_sec - t1.tv_sec) * 1000 + (t2.tv_nsec - t1.tv_nsec) / 1000000;
    check(elapsed >= 15 && elapsed < 500, "usleep/clock_gettime");
    time_t epoch = 86400 * 365;
    tm gm{};
    gmtime_r(&epoch, &gm);
    strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M:%S", &gm);
    check_str(buffer, "1971-01-01 00:00:00", "gmtime_r + strftime");
    check(timegm(&gm) == epoch, "timegm");

    // Dynamic linking.
    void* self = dlopen("libhle_test.so", RTLD_NOW | RTLD_NOLOAD);
    check(self != nullptr && dlsym(self, "axrb_test") == reinterpret_cast<void*>(&axrb_test), "dlopen/dlsym self");
    Dl_info info{};
    check(dladdr(reinterpret_cast<void*>(&axrb_test), &info) && info.dli_sname && strcmp(info.dli_sname, "axrb_test") == 0,
          "dladdr");
    int libraries = 0;
    dl_iterate_phdr([](dl_phdr_info*, size_t, void* count) { return ++*static_cast<int*>(count), 0; }, &libraries);
    check(libraries >= 1, "dl_iterate_phdr");
    check(dlsym(RTLD_DEFAULT, "malloc") != nullptr, "dlsym(RTLD_DEFAULT, malloc)");
    // The main program's handle (libloading's Library::this()): not null, not
    // a pseudo handle, searches the global group, and closes.
    dlerror();
    void* program = dlopen(nullptr, RTLD_LAZY);
    check(program != nullptr && program != RTLD_DEFAULT && program != RTLD_NEXT && program != self && dlerror() == nullptr,
          "dlopen(NULL)");
    check(dlopen(nullptr, RTLD_NOW | RTLD_NOLOAD) == program, "dlopen(NULL) is stable");
    check(dlsym(program, "malloc") == dlsym(RTLD_DEFAULT, "malloc") && dlsym(program, "JNI_GetCreatedJavaVMs") != nullptr,
          "dlsym(dlopen(NULL)) finds the global group");
    check(dlsym(program, "axrb_test") == nullptr && dlerror() != nullptr && dlerror() == nullptr,
          "dlsym(dlopen(NULL)) skips local libraries; dlerror reports once");
    check(dlclose(program) == 0 && dlerror() == nullptr, "dlclose(dlopen(NULL))");
    check(dlopen("libaxrb_no_such_library.so", RTLD_NOW) == nullptr, "dlopen of a missing library");
    const char* why = dlerror();
    check(why && strstr(why, "libaxrb_no_such_library.so") && dlerror() == nullptr, "dlerror after a failed dlopen");

    // Math.
    check(fabs(sin(1.0) - 0.8414709848) < 1e-9 && fabs(powf(2.0f, 10.0f) - 1024.0f) < 1e-3f, "libm");

    // setjmp/longjmp (guest code in the libc companion).
    static jmp_buf jump;
    volatile int jumped = 0;
    if (setjmp(jump) == 0) {
        jumped = 1;
        longjmp(jump, 5);
    } else {
        jumped += 10;
    }
    check(jumped == 11, "setjmp/longjmp");
    static sigjmp_buf sigjump;
    sigset_t blocked, current;
    sigemptyset(&blocked);
    if (sigsetjmp(sigjump, 1) == 0) {
        sigaddset(&blocked, SIGUSR1);
        sigprocmask(SIG_BLOCK, &blocked, nullptr);
        siglongjmp(sigjump, 1);
    }
    sigprocmask(SIG_BLOCK, nullptr, &current);
    check(!sigismember(&current, SIGUSR1), "siglongjmp restores the signal mask");

    // fenv (the guest's FPCR).
    fesetround(FE_DOWNWARD);
    const double down = rint(2.5);
    fesetround(FE_TONEAREST);
    check(down == 2.0 && rint(2.5) == 2.0 && rint(3.5) == 4.0 && fegetround() == FE_TONEAREST, "fesetround");

    // Short and long copies (companion and host paths).
    std::vector<char> big(100000, 'x'), copy(100000);
    memcpy(copy.data(), big.data(), big.size());
    char small[40];
    memcpy(small, "0123456789012345678901234567890123456789", 40);
    check(copy[99999] == 'x' && small[39] == '9' && memcmp(copy.data(), big.data(), big.size()) == 0, "memcpy short and long");
    string_routines();
    std::string long_string(5000, 'y');
    check(strlen(long_string.c_str()) == 5000, "strlen long");

    // zlib (host): raw deflate stream round trip, as zip readers use it.
    {
        std::string text;
        for (int i = 0; i < 200; ++i) text += "{\"name\": \"OculusXRPlugin\", \"libraryName\": \"OculusXRPlugin\"}\n";
        std::vector<unsigned char> packed(text.size() + 64), unpacked(text.size());
        z_stream d{};
        deflateInit2(&d, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
        d.next_in = reinterpret_cast<Bytef*>(text.data());
        d.avail_in = static_cast<uInt>(text.size());
        d.next_out = packed.data();
        d.avail_out = static_cast<uInt>(packed.size());
        const int dr = deflate(&d, Z_FINISH);
        const size_t packed_size = d.total_out;
        deflateEnd(&d);
        z_stream s{};
        inflateInit2(&s, -15);
        s.next_in = packed.data();
        s.avail_in = static_cast<uInt>(packed_size);
        s.next_out = unpacked.data();
        s.avail_out = static_cast<uInt>(unpacked.size());
        const int ir = inflate(&s, Z_FINISH);
        const size_t out = s.total_out;
        inflateEnd(&s);
        check(dr == Z_STREAM_END && ir == Z_STREAM_END && out == text.size() &&
                  memcmp(unpacked.data(), text.data(), text.size()) == 0,
              "zlib raw deflate/inflate");
    }

    // Environment.
    setenv("AXRB_TEST", "yes", 1);
    check(getenv("AXRB_TEST") && strcmp(getenv("AXRB_TEST"), "yes") == 0, "setenv/getenv");

    printf("hle test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures;
}
