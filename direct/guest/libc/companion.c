// The guest half of the HLE runtime's libc.so. Functions here take
// precedence over the host's: they are the ones that must touch guest
// registers (fenv), call guest code (qsort, bsearch), or are so frequent and
// usually so short that a host call would cost more than the work
// (string/memory routines on short inputs, pthread keys, uncontended
// mutexes). Long inputs and slow paths go to the host (__axrb_host_*).
//
// Built freestanding: no compiler-generated calls to memcpy and friends, and
// inline LSE atomics (guest/CMakeLists.txt; no outline-atomics helpers).

#include <stddef.h>
#include <stdint.h>

#define EXPORT __attribute__((visibility("default")))
#define LIKELY(x) __builtin_expect(!!(x), 1)

void* __axrb_host_memcpy(void*, const void*, size_t);
void* __axrb_host_memmove(void*, const void*, size_t);
void* __axrb_host_memset(void*, int, size_t);
int __axrb_host_memcmp(const void*, const void*, size_t);
size_t __axrb_host_strlen(const char*);
void* __axrb_host_memchr(const void*, int, size_t);
int __axrb_host_pthread_mutex_lock(void*);
int __axrb_host_pthread_mutex_unlock(void*);
int __axrb_host_pthread_mutex_trylock(void*);
int __axrb_host_pthread_once(int*, void (*)(void));
int __axrb_host_pthread_rwlock_rdlock(void*);
int __axrb_host_pthread_rwlock_tryrdlock(void*);
int __axrb_host_pthread_rwlock_unlock(void*);
int __axrb_host_clock_gettime(int, void*);
long __axrb_host_syscall(long, ...);
void __axrb_futex_wake_one(void*);

// Beyond these lengths the host's function is faster, the call included (a few
// nanoseconds): copies and fills here are straight lines without loops.
#define SHORT_COPY 128
#define SHORT_COMPARE 32

typedef unsigned char v16 __attribute__((vector_size(16)));

#define ACCESS(type, name)                      \
    static inline type load##name(const void* p) { \
        type v;                                 \
        __builtin_memcpy(&v, p, sizeof v);      \
        return v;                               \
    }                                           \
    static inline void store##name(void* p, type v) { __builtin_memcpy(p, &v, sizeof v); }
ACCESS(uint32_t, 32)
ACCESS(uint64_t, 64)
ACCESS(v16, 128)

// Copies up to SHORT_COPY bytes, overlapping or not: everything is loaded
// before anything is stored. The two halves of a length meet or overlap.
static inline void copy_short(unsigned char* d, const unsigned char* s, size_t n) {
    if (n >= 16) {
        const v16 head = load128(s), tail = load128(s + n - 16);
        if (n > 32) {
            const v16 head1 = load128(s + 16), tail1 = load128(s + n - 32);
            if (n > 64) {
                const v16 head2 = load128(s + 32), head3 = load128(s + 48);
                const v16 tail2 = load128(s + n - 48), tail3 = load128(s + n - 64);
                store128(d + 32, head2);
                store128(d + 48, head3);
                store128(d + n - 64, tail3);
                store128(d + n - 48, tail2);
            }
            store128(d + 16, head1);
            store128(d + n - 32, tail1);
        }
        store128(d, head);
        store128(d + n - 16, tail);
    } else if (n >= 8) {
        const uint64_t head = load64(s), tail = load64(s + n - 8);
        store64(d, head);
        store64(d + n - 8, tail);
    } else if (n >= 4) {
        const uint32_t head = load32(s), tail = load32(s + n - 4);
        store32(d, head);
        store32(d + n - 4, tail);
    } else if (n) {
        const unsigned char first = s[0], middle = s[n >> 1], last = s[n - 1];
        d[0] = first;
        d[n >> 1] = middle;
        d[n - 1] = last;
    }
}

EXPORT void* memcpy(void* d, const void* s, size_t n) {
    if (n > SHORT_COPY) return __axrb_host_memcpy(d, s, n);
    copy_short(d, s, n);
    return d;
}

EXPORT void* memmove(void* d, const void* s, size_t n) {
    if (n > SHORT_COPY) return __axrb_host_memmove(d, s, n);
    copy_short(d, s, n);
    return d;
}

