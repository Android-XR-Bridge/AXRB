// pthreads on host threads. Synchronisation objects keep their state in the
// guest's own pthread_*_t memory (bionic's sizes; zero is the static
// initialiser) and block on the system-call layer's futexes, so they are
// interruptible by signals like bionic's.

#include "libc.h"

#include "../cpu.h"
#include "../linux_sockets.h"
#include "../log.h"
#include "../memory.h"
#include "../platform/os.h"

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <vector>

namespace axrb::hle::libc {
using namespace linux_abi;

// What pthread_t points to (guest memory).
struct PthreadObject {
    uint64_t self;
    int32_t tid;
    int32_t reserved;
    uint64_t info;  // ThreadInfo*
    uint64_t key_values[128];
};

struct ThreadInfo {
    GuestThread* thread = nullptr;
    PthreadObject* object = nullptr;
    // Signalled when the thread has finished. `done` is the handle of whoever
    // joins (closed with the record); the thread signals through its own.
    os::Event done = nullptr;
    os::Event done_signal = nullptr;
    // kFinished, kDetached, kJoined. Exactly one party releases the record:
    // the thread if it finishes detached, otherwise the joiner or the detacher.
    std::atomic<uint32_t> lifecycle{0};
    uint64_t retval = 0;
    uint64_t stack_base = 0, stack_size = 0, guard_size = 0;
    bool own_stack = false;
    bool adopted = false;  // a host thread's (adopt_current_thread), not of pthread_create
    uint64_t area = 0;  // TLS area mapping
    uint64_t start_routine = 0, start_arg = 0;
    std::vector<std::pair<uint64_t, uint64_t>> thread_atexit;  // (dtor, obj)
    std::vector<uint64_t> cleanup;  // __pthread_cleanup_t* (routine at +8, arg at +16)
};

namespace {

constexpr uint32_t kFinished = 1, kDetached = 2, kJoined = 4;

constexpr int kKeys = 128;
struct KeySlot {
    std::atomic<bool> used{false};
    std::atomic<uint64_t> destructor{0};
};
KeySlot g_keys[kKeys];
std::mutex g_keys_lock;

uint64_t g_stack_guard = 0;
uint64_t g_thread_exit_stub = 0;  // guest code: the return address of a thread's start routine

PthreadObject* self_object() {
    const uint64_t tp = self().tpidr;
    return reinterpret_cast<PthreadObject*>(*reinterpret_cast<uint64_t*>(tp + 8));  // TLS_SLOT_THREAD_ID
}
ThreadInfo* info_of(uint64_t thread) {
    auto* object = reinterpret_cast<PthreadObject*>(untag(thread));
    if (!object || object->self != reinterpret_cast<uint64_t>(object)) return nullptr;
    return reinterpret_cast<ThreadInfo*>(object->info);
}

// --- futex helpers -----------------------------------------------------------

int futex_wait(void* word, uint32_t expected, const int64_t* abstime = nullptr, bool realtime = false) {
    if (!abstime) return static_cast<int>(sys_raw(98, reinterpret_cast<u64>(word), FUTEX_WAIT_ | FUTEX_PRIVATE_FLAG_, expected, 0));
    const int op = FUTEX_WAIT_BITSET_ | FUTEX_PRIVATE_FLAG_ | (realtime ? FUTEX_CLOCK_REALTIME_ : 0);
    return static_cast<int>(sys_raw(98, reinterpret_cast<u64>(word), static_cast<u64>(op), expected, reinterpret_cast<u64>(abstime), 0, ~0u));
}
// Wakes never block and are frequent: straight to the futex table, without the
// system-call dispatch. Callers skip even this where they know nobody waits.
void futex_wake(void* word, int count) { wake_futex(reinterpret_cast<u64>(word), count); }

// What a timed operation that has to wait returns for its deadline without
// waiting: EINVAL for a malformed one, ETIMEDOUT for one before the epoch
// (which the futex call would reject); 0 to go on.
int check_abstime(const int64_t* abstime) {
    if (!abstime) return 0;
    if (abstime[1] < 0 || abstime[1] >= 1000000000) return EINVAL_;
    return abstime[0] < 0 ? ETIMEDOUT_ : 0;
}
// True for a futex wait result that ends the operation with an error
// (-ETIMEDOUT, or one that would repeat for ever: -EINVAL, -EFAULT).
bool wait_failed(int r) { return r < 0 && r != -EAGAIN_ && r != -EINTR_; }

// A wait that POSIX does not let signals interrupt (mutexes, rwlocks, once)
// returned EINTR: the signal's handler runs now and the wait goes on, as on
// Linux. Translated code cannot run it from inside its supervisor call, so an
// InJit call first moves to the run loop (from where it starts again; the
// callers' state changes before the wait can be repeated).
void interrupted_wait() {
    if (host_call_in_jit()) throw RetryInRunLoop{};
    deliver_signals_now(self());
}
// For waits that cannot be repeated from the start: they always run from the run loop.
void leave_jit_to_wait() {
    if (host_call_in_jit()) throw RetryInRunLoop{};
}

// An absolute deadline on `clock` from a relative timespec.
void absolute_from_relative(const int64_t* rel, int clock, int64_t out[2]) {
    int64_t now[2];
    sys_raw(113, static_cast<u64>(clock), reinterpret_cast<u64>(now));
    int64_t ns = now[1] + rel[1];
    out[0] = now[0] + rel[0] + ns / 1000000000;
    out[1] = ns % 1000000000;
}

// --- mutex -------------------------------------------------------------------

// word 0: type << 14 | shared << 13 | state (0 free, 1 locked, 2 locked with waiters)
// word 1: owner tid (recursive/error-checking), word 2: recursion count
struct Mutex {
    std::atomic<uint32_t> state;
    std::atomic<int32_t> owner;
    int32_t count;
    int32_t reserved[7];
};
static_assert(sizeof(Mutex) == 40);
constexpr uint32_t kTypeMask = 0xc000, kStateMask = 3;
enum { kNormal = 0, kRecursive = 1, kErrorCheck = 2 };

int mutex_type(Mutex* m) { return static_cast<int>((m->state.load(std::memory_order_relaxed) & kTypeMask) >> 14); }

// Acquires the lock word; an errno (ETIMEDOUT, EINVAL) if it cannot.
int lock_word(Mutex* m, const int64_t* abstime, bool realtime) {
    const uint32_t high = m->state.load(std::memory_order_relaxed) & ~kStateMask;
    uint32_t expected = high;
    if (m->state.compare_exchange_strong(expected, high | 1, std::memory_order_acquire)) return 0;
    // A short spin before sleeping: most game locks are held briefly. It only
    // reads until the lock looks free, so the holder keeps the cache line.
    for (int i = 0; i < 64; ++i) {
        os::cpu_relax();
        if (m->state.load(std::memory_order_relaxed) != high) continue;
        expected = high;
        if (m->state.compare_exchange_weak(expected, high | 1, std::memory_order_acquire)) return 0;
    }
    if (const int e = check_abstime(abstime)) return e;
    int spins = 0;
    while ((m->state.exchange(high | 2, std::memory_order_acquire) & kStateMask) != 0) {
        const int r = futex_wait(&m->state, high | 2, abstime, realtime);
        if (wait_failed(r)) return -r;
        if (r == -EINTR_) interrupted_wait();
        if (++spins == 100000)
            LOGW("pthread", "mutex %p: still waiting after 100000 futex waits (state %x, owner %d, futex %d)", static_cast<void*>(m),
                 m->state.load(), m->owner.load(), r);
    }
    return 0;
}

int mutex_lock_impl(Mutex* m, const int64_t* abstime, bool realtime) {
    const int type = mutex_type(m);
    if (type == kNormal) return lock_word(m, abstime, realtime);
    const int tid = self().tid;
    if (m->owner.load(std::memory_order_relaxed) == tid) {
        if (type == kErrorCheck) return EDEADLK_;
        ++m->count;
        return 0;
    }
    if (int r = lock_word(m, abstime, realtime)) return r;
    m->owner.store(tid, std::memory_order_relaxed);
    m->count = 0;
    return 0;
}

int pthread_mutex_lock_(Mutex* m) { return mutex_lock_impl(m, nullptr, false); }
int pthread_mutex_timedlock_(Mutex* m, const int64_t* abstime) { return mutex_lock_impl(m, abstime, true); }
int pthread_mutex_timedlock_monotonic_np_(Mutex* m, const int64_t* abstime) { return mutex_lock_impl(m, abstime, false); }
int pthread_mutex_clocklock_(Mutex* m, int clock, const int64_t* abstime) { return mutex_lock_impl(m, abstime, clock == CLOCK_REALTIME_); }
int pthread_mutex_lock_timeout_np_(Mutex* m, unsigned ms) {
    int64_t rel[2] = {ms / 1000, (ms % 1000) * 1000000ll}, abs[2];
    absolute_from_relative(rel, CLOCK_MONOTONIC_, abs);
    return mutex_lock_impl(m, abs, false) == ETIMEDOUT_ ? EBUSY_ : 0;
}
int pthread_mutex_trylock_(Mutex* m) {
    const int type = mutex_type(m);
    const int tid = self().tid;
    if (type != kNormal && m->owner.load(std::memory_order_relaxed) == tid) {
        if (type == kErrorCheck) return EBUSY_;
        ++m->count;
        return 0;
    }
    const uint32_t high = m->state.load(std::memory_order_relaxed) & ~kStateMask;
    uint32_t expected = high;
    if (!m->state.compare_exchange_strong(expected, high | 1, std::memory_order_acquire)) return EBUSY_;
    if (type != kNormal) {
        m->owner.store(tid, std::memory_order_relaxed);
        m->count = 0;
    }
    return 0;
}
int pthread_mutex_unlock_(Mutex* m) {
    const int type = mutex_type(m);
    if (type != kNormal) {
        if (m->owner.load(std::memory_order_relaxed) != self().tid) return EPERM_;
        if (m->count > 0) {
            --m->count;
            return 0;
        }
        m->owner.store(0, std::memory_order_relaxed);
    }
    const uint32_t high = m->state.load(std::memory_order_relaxed) & ~kStateMask;
    if ((m->state.exchange(high, std::memory_order_release) & kStateMask) == 2) futex_wake(&m->state, 1);
    return 0;
}
int pthread_mutex_init_(Mutex* m, const int64_t* attr) {
    std::memset(m, 0, sizeof *m);
    const int type = attr ? static_cast<int>(*attr & 0xf) : 0;
    const bool shared = attr && (*attr & 0x10);
    m->state.store((static_cast<uint32_t>(type & 3) << 14) | (shared ? 0x2000u : 0u));
    return 0;
}
int pthread_mutex_destroy_(Mutex*) { return 0; }
int pthread_mutexattr_init_(int64_t* attr) {
    *attr = 0;
    return 0;
}
int pthread_mutexattr_destroy_(int64_t*) { return 0; }
int pthread_mutexattr_settype_(int64_t* attr, int type) {
    if (type < 0 || type > 2) return EINVAL_;
    *attr = (*attr & ~0xfll) | type;
    return 0;
}
int pthread_mutexattr_gettype_(const int64_t* attr, int* type) {
    *type = static_cast<int>(*attr & 0xf);
    return 0;
}
int pthread_mutexattr_setpshared_(int64_t* attr, int shared) {
    *attr = shared ? (*attr | 0x10) : (*attr & ~0x10ll);
    return 0;
}
int pthread_mutexattr_getpshared_(const int64_t* attr, int* shared) {
    *shared = (*attr & 0x10) ? 1 : 0;
    return 0;
}
int pthread_mutexattr_setprotocol_(int64_t*, int) { return 0; }
int pthread_mutexattr_getprotocol_(const int64_t*, int* protocol) {
    *protocol = 0;
    return 0;
}

// --- condition variables -----------------------------------------------------

struct Cond {
    std::atomic<uint32_t> sequence;
    uint32_t flags;  // bit 1: CLOCK_MONOTONIC
    std::atomic<uint32_t> waiters;  // threads in cond_wait_impl: nobody to wake when 0
    int32_t reserved[9];
};
static_assert(sizeof(Cond) == 48);

int cond_wait_impl(Cond* c, Mutex* m, const int64_t* abstime, bool realtime) {
    leave_jit_to_wait();
    if (const int e = check_abstime(abstime)) return e;
    // Counted before the sequence is read and the mutex released: a signal
    // from then on either sees the count or changed the sequence first.
    c->waiters.fetch_add(1, std::memory_order_seq_cst);
    const uint32_t seq = c->sequence.load(std::memory_order_seq_cst);
    if (const int e = pthread_mutex_unlock_(m)) {  // not the caller's mutex
        c->waiters.fetch_sub(1, std::memory_order_relaxed);
        return e;
    }
    const int r = futex_wait(&c->sequence, seq, abstime, realtime);
    c->waiters.fetch_sub(1, std::memory_order_relaxed);
    if (r == -EINTR_) deliver_signals_now(self());  // then a spurious wakeup, which POSIX allows
    mutex_lock_impl(m, nullptr, false);
    return r == -ETIMEDOUT_ ? ETIMEDOUT_ : 0;
}
int pthread_cond_wait_(Cond* c, Mutex* m) { return cond_wait_impl(c, m, nullptr, false); }
int pthread_cond_timedwait_(Cond* c, Mutex* m, const int64_t* abstime) {
    return cond_wait_impl(c, m, abstime, !(c->flags & 2));
}
int pthread_cond_timedwait_monotonic_np_(Cond* c, Mutex* m, const int64_t* abstime) { return cond_wait_impl(c, m, abstime, false); }
int pthread_cond_clockwait_(Cond* c, Mutex* m, int clock, const int64_t* abstime) {
    return cond_wait_impl(c, m, abstime, clock == CLOCK_REALTIME_);
}
int pthread_cond_timedwait_relative_np_(Cond* c, Mutex* m, const int64_t* rel) {
    int64_t abs[2];
    absolute_from_relative(rel, CLOCK_MONOTONIC_, abs);
    return cond_wait_impl(c, m, abs, false);
}
int pthread_cond_signal_(Cond* c) {
    c->sequence.fetch_add(1, std::memory_order_seq_cst);
    if (c->waiters.load(std::memory_order_seq_cst)) futex_wake(&c->sequence, 1);
    return 0;
}
int pthread_cond_broadcast_(Cond* c) {
    c->sequence.fetch_add(1, std::memory_order_seq_cst);
    if (c->waiters.load(std::memory_order_seq_cst)) futex_wake(&c->sequence, INT32_MAX);
    return 0;
}
int pthread_cond_init_(Cond* c, const int64_t* attr) {
    std::memset(c, 0, sizeof *c);
    if (attr) c->flags = static_cast<uint32_t>(*attr & 3);
    return 0;
}
int pthread_cond_destroy_(Cond*) { return 0; }
int pthread_condattr_init_(int64_t* attr) {
    *attr = 0;
    return 0;
}
int pthread_condattr_destroy_(int64_t*) { return 0; }
int pthread_condattr_setclock_(int64_t* attr, int clock) {
    if (clock == CLOCK_MONOTONIC_) *attr |= 2;
    else if (clock == CLOCK_REALTIME_) *attr &= ~2ll;
    else return EINVAL_;
    return 0;
}
int pthread_condattr_getclock_(const int64_t* attr, int* clock) {
    *clock = (*attr & 2) ? CLOCK_MONOTONIC_ : CLOCK_REALTIME_;
    return 0;
}
int pthread_condattr_setpshared_(int64_t* attr, int shared) {
    *attr = shared ? (*attr | 1) : (*attr & ~1ll);
    return 0;
}
int pthread_condattr_getpshared_(const int64_t* attr, int* shared) {
    *shared = static_cast<int>(*attr & 1);
    return 0;
}

// --- rwlock ------------------------------------------------------------------

struct RwLock {
    std::atomic<int32_t> state;  // -1 writer, n > 0 readers
    std::atomic<int32_t> writer;  // tid of the writer
    std::atomic<uint32_t> waiters;  // threads about to sleep, or asleep, on `state`
    int32_t reserved[11];
};
static_assert(sizeof(RwLock) == 56);

// Sleeps while the lock is still taken, judged by the state read after the
// thread counted itself: an unlock that found the count zero came before that
// read.
template <class Blocked>
int rw_sleep(RwLock* l, Blocked blocked, const int64_t* abstime, bool realtime) {
    l->waiters.fetch_add(1, std::memory_order_seq_cst);
    const int32_t v = l->state.load(std::memory_order_seq_cst);
    const int r = blocked(v) ? futex_wait(&l->state, static_cast<uint32_t>(v), abstime, realtime) : 0;
    l->waiters.fetch_sub(1, std::memory_order_relaxed);
    return r;
}

int rw_read(RwLock* l, const int64_t* abstime, bool realtime, bool once) {
    for (;;) {
        int32_t v = l->state.load(std::memory_order_relaxed);
        if (v >= 0) {
            if (l->state.compare_exchange_weak(v, v + 1, std::memory_order_acquire)) return 0;
            continue;
        }
        if (once) return EBUSY_;
        if (l->writer.load(std::memory_order_relaxed) == self().tid) return EDEADLK_;
        if (const int e = check_abstime(abstime)) return e;
        const int r = rw_sleep(l, [](int32_t state) { return state < 0; }, abstime, realtime);
        if (wait_failed(r)) return -r;
        if (r == -EINTR_) interrupted_wait();
    }
}
int rw_write(RwLock* l, const int64_t* abstime, bool realtime, bool once) {
    if (l->writer.load(std::memory_order_relaxed) == self().tid && l->state.load() == -1) return EDEADLK_;
    for (;;) {
        int32_t v = 0;
        if (l->state.compare_exchange_weak(v, -1, std::memory_order_acquire)) {
            l->writer.store(self().tid, std::memory_order_relaxed);
            return 0;
        }
        if (once) return EBUSY_;
        if (v == 0) continue;
        if (const int e = check_abstime(abstime)) return e;
        const int r = rw_sleep(l, [](int32_t state) { return state != 0; }, abstime, realtime);
        if (wait_failed(r)) return -r;
        if (r == -EINTR_) interrupted_wait();
    }
}
int pthread_rwlock_rdlock_(RwLock* l) { return rw_read(l, nullptr, false, false); }
int pthread_rwlock_tryrdlock_(RwLock* l) { return rw_read(l, nullptr, false, true); }
int pthread_rwlock_timedrdlock_(RwLock* l, const int64_t* abs) { return rw_read(l, abs, true, false); }
int pthread_rwlock_timedrdlock_monotonic_np_(RwLock* l, const int64_t* abs) { return rw_read(l, abs, false, false); }
int pthread_rwlock_wrlock_(RwLock* l) { return rw_write(l, nullptr, false, false); }
int pthread_rwlock_trywrlock_(RwLock* l) { return rw_write(l, nullptr, false, true); }
int pthread_rwlock_timedwrlock_(RwLock* l, const int64_t* abs) { return rw_write(l, abs, true, false); }
int pthread_rwlock_timedwrlock_monotonic_np_(RwLock* l, const int64_t* abs) { return rw_write(l, abs, false, false); }
int pthread_rwlock_unlock_(RwLock* l) {
    int32_t v = l->state.load(std::memory_order_relaxed);
    if (v == -1) {
        l->writer.store(0, std::memory_order_relaxed);
        l->state.store(0, std::memory_order_seq_cst);
        // Readers and writers may sleep behind a writer: all of them retry.
        if (l->waiters.load(std::memory_order_seq_cst)) futex_wake(&l->state, INT32_MAX);
        return 0;
    }
    if (v <= 0) return EPERM_;
    // Only writers sleep behind readers (a reader sleeps on -1 alone, and
    // every change from -1 wakes all), and one of them can take the lock; its
    // own unlock wakes the rest.
    if (l->state.fetch_sub(1, std::memory_order_seq_cst) == 1 && l->waiters.load(std::memory_order_seq_cst))
        futex_wake(&l->state, 1);
    return 0;
}
int pthread_rwlock_init_(RwLock* l, const int64_t*) {
    std::memset(l, 0, sizeof *l);
    return 0;
}
int pthread_rwlock_destroy_(RwLock*) { return 0; }
int pthread_rwlockattr_init_(int64_t* attr) {
    *attr = 0;
    return 0;
}
int pthread_rwlockattr_destroy_(int64_t*) { return 0; }
int pthread_rwlockattr_setpshared_(int64_t* attr, int shared) {
    *attr = shared;
    return 0;
}
int pthread_rwlockattr_getpshared_(const int64_t* attr, int* shared) {
    *shared = static_cast<int>(*attr);
    return 0;
}
int pthread_rwlockattr_setkind_np_(int64_t*, int) { return 0; }
int pthread_rwlockattr_getkind_np_(const int64_t*, int* kind) {
    *kind = 0;
    return 0;
}

// --- spinlocks, barriers, semaphores ---------------------------------------------

int pthread_spin_init_(std::atomic<int64_t>* l, int) {
    l->store(0);
    return 0;
}
int pthread_spin_destroy_(std::atomic<int64_t>*) { return 0; }
int pthread_spin_lock_(std::atomic<int64_t>* l) {
    for (int i = 0;; ++i) {
        int64_t expected = 0;
        if (l->load(std::memory_order_relaxed) == 0 && l->compare_exchange_weak(expected, 1, std::memory_order_acquire)) return 0;
        if (i > 100) os::yield();
        else os::cpu_relax();
    }
}
int pthread_spin_trylock_(std::atomic<int64_t>* l) {
    int64_t expected = 0;
    return l->compare_exchange_strong(expected, 1, std::memory_order_acquire) ? 0 : EBUSY_;
}
int pthread_spin_unlock_(std::atomic<int64_t>* l) {
    l->store(0, std::memory_order_release);
    return 0;
}

// The generation (the futex word, the low half) and the number of threads
// waiting in it change together.
struct Barrier {
    std::atomic<uint64_t> state;
    uint32_t count;
    uint32_t reserved[5];
};
static_assert(sizeof(Barrier) == 32);
int pthread_barrier_init_(Barrier* b, const int64_t*, unsigned count) {
    if (!count) return EINVAL_;
    std::memset(b, 0, sizeof *b);
    b->count = count;
    return 0;
}
int pthread_barrier_destroy_(Barrier*) { return 0; }
int pthread_barrier_wait_(Barrier* b) {
    leave_jit_to_wait();
    uint64_t state = b->state.load(std::memory_order_acquire);
    uint32_t generation;
    for (;;) {
        generation = static_cast<uint32_t>(state);
        const uint32_t waiting = static_cast<uint32_t>(state >> 32);
        if (waiting + 1 >= b->count) {  // the last one: the next generation starts empty
            if (!b->state.compare_exchange_weak(state, static_cast<uint32_t>(generation + 1), std::memory_order_acq_rel)) continue;
            if (waiting) futex_wake(b, INT32_MAX);
            return -1;  // PTHREAD_BARRIER_SERIAL_THREAD
        }
        if (b->state.compare_exchange_weak(state, state + (1ull << 32), std::memory_order_acq_rel)) break;
    }
    while (static_cast<uint32_t>(b->state.load(std::memory_order_acquire)) == generation)
        if (futex_wait(b, generation) == -EINTR_) deliver_signals_now(self());
    return 0;
}
int pthread_barrierattr_init_(int64_t* attr) {
    *attr = 0;
    return 0;
}
int pthread_barrierattr_destroy_(int64_t*) { return 0; }

struct Semaphore {
    std::atomic<uint32_t> count;
    std::atomic<uint32_t> waiters;
    int32_t reserved[2];
};
static_assert(sizeof(Semaphore) == 16);
constexpr uint32_t kSemValueMax = 0x3fffffff;  // bionic's SEM_VALUE_MAX
int sem_init_(Semaphore* s, int, unsigned value) {
    if (value > kSemValueMax) {
        set_errno(EINVAL_);
        return -1;
    }
    s->count.store(value);
    s->waiters.store(0);
    return 0;
}
int sem_destroy_(Semaphore*) { return 0; }
int sem_wait_impl(Semaphore* s, const int64_t* abstime, bool realtime, bool once) {
    for (;;) {
        uint32_t v = s->count.load(std::memory_order_relaxed);
        if (v > 0) {
            if (s->count.compare_exchange_weak(v, v - 1, std::memory_order_acquire)) return 0;
            continue;
        }
        if (once) {
            set_errno(EAGAIN_);
            return -1;
        }
        if (const int e = check_abstime(abstime)) {
            set_errno(e);
            return -1;
        }
        // Counted before the futex call compares the count with zero: see sem_post_.
        s->waiters.fetch_add(1, std::memory_order_seq_cst);
        const int r = futex_wait(&s->count, 0, abstime, realtime);
        s->waiters.fetch_sub(1, std::memory_order_relaxed);
        if (r == -EINTR_ && !abstime && restarts_after_signal(self(), 98, 0, FUTEX_WAIT_, 0)) throw RetryInRunLoop{};
        if (wait_failed(r) || r == -EINTR_) {
            set_errno(-r);
            return -1;
        }
    }
}
int sem_wait_(Semaphore* s) { return sem_wait_impl(s, nullptr, false, false); }
int sem_trywait_(Semaphore* s) { return sem_wait_impl(s, nullptr, false, true); }
int sem_timedwait_(Semaphore* s, const int64_t* abs) { return sem_wait_impl(s, abs, true, false); }
int sem_timedwait_monotonic_np_(Semaphore* s, const int64_t* abs) { return sem_wait_impl(s, abs, false, false); }
int sem_clockwait_(Semaphore* s, int clock, const int64_t* abs) { return sem_wait_impl(s, abs, clock == CLOCK_REALTIME_, false); }
int sem_post_(Semaphore* s) {
    uint32_t v = s->count.load(std::memory_order_relaxed);
    do {
        if (v >= kSemValueMax) {
            set_errno(EOVERFLOW_);
            return -1;
        }
    } while (!s->count.compare_exchange_weak(v, v + 1, std::memory_order_seq_cst));
    if (s->waiters.load(std::memory_order_seq_cst)) futex_wake(&s->count, 1);
    return 0;
}
int sem_getvalue_(Semaphore* s, int* value) {
    *value = static_cast<int>(s->count.load());
    return 0;
}
u64 sem_open_(u64, int, VarArgs&) {
    set_errno(ENOSYS_);
    return 0;
}
int sem_close_(u64) { return 0; }
int sem_unlink_(u64) { return 0; }

// --- once, keys -------------------------------------------------------------

// 0 not run, 1 running, 3 running with threads waiting for it, 2 done (the
// companion's fast path tests for 2).
int pthread_once_(CallArg call, std::atomic<int32_t>* once, uint64_t routine) {
    for (;;) {
        int32_t v = once->load(std::memory_order_acquire);
        if (v == 2) return 0;
        if (v == 0) {
            if (!once->compare_exchange_strong(v, 1, std::memory_order_acquire)) continue;
            call_guest(call->thread(), routine, {});
            if (once->exchange(2, std::memory_order_acq_rel) == 3) futex_wake(once, INT32_MAX);
            return 0;
        }
        if (v == 1 && !once->compare_exchange_strong(v, 3, std::memory_order_acq_rel)) continue;
        if (futex_wait(once, 3) == -EINTR_) interrupted_wait();
    }
}

int pthread_key_create_(int32_t* key, uint64_t destructor) {
    std::lock_guard<std::mutex> held(g_keys_lock);
    for (int i = 0; i < kKeys; ++i) {
        if (g_keys[i].used.load()) continue;
        g_keys[i].destructor.store(destructor);
        g_keys[i].used.store(true);
        *key = i;
        return 0;
    }
    return EAGAIN_;
}
int pthread_key_delete_(int32_t key) {
    if (key < 0 || key >= kKeys || !g_keys[key].used.load()) return EINVAL_;
    std::lock_guard<std::mutex> held(g_keys_lock);
    g_keys[key].used.store(false);
    g_keys[key].destructor.store(0);
    // Values in live threads are dropped as POSIX allows; bionic clears them.
    std::lock_guard<std::mutex> threads(process().threads_lock);
    for (auto& [tid, thread] : process().threads) {
        (void)tid;
        if (!thread->tpidr) continue;
        auto* object = reinterpret_cast<PthreadObject*>(*reinterpret_cast<uint64_t*>(thread->tpidr + 8));
        if (object) object->key_values[key] = 0;
    }
    return 0;
}
uint64_t pthread_getspecific_(int32_t key) {
    if (key < 0 || key >= kKeys) return 0;
    return self_object()->key_values[key];
}
int pthread_setspecific_(int32_t key, uint64_t value) {
    if (key < 0 || key >= kKeys || !g_keys[key].used.load(std::memory_order_relaxed)) return EINVAL_;
    self_object()->key_values[key] = value;
    return 0;
}

// --- threads -----------------------------------------------------------------

struct Attr {
    uint32_t flags;  // bit 0: detached
    uint32_t pad;
    uint64_t stack_base;
    uint64_t stack_size;
    uint64_t guard_size;
    int32_t sched_policy;
    int32_t sched_priority;
    uint8_t reserved[16];
};
static_assert(sizeof(Attr) == 56);

constexpr uint64_t kDefaultStack = 1024 * 1024;

int pthread_attr_init_(Attr* a) {
    std::memset(a, 0, sizeof *a);
    a->stack_size = kDefaultStack;
    a->guard_size = 4096;
    return 0;
}
int pthread_attr_destroy_(Attr*) { return 0; }
int pthread_attr_setdetachstate_(Attr* a, int state) {
    a->flags = state ? (a->flags | 1) : (a->flags & ~1u);
    return 0;
}
int pthread_attr_getdetachstate_(const Attr* a, int* state) {
    *state = (a->flags & 1) ? 1 : 0;
    return 0;
}
int pthread_attr_setstacksize_(Attr* a, uint64_t size) {
    if (size < 16384) return EINVAL_;
    a->stack_size = size;
    return 0;
}
int pthread_attr_getstacksize_(const Attr* a, uint64_t* size) {
    *size = a->stack_size;
    return 0;
}
int pthread_attr_setstack_(Attr* a, uint64_t base, uint64_t size) {
    if (size < 16384) return EINVAL_;
    a->stack_base = base;
    a->stack_size = size;
    return 0;
}
int pthread_attr_getstack_(const Attr* a, uint64_t* base, uint64_t* size) {
    *base = a->stack_base;
    *size = a->stack_size;
    return 0;
}
int pthread_attr_setguardsize_(Attr* a, uint64_t size) {
    a->guard_size = size;
    return 0;
}
int pthread_attr_getguardsize_(const Attr* a, uint64_t* size) {
    *size = a->guard_size;
    return 0;
}
int pthread_attr_setschedpolicy_(Attr* a, int policy) {
    a->sched_policy = policy;
    return 0;
}
int pthread_attr_getschedpolicy_(const Attr* a, int* policy) {
    *policy = a->sched_policy;
    return 0;
}
int pthread_attr_setschedparam_(Attr* a, const int32_t* param) {
    a->sched_priority = *param;
    return 0;
}
int pthread_attr_getschedparam_(const Attr* a, int32_t* param) {
    *param = a->sched_priority;
    return 0;
}
int pthread_attr_setinheritsched_(Attr*, int) { return 0; }
int pthread_attr_getinheritsched_(const Attr*, int* v) {
    *v = 0;
    return 0;
}
int pthread_attr_setscope_(Attr*, int scope) { return scope == 0 ? 0 : ENOTSUP; }
int pthread_attr_getscope_(const Attr*, int* scope) {
    *scope = 0;
    return 0;
}

int pthread_getattr_np_(uint64_t thread, Attr* a) {
    ThreadInfo* info = info_of(thread);
    if (!info) return ESRCH_;
    pthread_attr_init_(a);
    a->flags = (info->lifecycle.load() & kDetached) ? 1 : 0;
    a->stack_base = info->stack_base;
    a->stack_size = info->stack_size;
    a->guard_size = info->guard_size;
    return 0;
}

void run_thread_exit(GuestThread& t, ThreadInfo& info) {
    // C++ thread_local destructors, then cleanup handlers, then key destructors.
    while (!info.thread_atexit.empty()) {
        auto [dtor, obj] = info.thread_atexit.back();
        info.thread_atexit.pop_back();
        call_guest(t, dtor, {obj});
    }
    while (!info.cleanup.empty()) {
        const uint64_t record = info.cleanup.back();
        info.cleanup.pop_back();
        const uint64_t routine = *reinterpret_cast<uint64_t*>(record + 8), arg = *reinterpret_cast<uint64_t*>(record + 16);
        if (routine) call_guest(t, routine, {arg});
    }
    for (int round = 0; round < 4; ++round) {
        bool called = false;
        for (int key = 0; key < kKeys; ++key) {
            const uint64_t value = info.object->key_values[key];
            const uint64_t destructor = g_keys[key].destructor.load();
            if (!value || !destructor || !g_keys[key].used.load()) continue;
            info.object->key_values[key] = 0;
            call_guest(t, destructor, {value});
            called = true;
        }
        if (!called) break;
    }
}

[[noreturn]] void pthread_exit_(CallArg call, uint64_t retval) {
    GuestThread& t = call->thread();
    ThreadInfo* info = thread_info(t);
    if (info) {
        info->retval = retval;
        run_thread_exit(t, *info);
    }
    throw ThreadExit{0};
}

void release_thread(ThreadInfo* info) {
    if (info->own_stack && info->stack_base)
        address_space().munmap(info->stack_base - info->guard_size, info->stack_size + info->guard_size);
    if (info->area) address_space().munmap(info->area, kThreadTlsSize);
    if (info->done) os::event_close(info->done);
    gfree(info->object);
    delete info;
}

// The end of a guest thread, on its host thread, after its last guest code. Its
// record stays: whoever holds it may still ask for the result.
void end_thread(GuestThread& t, uint64_t routine) {
    tls_thread_exited(t.tpidr);
    finish_thread(t);
    end_guest_thread(t, routine);
}

void thread_main(void* param) {
    auto* info = static_cast<ThreadInfo*>(param);
    GuestThread& t = *info->thread;
    const os::Event done = info->done_signal;
    set_current_thread(&t);
    attach_guest_thread(t);
    CpuContext start{};
    start.pc = info->start_routine;
    start.x[0] = info->start_arg;
    start.x[30] = g_thread_exit_stub;
    start.sp = info->stack_base + info->stack_size;
    load_context(t, start);
    try {
        run_guest(t, false);
    } catch (const ThreadExit&) {
    }
    end_thread(t, info->start_routine);
    // The record belongs to the joiner or the detacher from here on, unless
    // the thread was detached before: they may release it at once, so the
    // thread signals through its own handle.
    if (info->lifecycle.fetch_or(kFinished) & kDetached) release_thread(info);
    else os::event_set(done);
    os::event_close(done);
}

int pthread_create_(uint64_t* out, const Attr* attr, uint64_t routine, uint64_t arg) {
    Attr defaults;
    pthread_attr_init_(&defaults);
    if (!attr) attr = &defaults;
    auto* t = new_guest_thread(routine);
    if (!reserve_cpu(*t)) {
        LOGW("thread", "pthread_create: too many threads");
        end_guest_thread(*t, routine);
        return EAGAIN_;
    }
    auto* info = new ThreadInfo();
    if (attr->flags & 1) info->lifecycle.store(kDetached);
    info->guard_size = page_up(attr->guard_size);
    if (attr->stack_base) {
        info->stack_base = attr->stack_base;
        info->stack_size = attr->stack_size;
    } else {
        info->stack_size = page_up(attr->stack_size ? attr->stack_size : kDefaultStack);
        const int64_t at = address_space().mmap(0, info->stack_size + info->guard_size, PROT_READ_ | PROT_WRITE_,
                                                MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_STACK_, nullptr, 0, "[anon:thread stack]");
        if (at < 0) {
            end_guest_thread(*t, routine);
            delete info;
            return EAGAIN_;
        }
        if (info->guard_size) address_space().mprotect(static_cast<uint64_t>(at), info->guard_size, PROT_NONE_);
        info->stack_base = static_cast<uint64_t>(at) + info->guard_size;
        info->own_stack = true;
    }
    info->start_routine = routine;
    info->start_arg = arg;
    info->done = os::event_create(true);
    info->done_signal = os::event_duplicate(info->done);

    t->tid = process().next_tid.fetch_add(1);
    t->name = self().name;
    t->sigmask = self().sigmask;
    info->thread = t;
    info->object = static_cast<PthreadObject*>(gcalloc(1, sizeof(PthreadObject)));
    info->object->self = reinterpret_cast<uint64_t>(info->object);
    info->object->tid = t->tid;
    info->object->info = reinterpret_cast<uint64_t>(info);
    t->tpidr = create_thread_area(t->tid);
    info->area = t->tpidr - kTlsSlotsBelow;
    *reinterpret_cast<uint64_t*>(t->tpidr + 8) = reinterpret_cast<uint64_t>(info->object);
    // A large reserved host stack: nested host -> guest calls recurse on it.
    const os::Thread h = info->done_signal ? os::thread_start(thread_main, info, 16ull << 20, true, &t->host_tid) : nullptr;
    if (!h) {
        end_guest_thread(*t, routine);
        info->thread = nullptr;
        if (info->done_signal) os::event_close(info->done_signal);
        release_thread(info);
        return EAGAIN_;
    }
    t->host_thread = h;
    register_main_thread(t);  // adds it, complete, to the process's thread table
    // The last use of the record here: a detached thread releases it when it ends.
    *out = reinterpret_cast<uint64_t>(info->object);
    os::thread_resume(h);
    return 0;
}

int pthread_join_(uint64_t thread, uint64_t* retval) {
    ThreadInfo* info = info_of(thread);
    if (!info) return ESRCH_;
    if (info->lifecycle.load() & (kDetached | kJoined)) return EINVAL_;
    if (info->object == self_object()) return EDEADLK_;
    leave_jit_to_wait();
    uint32_t state = info->lifecycle.load();
    do {
        if (state & (kDetached | kJoined)) return EINVAL_;
    } while (!info->lifecycle.compare_exchange_weak(state, state | kJoined));
    // Signals still reach the joining thread (a GC suspending every thread):
    // whatever queues one sets the thread's event.
    GuestThread& me = self();
    const os::Event events[2] = {info->done, me.event};
    for (;;) {
        me.blocked_in.store("join", std::memory_order_relaxed);
        const int set = os::wait_any(events, 2);
        me.blocked_in.store(nullptr, std::memory_order_relaxed);
        if (set == 0) break;
        if (set != 1) fatal("pthread_join: the wait failed");
        deliver_signals_now(me);
    }
    if (retval) *retval = info->retval;
    release_thread(info);
    return 0;
}

int pthread_detach_(uint64_t thread) {
    ThreadInfo* info = info_of(thread);
    if (!info) return ESRCH_;
    uint32_t state = info->lifecycle.load();
    do {
        if (state & (kDetached | kJoined)) return EINVAL_;
    } while (!info->lifecycle.compare_exchange_weak(state, state | kDetached));
    // Finished already: nobody else will release it.
    if (state & kFinished) release_thread(info);
    return 0;
}

uint64_t pthread_self_() { return reinterpret_cast<uint64_t>(self_object()); }
int pthread_equal_(uint64_t a, uint64_t b) { return a == b; }

// Calls `use` with the thread behind a pthread_t while it cannot finish (a
// thread leaves the table under the same lock before it goes): what `use`
// returns, or ESRCH. The pthread_t may be of a thread that is gone, so it is
// looked up and not followed, as bionic does.
template <class Use>
int with_live_thread(uint64_t thread, Use&& use) {
    std::lock_guard<std::mutex> held(process().threads_lock);
    for (auto& [tid, t] : process().threads) {
        uint64_t object = 0;
        if (t->tpidr && guest_read(t->tpidr + 8, &object, 8) && object == untag(thread)) return use(*t);
    }
    return ESRCH_;
}

int pthread_gettid_np_(uint64_t thread) {
    if (untag(thread) == pthread_self_()) return self().tid;
    int tid = -1;
    with_live_thread(thread, [&](GuestThread& t) { return tid = t.tid; });
    return tid;
}
int pthread_setname_np_(uint64_t thread, const char* name) {
    if (std::strlen(name) > 15) return ERANGE_;
    GuestThread* me = &self();
    return with_live_thread(thread, [&](GuestThread& t) {
        t.name = name;
        if (t.host_thread) os::thread_set_name(t.host_thread, name);
        else if (&t == me) os::set_this_thread_name(name);
        return 0;
    });
}
int pthread_getname_np_(uint64_t thread, char* out, size_t size) {
    return with_live_thread(thread, [&](GuestThread& t) {
        if (t.name.size() + 1 > size) return static_cast<int>(ERANGE_);
        std::memcpy(out, t.name.c_str(), t.name.size() + 1);
        return 0;
    });
}

int pthread_kill_(uint64_t thread, int sig) {
    int tid = 0;
    if (const int e = with_live_thread(thread, [&](GuestThread& t) {
            tid = t.tid;
            return 0;
        }))
        return e;
    const i64 r = sys_raw(131, static_cast<u64>(process().pid), static_cast<u64>(tid), static_cast<u64>(sig));
    return r < 0 ? static_cast<int>(-r) : 0;
}
int pthread_sigmask_(int how, u64 set, u64 old) {
    const i64 r = sys_raw(135, static_cast<u64>(how), set, old, 8);
    return r < 0 ? static_cast<int>(-r) : 0;
}
int pthread_setschedparam_(uint64_t thread, int, const int32_t*) {
    return with_live_thread(thread, [](GuestThread&) { return 0; });
}
int pthread_getschedparam_(uint64_t, int* policy, int32_t* param) {
    *policy = 0;
    *param = 0;
    return 0;
}
int pthread_setschedprio_(uint64_t, int) { return 0; }
int pthread_getcpuclockid_(uint64_t thread, int* clock) {
    return with_live_thread(thread, [&](GuestThread& t) {
        // Linux's per-thread CPU clock id.
        *clock = static_cast<int>((~static_cast<uint32_t>(t.tid) << 3) | 6);
        return 0;
    });
}
int pthread_atfork_(u64, u64, u64) { return 0; }
int register_atfork_(u64, u64, u64, u64) { return 0; }
int pthread_setcancelstate_(int, int* old) {
    if (old) *old = 0;
    return 0;
}
int pthread_yield_() {
    os::yield();
    return 0;
}

void cleanup_push_(uint64_t record, uint64_t routine, uint64_t arg) {
    *reinterpret_cast<uint64_t*>(record + 8) = routine;
    *reinterpret_cast<uint64_t*>(record + 16) = arg;
    if (ThreadInfo* info = thread_info(self())) info->cleanup.push_back(record);
}
void cleanup_pop_(CallArg call, uint64_t record, int execute) {
    ThreadInfo* info = thread_info(call->thread());
    if (info && !info->cleanup.empty() && info->cleanup.back() == record) info->cleanup.pop_back();
    if (execute) {
        const uint64_t routine = *reinterpret_cast<uint64_t*>(record + 8), arg = *reinterpret_cast<uint64_t*>(record + 16);
        if (routine) call_guest(call->thread(), routine, {arg});
    }
}

int cxa_thread_atexit_impl_(uint64_t dtor, uint64_t obj, uint64_t) {
    if (ThreadInfo* info = thread_info(self())) info->thread_atexit.push_back({dtor, obj});
    return 0;
}

// Whether native code of the app wants to run when the thread ends.
bool has_destructors(const ThreadInfo& info) {
    if (!info.thread_atexit.empty() || !info.cleanup.empty()) return true;
    for (int key = 0; key < kKeys; ++key)
        if (info.object->key_values[key] && g_keys[key].destructor.load()) return true;
    return false;
}

void end_adopted_thread(GuestThread& t) {
    ThreadInfo* info = thread_info(t);
    end_thread(t, info->start_routine);
    os::event_set(info->done);
    release_thread(info);
}

// The host thread that runs an adopted thread's destructors.
void run_adopted_exit(void* param) {
    GuestThread& t = *static_cast<GuestThread*>(param);
    set_current_thread(&t);
    try {
        run_thread_exit(t, *thread_info(t));
    } catch (const ThreadExit&) {  // pthread_exit in a destructor
    }
    end_adopted_thread(t);
}

// Called when a thread's start routine returns (its return value in x0).
void thread_return_(CallArg call, uint64_t retval) { pthread_exit_(call, retval); }

}  // namespace

ThreadInfo* thread_info(GuestThread& t) {
    if (!t.tpidr) return nullptr;
    auto* object = reinterpret_cast<PthreadObject*>(*reinterpret_cast<uint64_t*>(t.tpidr + 8));
    return object ? reinterpret_cast<ThreadInfo*>(object->info) : nullptr;
}

u64 create_thread_area(int) {
    const int64_t at = address_space().mmap(0, kThreadTlsSize, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_,
                                            nullptr, 0, "[anon:bionic TLS]");
    if (at < 0) fatal("cannot map a thread's TLS area");
    const uint64_t tp = static_cast<uint64_t>(at) + kTlsSlotsBelow;
    address_space().populate(static_cast<uint64_t>(at), 4096);
    *reinterpret_cast<uint64_t*>(tp + 5 * 8) = g_stack_guard;  // TLS_SLOT_STACK_GUARD
    tls_thread_created(tp);
    return tp;
}

void init_main_thread(GuestThread& t, u64 stack_base, u64 stack_size) {
    auto* info = new ThreadInfo();
    info->thread = &t;
    info->stack_base = stack_base;
    info->stack_size = stack_size;
    info->done = os::event_create(true);
    info->object = static_cast<PthreadObject*>(gcalloc(1, sizeof(PthreadObject)));
    info->object->self = reinterpret_cast<uint64_t>(info->object);
    info->object->tid = t.tid;
    info->object->info = reinterpret_cast<uint64_t>(info);
    t.tpidr = create_thread_area(t.tid);
    info->area = t.tpidr - kTlsSlotsBelow;
    *reinterpret_cast<uint64_t*>(t.tpidr + 8) = reinterpret_cast<uint64_t>(info->object);
}

u64 first_sigmask() { return linux_sockets ? 1ull << (SIGPIPE_ - 1) : 0; }

GuestThread* adopt_current_thread(bool for_java) {
    auto* t = new_guest_thread(0);
    if (for_java && !reserve_cpu(*t, true)) {
        end_guest_thread(*t, 0);
        return nullptr;
    }
    t->tid = process().next_tid.fetch_add(1);
    t->name = "java";
    t->sigmask = first_sigmask();
    t->host_thread = os::thread_self();
    t->host_tid = os::thread_id();
    register_main_thread(t);
    set_current_thread(t);
    attach_guest_thread(*t);
    constexpr uint64_t kStack = 1024 * 1024;
    const int64_t stack = address_space().mmap(0, kStack, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_STACK_,
                                               nullptr, 0, "[anon:java thread stack]");
    if (stack < 0) fatal("cannot map a stack for a Java thread");
    init_main_thread(*t, static_cast<uint64_t>(stack), kStack);
    ThreadInfo* info = thread_info(*t);
    info->own_stack = info->adopted = true;
    info->lifecycle.store(kDetached);  // as Android's Java threads: nobody can join them
    CpuContext context{};
    context.sp = static_cast<uint64_t>(stack) + kStack - 64;
    load_context(*t, context);
    return t;
}

void release_adopted_thread() {
    // AXRB_DIRECT_RELEASE_THREADS=0: such threads stay for ever.
    static const bool wanted = [] {
        const char* v = std::getenv("AXRB_DIRECT_RELEASE_THREADS");
        return !(v && v[0] == '0');
    }();
    GuestThread* t = current_thread();
    ThreadInfo* info = t ? thread_info(*t) : nullptr;
    if (!wanted || !info || !info->adopted || t->call_depth) return;
    if (!has_destructors(*info)) {
        end_adopted_thread(*t);
        return;
    }
    // On Android the destructors run after Java has let go of the thread and
    // woken whoever waits in Thread.join (Thread::Destroy in art/runtime/
    // thread.cc, then bionic's pthread_exit): they may need a lock that the
    // waiting thread holds. HotSpot gives no such moment. So the guest thread
    // moves to a host thread of its own for them, one Java knows nothing of.
    // They are mostly over at once, and then also before the join returns: an
    // app that forgot about them may free what they use right after it.
    constexpr int64_t kWait = 50'000'000;  // ns
    const os::Event done = os::event_duplicate(info->done);
    os::ThreadId id = 0;
    const os::Thread host = done ? os::thread_start(run_adopted_exit, t, 16ull << 20, true, &id) : nullptr;
    if (!host) {
        if (done) os::event_close(done);
        LOGW("thread", "no host thread to end thread %d on: it stays", t->tid);
        return;
    }
    os::Thread ended = host;
    {
        std::lock_guard<std::mutex> held(process().threads_lock);
        std::swap(t->host_thread, ended);
        t->host_tid = id;
    }
    if (ended) os::thread_close(ended);
    set_current_thread(nullptr);
    os::thread_resume(host);
    os::event_wait(done, kWait);
    os::event_close(done);
}

void register_libc_pthread(HostLibrary& lib) {
    os::random_bytes(&g_stack_guard, 8);
    g_stack_guard &= ~0xffull;  // a zero low byte, as glibc/bionic do, stops string overflows
    *reinterpret_cast<uint64_t*>(lib.data("__stack_chk_guard", 8, 8)) = g_stack_guard;
    {
        const uint64_t exit_fn = host_trampoline("libc.so:<thread return>", bind<&thread_return_>(), HostCallMode::RunLoop);
        // A guest return address for start routines: branch to the trampoline.
        const uint32_t code[] = {
            0x58000050u,  // ldr x16, #8
            0xd61f0200u,  // br x16
            static_cast<uint32_t>(exit_fn), static_cast<uint32_t>(exit_fn >> 32),
        };
        g_thread_exit_stub = guest_code(code, 4);
    }
    constexpr auto R = HostCallMode::RunLoop;
    lib.fn<&pthread_create_>("pthread_create");
    lib.fn<&pthread_join_>("pthread_join", R);
    lib.fn<&pthread_detach_>("pthread_detach");
    lib.fn<&pthread_exit_>("pthread_exit", R);
    lib.fn<&pthread_self_>("pthread_self");
    lib.fn<&pthread_equal_>("pthread_equal");
    lib.fn<&pthread_gettid_np_>("pthread_gettid_np");
    lib.fn<&pthread_setname_np_>("pthread_setname_np");
    lib.fn<&pthread_getname_np_>("pthread_getname_np");
    lib.fn<&pthread_kill_>("pthread_kill");
    lib.fn<&pthread_sigmask_>("pthread_sigmask");
    lib.fn<&pthread_sigmask_>("pthread_sigmask64");
    lib.fn<&pthread_setschedparam_>("pthread_setschedparam");
    lib.fn<&pthread_getschedparam_>("pthread_getschedparam");
    lib.fn<&pthread_setschedprio_>("pthread_setschedprio");
    lib.fn<&pthread_getcpuclockid_>("pthread_getcpuclockid");
    lib.fn<&pthread_getattr_np_>("pthread_getattr_np");
    lib.fn<&pthread_atfork_>("pthread_atfork");
    lib.fn<&register_atfork_>("__register_atfork");
    lib.fn<&pthread_setcancelstate_>("pthread_setcancelstate");
    lib.fn<&pthread_yield_>("pthread_yield");
    lib.fn<&cleanup_push_>("__pthread_cleanup_push");
    lib.fn<&cleanup_pop_>("__pthread_cleanup_pop", R);
    lib.fn<&cxa_thread_atexit_impl_>("__cxa_thread_atexit_impl");
    lib.fn<&pthread_attr_init_>("pthread_attr_init");
    lib.fn<&pthread_attr_destroy_>("pthread_attr_destroy");
    lib.fn<&pthread_attr_setdetachstate_>("pthread_attr_setdetachstate");
    lib.fn<&pthread_attr_getdetachstate_>("pthread_attr_getdetachstate");
    lib.fn<&pthread_attr_setstacksize_>("pthread_attr_setstacksize");
    lib.fn<&pthread_attr_getstacksize_>("pthread_attr_getstacksize");
    lib.fn<&pthread_attr_setstack_>("pthread_attr_setstack");
    lib.fn<&pthread_attr_getstack_>("pthread_attr_getstack");
    lib.fn<&pthread_attr_setguardsize_>("pthread_attr_setguardsize");
    lib.fn<&pthread_attr_getguardsize_>("pthread_attr_getguardsize");
    lib.fn<&pthread_attr_setschedpolicy_>("pthread_attr_setschedpolicy");
    lib.fn<&pthread_attr_getschedpolicy_>("pthread_attr_getschedpolicy");
    lib.fn<&pthread_attr_setschedparam_>("pthread_attr_setschedparam");
    lib.fn<&pthread_attr_getschedparam_>("pthread_attr_getschedparam");
    lib.fn<&pthread_attr_setinheritsched_>("pthread_attr_setinheritsched");
    lib.fn<&pthread_attr_getinheritsched_>("pthread_attr_getinheritsched");
    lib.fn<&pthread_attr_setscope_>("pthread_attr_setscope");
    lib.fn<&pthread_attr_getscope_>("pthread_attr_getscope");
    lib.fn<&pthread_mutex_lock_>("pthread_mutex_lock");
    lib.fn<&pthread_mutex_trylock_>("pthread_mutex_trylock");
    lib.fn<&pthread_mutex_unlock_>("pthread_mutex_unlock");
    lib.fn<&pthread_mutex_timedlock_>("pthread_mutex_timedlock");
    lib.fn<&pthread_mutex_timedlock_monotonic_np_>("pthread_mutex_timedlock_monotonic_np");
    lib.fn<&pthread_mutex_clocklock_>("pthread_mutex_clocklock");
    lib.fn<&pthread_mutex_lock_timeout_np_>("pthread_mutex_lock_timeout_np");
    lib.fn<&pthread_mutex_init_>("pthread_mutex_init");
    lib.fn<&pthread_mutex_destroy_>("pthread_mutex_destroy");
    lib.fn<&pthread_mutexattr_init_>("pthread_mutexattr_init");
    lib.fn<&pthread_mutexattr_destroy_>("pthread_mutexattr_destroy");
    lib.fn<&pthread_mutexattr_settype_>("pthread_mutexattr_settype");
    lib.fn<&pthread_mutexattr_gettype_>("pthread_mutexattr_gettype");
    lib.fn<&pthread_mutexattr_setpshared_>("pthread_mutexattr_setpshared");
    lib.fn<&pthread_mutexattr_getpshared_>("pthread_mutexattr_getpshared");
    lib.fn<&pthread_mutexattr_setprotocol_>("pthread_mutexattr_setprotocol");
    lib.fn<&pthread_mutexattr_getprotocol_>("pthread_mutexattr_getprotocol");
    lib.fn<&pthread_cond_wait_>("pthread_cond_wait", R);
    lib.fn<&pthread_cond_timedwait_>("pthread_cond_timedwait", R);
    lib.fn<&pthread_cond_timedwait_monotonic_np_>("pthread_cond_timedwait_monotonic_np", R);
    lib.fn<&pthread_cond_timedwait_monotonic_np_>("pthread_cond_timedwait_monotonic", R);
    lib.fn<&pthread_cond_clockwait_>("pthread_cond_clockwait", R);
    lib.fn<&pthread_cond_timedwait_relative_np_>("pthread_cond_timedwait_relative_np", R);
    lib.fn<&pthread_cond_signal_>("pthread_cond_signal");
    lib.fn<&pthread_cond_broadcast_>("pthread_cond_broadcast");
    lib.fn<&pthread_cond_init_>("pthread_cond_init");
    lib.fn<&pthread_cond_destroy_>("pthread_cond_destroy");
    lib.fn<&pthread_condattr_init_>("pthread_condattr_init");
    lib.fn<&pthread_condattr_destroy_>("pthread_condattr_destroy");
    lib.fn<&pthread_condattr_setclock_>("pthread_condattr_setclock");
    lib.fn<&pthread_condattr_getclock_>("pthread_condattr_getclock");
    lib.fn<&pthread_condattr_setpshared_>("pthread_condattr_setpshared");
    lib.fn<&pthread_condattr_getpshared_>("pthread_condattr_getpshared");
    lib.fn<&pthread_rwlock_rdlock_>("pthread_rwlock_rdlock");
    lib.fn<&pthread_rwlock_tryrdlock_>("pthread_rwlock_tryrdlock");
    lib.fn<&pthread_rwlock_timedrdlock_>("pthread_rwlock_timedrdlock");
    lib.fn<&pthread_rwlock_timedrdlock_monotonic_np_>("pthread_rwlock_timedrdlock_monotonic_np");
    lib.fn<&pthread_rwlock_wrlock_>("pthread_rwlock_wrlock");
    lib.fn<&pthread_rwlock_trywrlock_>("pthread_rwlock_trywrlock");
    lib.fn<&pthread_rwlock_timedwrlock_>("pthread_rwlock_timedwrlock");
    lib.fn<&pthread_rwlock_timedwrlock_monotonic_np_>("pthread_rwlock_timedwrlock_monotonic_np");
    lib.fn<&pthread_rwlock_unlock_>("pthread_rwlock_unlock");
    lib.fn<&pthread_rwlock_init_>("pthread_rwlock_init");
    lib.fn<&pthread_rwlock_destroy_>("pthread_rwlock_destroy");
    lib.fn<&pthread_rwlockattr_init_>("pthread_rwlockattr_init");
    lib.fn<&pthread_rwlockattr_destroy_>("pthread_rwlockattr_destroy");
    lib.fn<&pthread_rwlockattr_setpshared_>("pthread_rwlockattr_setpshared");
    lib.fn<&pthread_rwlockattr_getpshared_>("pthread_rwlockattr_getpshared");
    lib.fn<&pthread_rwlockattr_setkind_np_>("pthread_rwlockattr_setkind_np");
    lib.fn<&pthread_rwlockattr_getkind_np_>("pthread_rwlockattr_getkind_np");
    lib.fn<&pthread_spin_init_>("pthread_spin_init");
    lib.fn<&pthread_spin_destroy_>("pthread_spin_destroy");
    lib.fn<&pthread_spin_lock_>("pthread_spin_lock");
    lib.fn<&pthread_spin_trylock_>("pthread_spin_trylock");
    lib.fn<&pthread_spin_unlock_>("pthread_spin_unlock");
    lib.fn<&pthread_barrier_init_>("pthread_barrier_init");
    lib.fn<&pthread_barrier_destroy_>("pthread_barrier_destroy");
    lib.fn<&pthread_barrier_wait_>("pthread_barrier_wait", R);
    lib.fn<&pthread_barrierattr_init_>("pthread_barrierattr_init");
    lib.fn<&pthread_barrierattr_destroy_>("pthread_barrierattr_destroy");
    lib.fn<&sem_init_>("sem_init");
    lib.fn<&sem_destroy_>("sem_destroy");
    lib.fn<&sem_wait_>("sem_wait");
    lib.fn<&sem_trywait_>("sem_trywait");
    lib.fn<&sem_timedwait_>("sem_timedwait");
    lib.fn<&sem_timedwait_monotonic_np_>("sem_timedwait_monotonic_np");
    lib.fn<&sem_clockwait_>("sem_clockwait");
    lib.fn<&sem_post_>("sem_post");
    lib.fn<&sem_getvalue_>("sem_getvalue");
    lib.fn<&sem_open_>("sem_open");
    lib.fn<&sem_close_>("sem_close");
    lib.fn<&sem_unlink_>("sem_unlink");
    lib.fn<&pthread_once_>("pthread_once", R);
    lib.fn<&pthread_key_create_>("pthread_key_create");
    lib.fn<&pthread_key_delete_>("pthread_key_delete");
    lib.fn<&pthread_getspecific_>("pthread_getspecific");
    lib.fn<&pthread_setspecific_>("pthread_setspecific");
}

}  // namespace axrb::hle::libc
