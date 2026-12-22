// HLE runtime microbenchmark: nanoseconds per operation of what guest code
// does most often across the boundary (host calls, the libc companion, libm,
// the heap, locks) and inside translated code (calls, indirect branches,
// loops). An ARM64 shared library built with the NDK; run with
//   axrb-direct --hle libaxrb_hle_bench.so --hle-entry axrb_hle_bench
// (direct/tools/hle/microbench.py builds a table of two runtimes from it).
// Every figure is the fastest of many short batches, so other programs on the
// computer disturb it little. It is not a frame time.

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <initializer_list>

namespace {

inline uint64_t ticks() {
    uint64_t v;
    __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
template <class T>
inline void keep(const T& v) {
    __asm__ volatile("" : : "r,m"(v) : "memory");
}
inline void keepf(float v) { __asm__ volatile("" : : "w"(v)); }
inline void keepd(double v) { __asm__ volatile("" : : "w"(v)); }

// The fastest of `batches` batches of `n` runs of `body`, in ns per run.
template <class F>
void bench(const char* name, int n, F body, int batches = 60) {
    for (int i = 0; i < 2; ++i) body(n);  // translated and warm
    uint64_t best = ~0ull;
    for (int b = 0; b < batches; ++b) {
        const uint64_t t0 = ticks();
        body(n);
        const uint64_t t1 = ticks();
        if (t1 - t0 < best) best = t1 - t0;
    }
    printf("bench %-22s %9.2f\n", name, static_cast<double>(best) * 1e9 / 19200000.0 / n);
    fflush(stdout);
}

alignas(64) char src[1 << 16], dst[1 << 16];

struct Base {
    virtual ~Base() = default;
    virtual int f(int x) = 0;
};
template <int K>
struct Derived : Base {
    __attribute__((noinline)) int f(int x) override { return x + K; }
};
__attribute__((noinline)) int leaf(int x) {
    __asm__ volatile("" : "+r"(x));
    return x + 1;
}
__attribute__((noinline)) int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
int compare_ints(const void* a, const void* b) { return *static_cast<const int*>(a) - *static_cast<const int*>(b); }

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_hle_bench(int, char**, char**) {
    for (size_t i = 0; i < sizeof src; ++i) src[i] = static_cast<char>('a' + i % 23);
    volatile int seed = 3;
    volatile float fseed = 0.7f;
    volatile double dseed = 0.7;

    // The boundary itself: a host function with next to nothing to do.
    bench("host-call ffs", 20000, [&](int n) { int (*volatile f)(int) = ffs; for (int i = 0; i < n; ++i) keep(f(i)); });
    bench("host-call fabsf-like", 20000, [&](int n) { float (*volatile f)(float) = logbf; for (int i = 0; i < n; ++i) keepf(f(fseed)); });
    bench("host-call plt getppid", 20000, [&](int n) { for (int i = 0; i < n; ++i) keep(syscall(SYS_getppid)); });

    bench("sincosf", 20000, [&](int n) { float s, c, x = fseed; for (int i = 0; i < n; ++i) { sincosf(x, &s, &c); x += 0.001f; keepf(s + c); } });
    bench("sinf", 20000, [&](int n) { float x = fseed; for (int i = 0; i < n; ++i) { keepf(sinf(x)); x += 0.001f; } });
    bench("cosf", 20000, [&](int n) { float x = fseed; for (int i = 0; i < n; ++i) { keepf(cosf(x)); x += 0.001f; } });
    bench("powf", 20000, [&](int n) { float x = fseed; for (int i = 0; i < n; ++i) { keepf(powf(x, 2.2f)); x += 0.001f; } });
    bench("expf", 20000, [&](int n) { float x = fseed; for (int i = 0; i < n; ++i) { keepf(expf(x)); x += 0.0001f; } });
    bench("logf", 20000, [&](int n) { float x = fseed; for (int i = 0; i < n; ++i) { keepf(logf(x)); x += 0.001f; } });
    bench("atan2f", 20000, [&](int n) { float x = fseed; for (int i = 0; i < n; ++i) { keepf(atan2f(x, 0.3f)); x += 0.001f; } });
    bench("fmodf", 20000, [&](int n) { float x = fseed; for (int i = 0; i < n; ++i) { keepf(fmodf(x, 0.3f)); x += 0.01f; } });
    bench("sin", 20000, [&](int n) { double x = dseed; for (int i = 0; i < n; ++i) { keepd(sin(x)); x += 0.001; } });
    bench("pow", 20000, [&](int n) { double x = dseed; for (int i = 0; i < n; ++i) { keepd(pow(x, 2.2)); x += 0.001; } });

    static const int kSizes[] = {7, 16, 40, 64, 128, 256, 300, 1024, 4096, 16384};
    char label[64];
    for (int size : kSizes) {
        snprintf(label, sizeof label, "memcpy %d", size);
        bench(label, size > 2000 ? 2000 : 10000, [&](int n) { volatile size_t s = size; for (int i = 0; i < n; ++i) { memcpy(dst + (i & 63), src + (i & 31), s); keep(dst); } }, 40);
    }
    for (int size : {16, 64, 200, 1024}) {
        snprintf(label, sizeof label, "memmove %d", size);
        bench(label, 10000, [&](int n) { volatile size_t s = size; for (int i = 0; i < n; ++i) { memmove(dst + 8, dst, s); keep(dst); } }, 40);
    }
    for (int size : {16, 64, 200, 1024, 16384}) {
        snprintf(label, sizeof label, "memset %d", size);
        bench(label, size > 2000 ? 2000 : 10000, [&](int n) { volatile size_t s = size; for (int i = 0; i < n; ++i) { memset(dst + (i & 31), i, s); keep(dst); } }, 40);
    }
    memcpy(dst, src, sizeof dst);
    for (int size : {16, 64, 200, 1024}) {
        snprintf(label, sizeof label, "memcmp %d", size);
        bench(label, 10000, [&](int n) { volatile size_t s = size; int r = 0; for (int i = 0; i < n; ++i) r += memcmp(dst, src, s); keep(r); }, 40);
    }
    for (int size : {5, 24, 100, 600}) {
        src[4096 + size] = 0;
        dst[4096 + size] = 0;
        snprintf(label, sizeof label, "strlen %d", size);
        bench(label, 10000, [&](int n) { const char* volatile s = src + 4096; size_t r = 0; for (int i = 0; i < n; ++i) r += strlen(s); keep(r); }, 40);
        snprintf(label, sizeof label, "strcmp %d", size);
        bench(label, 10000, [&](int n) { const char* volatile s = src + 4096; int r = 0; for (int i = 0; i < n; ++i) r += strcmp(s, dst + 4096); keep(r); }, 40);
        src[4096 + size] = 'x';
        dst[4096 + size] = 'x';
    }

    for (int size : {24, 200, 2000}) {
        snprintf(label, sizeof label, "malloc+free %d", size);
        bench(label, 10000, [&](int n) { volatile size_t s = size; for (int i = 0; i < n; ++i) { void* p = malloc(s); keep(p); free(p); } }, 40);
    }
    static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    bench("mutex lock+unlock", 20000, [&](int n) { for (int i = 0; i < n; ++i) { pthread_mutex_lock(&mutex); pthread_mutex_unlock(&mutex); } });
    static pthread_mutex_t recursive;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&recursive, &attr);
    bench("recursive lock+unlock", 20000, [&](int n) { for (int i = 0; i < n; ++i) { pthread_mutex_lock(&recursive); pthread_mutex_unlock(&recursive); } });
    static pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;
    bench("rwlock rd+unlock", 20000, [&](int n) { for (int i = 0; i < n; ++i) { pthread_rwlock_rdlock(&rwlock); pthread_rwlock_unlock(&rwlock); } });
    static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    bench("cond signal (none)", 20000, [&](int n) { for (int i = 0; i < n; ++i) pthread_cond_signal(&cond); });
    pthread_key_t key;
    pthread_key_create(&key, nullptr);
    bench("pthread_setspecific", 20000, [&](int n) { for (int i = 0; i < n; ++i) pthread_setspecific(key, &key); });
    bench("pthread_getspecific", 20000, [&](int n) { for (int i = 0; i < n; ++i) keep(pthread_getspecific(key)); });
    bench("clock_gettime mono", 20000, [&](int n) { timespec ts; for (int i = 0; i < n; ++i) { clock_gettime(CLOCK_MONOTONIC, &ts); keep(ts); } });
    bench("clock_gettime real", 20000, [&](int n) { timespec ts; for (int i = 0; i < n; ++i) { clock_gettime(CLOCK_REALTIME, &ts); keep(ts); } });
    bench("cntvct read", 20000, [&](int n) { for (int i = 0; i < n; ++i) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); keep(v); } });
    bench("futex wake (none)", 20000, [&](int n) { static int word; for (int i = 0; i < n; ++i) syscall(SYS_futex, &word, 1 | 128, 1, nullptr, nullptr, 0); });
    static std::atomic<int64_t> counter{0};
    bench("atomic fetch_add", 20000, [&](int n) { for (int i = 0; i < n; ++i) counter.fetch_add(1); });

    // Translated code.
    bench("direct call", 50000, [&](int n) { int x = 0; for (int i = 0; i < n; ++i) x = leaf(x); keep(x); });
    bench("function pointer", 50000, [&](int n) { int (*volatile f)(int) = leaf; int x = 0; for (int i = 0; i < n; ++i) x = f(x); keep(x); });
    Derived<1> d1; Derived<2> d2; Derived<3> d3;
    Base* objects[4] = {&d1, &d2, &d3, &d1};
    bench("virtual call x3", 50000, [&](int n) { int x = 0; Base* volatile* o = objects; for (int i = 0; i < n; ++i) x = o[(i * 7 >> 2) & 3]->f(x); keep(x); });
    bench("fib(16)", 20, [&](int n) { for (int i = 0; i < n; ++i) keep(fib(13 + seed)); });
    bench("integer loop", 100000, [&](int n) { uint32_t x = seed; for (int i = 0; i < n; ++i) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; } keep(x); });
    bench("branchy loop", 100000, [&](int n) { uint32_t x = seed, y = 0; for (int i = 0; i < n; ++i) { x = x * 1664525u + 1013904223u; if (x & 0x80000000u) y += x >> 3; else y ^= x; __asm__ volatile("" : "+r"(y)); } keep(y); });
    static float m[16], v[4 * 256], out[4 * 256];
    for (int i = 0; i < 16; ++i) m[i] = 0.1f * i;
    for (int i = 0; i < 1024; ++i) v[i] = 0.01f * i;
    bench("mat4*vec4 scalar", 256, [&](int n) {
        for (int i = 0; i < n; ++i) {
            const float* p = v + 4 * (i & 255);
            float* o = out + 4 * (i & 255);
            for (int r = 0; r < 4; ++r) o[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r] * p[3];
        }
        keep(out);
    }, 400);
    static int numbers[512];
    bench("qsort 512", 1, [&](int n) { for (int k = 0; k < n; ++k) { uint32_t x = 12345; for (int& i : numbers) { x = x * 1664525u + 1013904223u; i = static_cast<int>(x >> 4); } qsort(numbers, 512, 4, compare_ints); } }, 60);
    bench("snprintf", 2000, [&](int n) { char b[64]; for (int i = 0; i < n; ++i) { snprintf(b, sizeof b, "%d %s %.2f", i, "abc", 1.5); keep(b); } });
    printf("hle bench: done\n");
    fflush(stdout);
    return 0;
}