EXPORT void* memset(void* d, int c, size_t n) {
    if (n > SHORT_COPY) return __axrb_host_memset(d, c, n);
    unsigned char* dp = d;
    if (n >= 16) {
        const v16 v = (v16){0} + (unsigned char)c;
        store128(dp, v);
        store128(dp + n - 16, v);
        if (n > 32) {
            store128(dp + 16, v);
            store128(dp + n - 32, v);
            if (n > 64) {
                store128(dp + 32, v);
                store128(dp + 48, v);
                store128(dp + n - 48, v);
                store128(dp + n - 64, v);
            }
        }
        return d;
    }
    const uint64_t v = 0x0101010101010101ull * (unsigned char)c;
    if (n >= 8) {
        store64(dp, v);
        store64(dp + n - 8, v);
    } else if (n >= 4) {
        store32(dp, (uint32_t)v);
        store32(dp + n - 4, (uint32_t)v);
    } else if (n) {
        dp[0] = dp[n >> 1] = dp[n - 1] = (unsigned char)c;
    }
    return d;
}

EXPORT int memcmp(const void* a, const void* b, size_t n) {
    if (n > SHORT_COMPARE) return __axrb_host_memcmp(a, b, n);
    const unsigned char* x = a;
    const unsigned char* y = b;
    for (; n >= 8; n -= 8, x += 8, y += 8)
        if (load64(x) != load64(y)) break;
    for (; n; --n, ++x, ++y)
        if (*x != *y) return *x - *y;
    return 0;
}
EXPORT int bcmp(const void* a, const void* b, size_t n) { return memcmp(a, b, n); }

EXPORT void* memchr(const void* s, int c, size_t n) {
    if (n > 16) return __axrb_host_memchr(s, c, n);
    const unsigned char* p = s;
    for (size_t i = 0; i < n; ++i)
        if (p[i] == (unsigned char)c) return (void*)(p + i);
    return 0;
}

// Word-at-a-time scans never read into the next page, which may not exist.
#define HAS_ZERO(v) (((v) - 0x0101010101010101ull) & ~(v) & 0x8080808080808080ull)

#define WORD_IN_PAGE(p) (((uintptr_t)(p) & 4095) <= 4096 - 8)

// The bit number at which the first byte of `v` that is not zero starts (as
// REV and CLZ: a translated RBIT, for counting trailing zeros, is a dozen
// instructions).
static inline int first_byte(uint64_t v) { return __builtin_clzll(__builtin_bswap64(v)) & ~7; }

EXPORT size_t strlen(const char* s) {
    const char* p = s;
    if (LIKELY(WORD_IN_PAGE(p))) {
        const uint64_t ends = HAS_ZERO(load64(p));
        if (ends) return (size_t)first_byte(ends) >> 3;
        p = (const char*)(((uintptr_t)p + 8) & ~(uintptr_t)7);
    } else {
        for (; (uintptr_t)p & 7; ++p)
            if (!*p) return (size_t)(p - s);
    }
    // Aligned words never reach into the next page.
    for (const char* const far = p + 128; p != far; p += 8) {
        const uint64_t ends = HAS_ZERO(load64(p));
        if (ends) return (size_t)(p - s) + (first_byte(ends) >> 3);
    }
    return (size_t)(p - s) + __axrb_host_strlen(p);
}

// The first byte in which the words differ or the string ends (the lowest set
// bit of `ends` is in it).
static inline int first_difference(uint64_t x, uint64_t y, uint64_t ends) {
    const int shift = first_byte(ends);
    return (int)(unsigned char)(x >> shift) - (int)(unsigned char)(y >> shift);
}

EXPORT int strcmp(const char* a, const char* b) {
    for (;;) {
        if (LIKELY(WORD_IN_PAGE(a) && WORD_IN_PAGE(b))) {
            const uint64_t x = load64(a), y = load64(b), ends = (x ^ y) | HAS_ZERO(x);
            if (ends) return first_difference(x, y, ends);
            a += 8;
            b += 8;
            continue;
        }
        const unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x != y) return x - y;
        if (!x) return 0;
    }
}

EXPORT int strncmp(const char* a, const char* b, size_t n) {
    while (n) {
        if (n >= 8 && LIKELY(WORD_IN_PAGE(a) && WORD_IN_PAGE(b))) {
            const uint64_t x = load64(a), y = load64(b), ends = (x ^ y) | HAS_ZERO(x);
            if (ends) return first_difference(x, y, ends);
            a += 8;
            b += 8;
            n -= 8;
            continue;
        }
        const unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x != y) return x - y;
        if (!x) return 0;
        --n;
    }
    return 0;
}

EXPORT char* strchr(const char* s, int c) {
    const uint64_t wanted = 0x0101010101010101ull * (unsigned char)c;
    for (;;) {
        if (LIKELY(WORD_IN_PAGE(s))) {
            const uint64_t v = load64(s), ends = HAS_ZERO(v ^ wanted) | HAS_ZERO(v);
            if (ends) {
                s += first_byte(ends) >> 3;
                return *s == (char)c ? (char*)s : 0;
            }
            s += 8;
            continue;
        }
        if (*s == (char)c) return (char*)s;
        if (!*s++) return 0;
    }
}

EXPORT char* strcpy(char* d, const char* s) {
    char* r = d;
    for (;;) {
        if (LIKELY(WORD_IN_PAGE(s))) {
            const uint64_t v = load64(s);
            if (!HAS_ZERO(v)) {
                store64(d, v);
                d += 8;
                s += 8;
                continue;
            }
        }
        if (!(*d++ = *s++)) return r;
    }
}

// --- errno, pthread fast paths ----------------------------------------------

static inline uintptr_t thread_pointer(void) {
    uintptr_t tp;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    return tp;
}

EXPORT int* __errno(void) { return (int*)(thread_pointer() - 16); }

// TLS slot 1 points at the thread's pthread object: self, tid, info, then the
// 128 key values (libc_pthread.cpp's PthreadObject).
EXPORT uintptr_t pthread_self(void) { return *(uintptr_t*)(thread_pointer() + 8); }

EXPORT void* pthread_getspecific(unsigned key) {
    if (key >= 128) return 0;
    const uintptr_t object = *(uintptr_t*)(thread_pointer() + 8);
    return ((void**)(object + 24))[key];
}

EXPORT int pthread_once(int* once, void (*routine)(void)) {
    if (LIKELY(__atomic_load_n(once, __ATOMIC_ACQUIRE) == 2)) return 0;
    return __axrb_host_pthread_once(once, routine);
}

// The calling thread's id, from its pthread object (self, tid, ...).
static inline int32_t self_tid(void) { return *(int32_t*)(*(uintptr_t*)(thread_pointer() + 8) + 8); }

// Normal (type 0) mutexes: the state word's low two bits are 0 free, 1
// locked, 2 locked with waiters; bits 14-15 hold the type. Recursive ones
// (type 1) keep the owner's tid in word 1 and the recursion count in word 2.
#define MUTEX_RECURSIVE 0x4000u
EXPORT int pthread_mutex_lock(void* m) {
    uint32_t* state = m;
    uint32_t value = __atomic_load_n(state, __ATOMIC_RELAXED);
    if (LIKELY((value & 0xc003) == 0) &&
        __atomic_compare_exchange_n(state, &value, value | 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return 0;
    if ((value & 0xc000) == MUTEX_RECURSIVE) {
        int32_t* owner = (int32_t*)m + 1;
        int32_t* count = (int32_t*)m + 2;
        const int32_t tid = self_tid();
        if (__atomic_load_n(owner, __ATOMIC_RELAXED) == tid) {
            ++*count;
            return 0;
        }
        if ((value & 3) == 0 &&
            __atomic_compare_exchange_n(state, &value, value | 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            __atomic_store_n(owner, tid, __ATOMIC_RELAXED);
            *count = 0;
            return 0;
        }
    }
    return __axrb_host_pthread_mutex_lock(m);
}

EXPORT int pthread_mutex_trylock(void* m) {
    uint32_t* state = m;
    uint32_t value = __atomic_load_n(state, __ATOMIC_RELAXED);
    if (LIKELY((value & 0xc000) == 0)) {
        if ((value & 3) != 0) return 16;  // EBUSY
        return __atomic_compare_exchange_n(state, &value, value | 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED) ? 0 : 16;
    }
    return __axrb_host_pthread_mutex_trylock(m);
}

EXPORT int pthread_mutex_unlock(void* m) {
    uint32_t* state = m;
    const uint32_t value = __atomic_load_n(state, __ATOMIC_RELAXED);
    if (LIKELY((value & 0xc000) == 0)) {
        const uint32_t old = __atomic_exchange_n(state, value & ~3u, __ATOMIC_RELEASE);
        if ((old & 3) == 2) __axrb_futex_wake_one(state);
        return 0;
    }
    if ((value & 0xc000) == MUTEX_RECURSIVE) {
        int32_t* owner = (int32_t*)m + 1;
        int32_t* count = (int32_t*)m + 2;
        if (__atomic_load_n(owner, __ATOMIC_RELAXED) == self_tid()) {
            if (*count > 0) {
                --*count;
                return 0;
            }
            __atomic_store_n(owner, 0, __ATOMIC_RELAXED);
            const uint32_t old = __atomic_exchange_n(state, value & ~3u, __ATOMIC_RELEASE);
            if ((old & 3) == 2) __axrb_futex_wake_one(state);
            return 0;
        }
    }
    return __axrb_host_pthread_mutex_unlock(m);
}

// --- fenv: the guest's FPCR/FPSR --------------------------------------------

typedef struct {
    uint32_t control;
    uint32_t status;
} fenv_t;

static inline uint64_t get_fpcr(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return v;
}
static inline void set_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" ::"r"(v)); }
static inline uint64_t get_fpsr(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, fpsr" : "=r"(v));
    return v;
}
static inline void set_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" ::"r"(v)); }

#define FE_ALL_EXCEPT 0x1f
#define FE_ROUND_MASK (3u << 22)

EXPORT int fegetenv(fenv_t* env) {
    env->control = (uint32_t)get_fpcr();
    env->status = (uint32_t)get_fpsr();
    return 0;
}
EXPORT int fesetenv(const fenv_t* env) {
    // FE_DFL_ENV is ((const fenv_t*) -1) in bionic.
    if (env == (const fenv_t*)-1) {
        set_fpcr(0);
        set_fpsr(0);
        return 0;
    }
    set_fpcr(env->control);
    set_fpsr(env->status);
    return 0;
}
EXPORT int feholdexcept(fenv_t* env) {
    fegetenv(env);
    set_fpsr(0);
    set_fpcr(get_fpcr() & ~(FE_ALL_EXCEPT << 8));
    return 0;
}
EXPORT int feupdateenv(const fenv_t* env) {
    const uint64_t raised = get_fpsr() & FE_ALL_EXCEPT;
    fesetenv(env);
    set_fpsr(get_fpsr() | raised);
    return 0;
}
EXPORT int feclearexcept(int excepts) {
    set_fpsr(get_fpsr() & ~(uint64_t)(excepts & FE_ALL_EXCEPT));
    return 0;
}
EXPORT int fetestexcept(int excepts) { return (int)(get_fpsr() & (uint64_t)(excepts & FE_ALL_EXCEPT)); }
EXPORT int feraiseexcept(int excepts) {
    set_fpsr(get_fpsr() | (uint64_t)(excepts & FE_ALL_EXCEPT));
    return 0;
}
EXPORT int fegetexceptflag(uint32_t* flags, int excepts) {
    *flags = (uint32_t)(get_fpsr() & (uint64_t)(excepts & FE_ALL_EXCEPT));
    return 0;
}
EXPORT int fesetexceptflag(const uint32_t* flags, int excepts) {
    const uint64_t mask = (uint64_t)(excepts & FE_ALL_EXCEPT);
    set_fpsr((get_fpsr() & ~mask) | (*flags & mask));
    return 0;
}
EXPORT int fegetround(void) { return (int)((get_fpcr() & FE_ROUND_MASK) >> 22); }
EXPORT int fesetround(int round) {
    if (round & ~3) return -1;
    set_fpcr((get_fpcr() & ~(uint64_t)FE_ROUND_MASK) | ((uint64_t)round << 22));
    return 0;
}
EXPORT int feenableexcept(int excepts) {
    const int old = (int)((get_fpcr() >> 8) & FE_ALL_EXCEPT);
    set_fpcr(get_fpcr() | ((uint64_t)(excepts & FE_ALL_EXCEPT) << 8));
    return old;
}
EXPORT int fedisableexcept(int excepts) {
    const int old = (int)((get_fpcr() >> 8) & FE_ALL_EXCEPT);
    set_fpcr(get_fpcr() & ~((uint64_t)(excepts & FE_ALL_EXCEPT) << 8));
    return old;
}
EXPORT int fegetexcept(void) { return (int)((get_fpcr() >> 8) & FE_ALL_EXCEPT); }

// --- qsort/bsearch: comparators are guest code --------------------------------

static void swap_bytes(unsigned char* a, unsigned char* b, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        const unsigned char t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

typedef int (*compare_fn)(const void*, const void*, void*);
typedef int (*plain_compare_fn)(const void*, const void*);

static int call_compare(compare_fn fn, void* context, const void* a, const void* b, int plain) {
    return plain ? ((plain_compare_fn)(void*)fn)(a, b) : fn(a, b, context);
}

static void sort(unsigned char* base, size_t count, size_t size, compare_fn fn, void* context, int plain, int depth) {
    while (count > 12) {
        if (depth-- == 0) {
            // Heapsort beyond the depth limit.
            for (size_t start = count / 2; start-- > 0;) {
                for (size_t root = start;;) {
                    size_t child = 2 * root + 1;
                    if (child >= count) break;
                    if (child + 1 < count && call_compare(fn, context, base + child * size, base + (child + 1) * size, plain) < 0) ++child;
                    if (call_compare(fn, context, base + root * size, base + child * size, plain) >= 0) break;
                    swap_bytes(base + root * size, base + child * size, size);
                    root = child;
                }
            }
            for (size_t end = count; end-- > 1;) {
                swap_bytes(base, base + end * size, size);
                for (size_t root = 0;;) {
                    size_t child = 2 * root + 1;
                    if (child >= end) break;
                    if (child + 1 < end && call_compare(fn, context, base + child * size, base + (child + 1) * size, plain) < 0) ++child;
                    if (call_compare(fn, context, base + root * size, base + child * size, plain) >= 0) break;
                    swap_bytes(base + root * size, base + child * size, size);
                    root = child;
                }
            }
            return;
        }
        // Median of three to the front, then partition.
        unsigned char* lo = base;
        unsigned char* mid = base + (count / 2) * size;
        unsigned char* hi = base + (count - 1) * size;
        if (call_compare(fn, context, mid, lo, plain) < 0) swap_bytes(mid, lo, size);
        if (call_compare(fn, context, hi, mid, plain) < 0) {
            swap_bytes(hi, mid, size);
            if (call_compare(fn, context, mid, lo, plain) < 0) swap_bytes(mid, lo, size);
        }
        swap_bytes(lo, mid, size);
        size_t i = 1, j = count - 1;
        for (;;) {
            while (i <= j && call_compare(fn, context, base + i * size, lo, plain) < 0) ++i;
            while (j >= i && call_compare(fn, context, base + j * size, lo, plain) > 0) --j;
            if (i >= j) break;
            swap_bytes(base + i * size, base + j * size, size);
            ++i;
            --j;
        }
        swap_bytes(lo, base + j * size, size);
        // Recurse into the smaller part, loop on the larger.
        const size_t left = j, right = count - j - 1;
        if (left < right) {
            sort(base, left, size, fn, context, plain, depth);
            base += (j + 1) * size;
            count = right;
        } else {
            sort(base + (j + 1) * size, right, size, fn, context, plain, depth);
            count = left;
        }
    }
    for (size_t i = 1; i < count; ++i)
        for (size_t k = i; k > 0 && call_compare(fn, context, base + (k - 1) * size, base + k * size, plain) > 0; --k)
            swap_bytes(base + (k - 1) * size, base + k * size, size);
}

EXPORT void qsort(void* base, size_t count, size_t size, plain_compare_fn compare) {
    if (count < 2 || !size) return;
    sort(base, count, size, (compare_fn)(void*)compare, 0, 1, 64);
}
EXPORT void qsort_r(void* base, size_t count, size_t size, compare_fn compare, void* context) {
    if (count < 2 || !size) return;
    sort(base, count, size, compare, context, 0, 64);
}

EXPORT void* bsearch(const void* key, const void* base, size_t count, size_t size, plain_compare_fn compare) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const void* item = (const unsigned char*)base + mid * size;
        const int r = compare(key, item);
        if (r == 0) return (void*)item;
        if (r < 0) hi = mid;
        else lo = mid + 1;
    }
    return 0;
}

// --- rwlocks: state -1 writer, n > 0 readers (libc_pthread.cpp's RwLock) -----

EXPORT int pthread_rwlock_rdlock(void* l) {
    int32_t* state = l;
    int32_t v = __atomic_load_n(state, __ATOMIC_RELAXED);
    if (LIKELY(v >= 0) && __atomic_compare_exchange_n(state, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    return __axrb_host_pthread_rwlock_rdlock(l);
}
EXPORT int pthread_rwlock_tryrdlock(void* l) {
    int32_t* state = l;
    int32_t v = __atomic_load_n(state, __ATOMIC_RELAXED);
    if (LIKELY(v >= 0) && __atomic_compare_exchange_n(state, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    return __axrb_host_pthread_rwlock_tryrdlock(l);
}
EXPORT int pthread_rwlock_unlock(void* l) {
    // A reader that is not the last: nobody waits for this change.
    int32_t* state = l;
    int32_t v = __atomic_load_n(state, __ATOMIC_RELAXED);
    while (v > 1)
        if (__atomic_compare_exchange_n(state, &v, v - 1, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return 0;
    return __axrb_host_pthread_rwlock_unlock(l);
}

// --- process, time ---------------------------------------------------------

EXPORT int getpagesize(void) { return 4096; }

// One process image: the ids never change.
static int32_t g_pid;
EXPORT int getpid(void) {
    int32_t pid = __atomic_load_n(&g_pid, __ATOMIC_RELAXED);
    if (LIKELY(pid)) return pid;
    pid = (int32_t)__axrb_host_syscall(172);
    __atomic_store_n(&g_pid, pid, __ATOMIC_RELAXED);
    return pid;
}
EXPORT int gettid(void) { return self_tid(); }

// The monotonic clocks are the counter (the host's performance counter at
// 19.2 MHz, as the kernel layer's monotonic time); the others ask the host.
struct timespec_ {
    int64_t tv_sec;
    int64_t tv_nsec;
};
EXPORT int clock_gettime(int clock, struct timespec_* ts) {
    // MONOTONIC, MONOTONIC_RAW, MONOTONIC_COARSE, BOOTTIME
    if (LIKELY(ts && (clock == 1 || clock == 4 || clock == 6 || clock == 7))) {
        uint64_t count;
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(count));
        const uint64_t seconds = count / 19200000u;
        const uint64_t rest = count % 19200000u;
        ts->tv_sec = (int64_t)seconds;
        ts->tv_nsec = (int64_t)(rest * 625u / 12u);
        return 0;
    }
    return __axrb_host_clock_gettime(clock, ts);
}

// --- libm: classification and modf (the host round trip costs more) --------

EXPORT int isnan(double x) { return __builtin_isnan(x); }
EXPORT int isnanf(float x) { return __builtin_isnan(x); }
EXPORT int __isnan(double x) { return __builtin_isnan(x); }
EXPORT int __isnanf(float x) { return __builtin_isnan(x); }
EXPORT int isinf(double x) { return __builtin_isinf_sign(x); }
EXPORT int isinff(float x) { return __builtin_isinf_sign(x); }
EXPORT int __isinf(double x) { return __builtin_isinf_sign(x); }
EXPORT int __isinff(float x) { return __builtin_isinf_sign(x); }
EXPORT int finite(double x) { return __builtin_isfinite(x); }
EXPORT int finitef(float x) { return __builtin_isfinite(x); }
EXPORT int __isfinite(double x) { return __builtin_isfinite(x); }
EXPORT int __isfinitef(float x) { return __builtin_isfinite(x); }

EXPORT double modf(double x, double* ipart) {
    const double i = __builtin_trunc(x);  // frintz
    *ipart = i;
    if (__builtin_isinf(x)) return __builtin_copysign(0.0, x);
    return __builtin_copysign(x - i, x);  // NaN: x - i is NaN
}
EXPORT float modff(float x, float* ipart) {
    const float i = __builtin_truncf(x);
    *ipart = i;
    if (__builtin_isinf(x)) return __builtin_copysignf(0.0f, x);
    return __builtin_copysignf(x - i, x);
}
