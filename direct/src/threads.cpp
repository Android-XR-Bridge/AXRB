#include "cpu.h"
#include "kernel.h"
#include "log.h"
#include "memory.h"
#include "platform/atomics.h"
#include "platform/faults.h"
#include "time_math.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <list>
#include <mutex>

namespace axrb {
using namespace linux_abi;

// ---------------------------------------------------------------------------
// Time

int64_t ticks_from_timespec_relative(const ktimespec& ts) {
    int64_t f = ticks_per_second();
    if (ts.tv_sec < 0) return 0;
    return add_time(scale_time(ts.tv_sec, f, 1), scale_time(ts.tv_nsec, f, 1000000000));
}

// The guest's counter register (cntpct(): the performance counter at 19.2
// MHz) in nanoseconds, so that clock_gettime computed from the register in
// guest code (the libc companion) and this one agree exactly.
int64_t monotonic_ns() {
    const uint64_t count = cntpct();
    return static_cast<int64_t>((count / 19200000u) * 1000000000u + (count % 19200000u) * 625u / 12u);
}

// ---------------------------------------------------------------------------
// Threads and blocking

GuestThread::GuestThread() { event = os::event_create(); }

GuestThread::~GuestThread() {
    if (event) os::event_close(event);
}

static bool signal_ready(GuestThread& thread) {
    uint64_t pending = thread.pending.load(std::memory_order_acquire);
    return (pending & ~thread.sigmask) != 0;
}

int64_t block_until(GuestThread& thread, const std::function<bool()>& ready, int64_t deadline, const char* why,
                    const std::function<int64_t()>& next) {
    for (;;) {
        if (ready()) return 0;
        if (signal_ready(thread)) return -EINTR_;
        if (deadline == -1) return -ETIMEDOUT_;
        int64_t wait_ns = os::kForever;
        if (deadline > 0) {
            const int64_t remaining = deadline - ticks_now();
            if (remaining <= 0) return ready() ? 0 : -ETIMEDOUT_;
            wait_ns = std::max<int64_t>(1, scale_time(remaining, 1000000000, ticks_per_second()));
        }
        if (const int64_t again = next ? next() : -1; again >= 0 && (wait_ns == os::kForever || again < wait_ns)) wait_ns = again;
        thread.blocked_in.store(why, std::memory_order_relaxed);
        os::event_wait(thread.event, wait_ns);
        thread.blocked_in.store(nullptr, std::memory_order_relaxed);
    }
}

static bool g_linux_epoll = false;
void use_linux_epoll() { g_linux_epoll = true; }
bool linux_epoll() { return g_linux_epoll; }

void WaitQueue::add(GuestThread* thread) {
    std::lock_guard<std::mutex> held(state_->lock);
    state_->waiters.push_back(thread);
}

void WaitQueue::remove(GuestThread* thread) {
    std::lock_guard<std::mutex> held(state_->lock);
    auto it = std::find(state_->waiters.begin(), state_->waiters.end(), thread);
    if (it != state_->waiters.end()) state_->waiters.erase(it);
}

void WaitQueue::wake_all(uint32_t events) {
    std::lock_guard<std::mutex> held(state_->lock);
    if (g_linux_epoll) {
        if (events & kReadEvents) state_->readable.fetch_add(1, std::memory_order_release);
        if (events & kWriteEvents) state_->writable.fetch_add(1, std::memory_order_release);
        if (events & (POLLERR_ | POLLHUP_)) state_->changed.fetch_add(1, std::memory_order_release);
        for (const Listening& l : state_->listeners)
            if (events & (l.events | POLLERR_ | POLLHUP_)) l.who->changed(l.key);
    }
    for (GuestThread* thread : state_->waiters) os::event_set(thread->event);
}

void WaitQueue::listen(std::shared_ptr<Listener> who, int key, uint32_t events) {
    for (uint32_t kind : {kReadEvents, kWriteEvents})  // as edges() has it
        if (events & kind) events |= kind;
    std::lock_guard<std::mutex> held(state_->lock);
    state_->listeners.push_back({std::move(who), key, events});
}

void WaitQueue::unlisten(const Listener* who, int key) {
    std::lock_guard<std::mutex> held(state_->lock);
    std::erase_if(state_->listeners, [&](const Listening& l) { return l.who.get() == who && l.key == key; });
}

uint64_t WaitQueue::edges(uint32_t events) const {
    uint64_t count = state_->changed.load(std::memory_order_acquire);
    if (events & kReadEvents) count += state_->readable.load(std::memory_order_acquire);
    if (events & kWriteEvents) count += state_->writable.load(std::memory_order_acquire);
    return count;
}

// ---------------------------------------------------------------------------
// Futexes

namespace {

// A sleeping thread, on its own stack. A waker unlinks it, copies what it
// needs and sets `woken` last: from then on the waiter may return and the
// record is gone.
struct FutexWaiter {
    std::atomic<uint64_t> key;  // futex_key(); changes (requeue) only under both buckets' locks
    uint32_t bitset;
    os::Event event;
    std::atomic<bool> woken{false};
    FutexWaiter* prev = nullptr;
    FutexWaiter* next = nullptr;
};

struct alignas(64) Bucket {
    std::mutex lock;
    // The waiters queued here, readable without the lock: a wake that finds
    // none (the common case) does not take it.
    std::atomic<uint32_t> waiting{0};
    FutexWaiter* head = nullptr;
    FutexWaiter* tail = nullptr;

    void push(FutexWaiter* w) {
        w->prev = tail;
        w->next = nullptr;
        (tail ? tail->next : head) = w;
        tail = w;
    }
    void unlink(FutexWaiter* w) {
        (w->prev ? w->prev->next : head) = w->next;
        (w->next ? w->next->prev : tail) = w->prev;
        w->prev = w->next = nullptr;
    }
};

Bucket g_buckets[1024];
Bucket& bucket_for(uint64_t key) { return g_buckets[(key >> 2) % 1024]; }

// Threads are woken after the bucket's lock is released (a thread woken under
// it would run straight into the lock). That leaves a moment in which the
// waker holds the event of a thread that may already be running again, and
// could even exit: wakers hold one of these locks shared while they hold
// events, and a thread that exits passes through all of them (finish_thread)
// before its event is closed. Striped so that wakers do not share a line.
struct alignas(64) WakeGuard {
    os::SharedLock lock;
};
constexpr unsigned kWakeGuards = 32;
WakeGuard g_wake_guards[kWakeGuards];

WakeGuard& wake_guard() {
    static std::atomic<unsigned> next{0};
    static thread_local WakeGuard* mine = &g_wake_guards[next.fetch_add(1, std::memory_order_relaxed) % kWakeGuards];
    return *mine;
}

void await_wakers() {
    for (WakeGuard& guard : g_wake_guards) {
        guard.lock.lock();
        guard.lock.unlock();
    }
}

// The events of the threads one futex operation wakes, set when it goes out
// of scope: declare it before the bucket locks.
class WakeBatch {
public:
    WakeBatch() = default;
    WakeBatch(const WakeBatch&) = delete;
    WakeBatch& operator=(const WakeBatch&) = delete;
    ~WakeBatch() {
        if (!guard_) return;
        flush();
        guard_->lock.unlock_shared();
    }
    // Before the waiter is marked woken.
    void add(os::Event event) {
        if (!guard_) {
            guard_ = &wake_guard();
            guard_->lock.lock_shared();
        }
        if (count_ == kCapacity) flush();  // a very large broadcast: the rest under the bucket's lock
        events_[count_++] = event;
    }

private:
    void flush() {
        for (int i = 0; i < count_; ++i) os::event_set(events_[i]);
        count_ = 0;
    }
    static constexpr int kCapacity = 64;
    WakeGuard* guard_ = nullptr;
    int count_ = 0;
    os::Event events_[kCapacity];
};

int wake_locked(Bucket& b, uint64_t key, int count, uint32_t bitset, WakeBatch& batch) {
    int woken = 0;
    for (FutexWaiter* w = b.head; w && woken < count;) {
        FutexWaiter* next = w->next;
        if (w->key.load(std::memory_order_relaxed) == key && (w->bitset & bitset)) {
            batch.add(w->event);
            b.unlink(w);
            b.waiting.fetch_sub(1, std::memory_order_relaxed);
            w->woken.store(true, std::memory_order_release);  // w is not ours any more
            ++woken;
        }
        w = next;
    }
    return woken;
}

int64_t futex_wait(GuestThread& t, uint64_t address, uint64_t key, uint32_t expected, int64_t deadline, uint32_t bitset) {
    if (!bitset) return -EINVAL_;
    if (address & 3) return -EINVAL_;
    if (deadline == -1) {  // expired already: the comparison still comes first
        uint32_t current = 0;
        if (!guest_read(address, &current, 4)) return -EFAULT_;
        return current != expected ? -EAGAIN_ : -ETIMEDOUT_;
    }
    FutexWaiter waiter;
    waiter.key.store(key, std::memory_order_relaxed);
    waiter.bitset = bitset;
    waiter.event = t.event;
    {
        Bucket& b = bucket_for(key);
        std::lock_guard<std::mutex> held(b.lock);
        // Announced (with a full barrier) before the word is read: a waker
        // that changed the word and then sees no waiter here did so before
        // this read, so the comparison below fails. See futex_wake.
        b.waiting.fetch_add(1, std::memory_order_seq_cst);
        uint32_t current = 0;
        const bool readable = guest_read(address, &current, 4);
        if (!readable || current != expected) {
            b.waiting.fetch_sub(1, std::memory_order_relaxed);
            return readable ? -EAGAIN_ : -EFAULT_;
        }
        b.push(&waiter);
    }
    ++t.futex_waits;
    const int64_t before = ticks_now();
    const int64_t r = block_until(t, [&] { return waiter.woken.load(std::memory_order_acquire); }, deadline, "futex");
    ++t.futex_sleeps;
    t.futex_sleep_ticks += static_cast<uint64_t>(ticks_now() - before);
    if (r == 0) return 0;  // woken: the waker unlinked the record
    // A timeout or a signal. The record is still queued unless a wake (which
    // then counts) or a requeue to another bucket got there first.
    for (;;) {
        const uint64_t at = waiter.key.load(std::memory_order_acquire);
        Bucket& b = bucket_for(at);
        std::lock_guard<std::mutex> held(b.lock);
        if (waiter.woken.load(std::memory_order_acquire)) return 0;
        if (waiter.key.load(std::memory_order_relaxed) != at) continue;
        b.unlink(&waiter);
        b.waiting.fetch_sub(1, std::memory_order_relaxed);
        return r;
    }
}

int64_t futex_wake(uint64_t key, int count, uint32_t bitset) {
    if (!bitset) return -EINVAL_;
    GuestThread* t = current_thread();
    if (t) ++t->futex_wakes;
    Bucket& b = bucket_for(key);
    // The caller changed the futex word (perhaps with a plain store that is
    // still in this processor's store buffer) and a waiter announces itself
    // before it reads the word: with the barrier, one of the two sees the
    // other, as in the kernel's futex_wake.
    atomics::full_barrier();
    if (count <= 0 || b.waiting.load(std::memory_order_seq_cst) == 0) return 0;
    WakeBatch batch;
    int woken;
    {
        std::lock_guard<std::mutex> held(b.lock);
        woken = wake_locked(b, key, count, bitset, batch);
    }
    if (t && woken) ++t->futex_wake_hits;
    return woken;
}

struct TwoBuckets {
    TwoBuckets(Bucket& a, Bucket& b)
        : first(&a < &b ? a.lock : b.lock, std::defer_lock), second(&a < &b ? b.lock : a.lock, std::defer_lock) {
        first.lock();
        if (&a != &b) second.lock();
    }
    std::unique_lock<std::mutex> first, second;
};

// `from` and `to` are keys, `address` is where the word to compare is.
int64_t futex_requeue(uint64_t from, uint64_t to, uint64_t address, int wake, int requeue, bool compare, uint32_t expected) {
    if (wake < 0 || requeue < 0) return -EINVAL_;
    if ((from | to) & 3) return -EINVAL_;
    Bucket& a = bucket_for(from);
    Bucket& b = bucket_for(to);
    WakeBatch batch;
    TwoBuckets held(a, b);
    if (compare) {
        uint32_t current = 0;
        if (!guest_read(address, &current, 4)) return -EFAULT_;
        if (current != expected) return -EAGAIN_;
    }
    int woken = wake_locked(a, from, wake, ~0u, batch);
    int moved = 0;
    for (FutexWaiter* w = a.head; w && moved < requeue;) {
        FutexWaiter* next = w->next;
        if (w->key.load(std::memory_order_relaxed) == from) {
            if (from != to) {  // to itself: they stay where they are
                a.unlink(w);
                a.waiting.fetch_sub(1, std::memory_order_relaxed);
                w->key.store(to, std::memory_order_release);
                b.waiting.fetch_add(1, std::memory_order_seq_cst);
                b.push(w);
            }
            ++moved;
        }
        w = next;
    }
    return woken + moved;
}

bool futex_atomic_op(uint64_t address, uint32_t encoded_op, uint32_t oparg, uint32_t& old) {
    return faults::guarded([&] {
        uint32_t prev = static_cast<uint32_t>(atomics::load(address, 4)), next;
        for (;;) {
            switch (encoded_op) {
                case 0: next = oparg; break;
                case 1: next = prev + oparg; break;
                case 2: next = prev | oparg; break;
                case 3: next = prev & ~oparg; break;
                default: next = prev ^ oparg; break;
            }
            const uint32_t seen = static_cast<uint32_t>(atomics::compare_exchange(address, prev, next, 4));
            if (seen == prev) break;
            prev = seen;
        }
        old = prev;
    });
}

int64_t futex_wake_op(uint64_t key, uint64_t key2, uint64_t uaddr2, int count, int count2, uint32_t op) {
    if ((key | uaddr2) & 3) return -EINVAL_;
    Bucket& a = bucket_for(key);
    Bucket& b = bucket_for(key2);
    WakeBatch batch;
    TwoBuckets held(a, b);
    uint32_t encoded_op = (op >> 28) & 7, cmp = (op >> 24) & 15;
    uint32_t oparg = (op >> 12) & 0xfff, cmparg = op & 0xfff;
    if ((op >> 28) & 8) oparg = 1u << (oparg & 31);
    uint32_t old = 0;
    if (!futex_atomic_op(uaddr2, encoded_op, oparg, old)) return -EFAULT_;
    int woken = wake_locked(a, key, count, ~0u, batch);
    bool hit;
    switch (cmp) {
        case 0: hit = old == cmparg; break;
        case 1: hit = old != cmparg; break;
        case 2: hit = static_cast<int32_t>(old) < static_cast<int32_t>(cmparg); break;
        case 3: hit = static_cast<int32_t>(old) <= static_cast<int32_t>(cmparg); break;
        case 4: hit = static_cast<int32_t>(old) > static_cast<int32_t>(cmparg); break;
        default: hit = static_cast<int32_t>(old) >= static_cast<int32_t>(cmparg); break;
    }
    if (hit) woken += wake_locked(b, key2, count2, ~0u, batch);
    return woken;
}

// Priority inheritance is not modelled; ownership and hand-off follow the
// kernel's protocol on the futex word.
int64_t futex_lock_pi(GuestThread& t, uint64_t address, uint64_t key, int64_t deadline, bool try_only) {
    if (address & 3) return -EINVAL_;
    for (;;) {
        uint32_t v;
        if (!guest_read(address, &v, 4)) return -EFAULT_;
        if ((v & FUTEX_TID_MASK_) == static_cast<uint32_t>(t.tid)) return -EDEADLK_;
        if ((v & FUTEX_TID_MASK_) == 0) {
            if (atomics::compare_exchange(address, v, static_cast<uint32_t>(t.tid) | (v & FUTEX_WAITERS_), 4) == v) return 0;
            continue;
        }
        if (try_only) return -EAGAIN_;
        if (!(v & FUTEX_WAITERS_)) {
            if (atomics::compare_exchange(address, v, v | FUTEX_WAITERS_, 4) != v) continue;
            v |= FUTEX_WAITERS_;
        }
        int64_t r = futex_wait(t, address, key, v, deadline, ~0u);
        if (r == -ETIMEDOUT_ || r == -EINTR_) return r;
    }
}

int64_t futex_unlock_pi(GuestThread& t, uint64_t address, uint64_t key) {
    if (address & 3) return -EINVAL_;
    Bucket& b = bucket_for(key);
    WakeBatch batch;
    std::lock_guard<std::mutex> held(b.lock);
    uint32_t value;
    if (!guest_read(address, &value, 4)) return -EFAULT_;
    if ((value & FUTEX_TID_MASK_) != static_cast<uint32_t>(t.tid)) return -EPERM_;
    // The word stays marked while threads sleep on it: the one woken now
    // takes it with the mark, so that its unlock comes here too and wakes the
    // next (user space unlocks an unmarked word without a system call).
    bool waiters = false;
    for (FutexWaiter* w = b.head; w && !waiters; w = w->next) waiters = w->key.load(std::memory_order_relaxed) == key;
    atomics::exchange(address, waiters ? FUTEX_WAITERS_ : 0, 4);
    wake_locked(b, key, 1, ~0u, batch);
    return 0;
}

int64_t timeout_deadline(uint64_t timeout_addr, bool absolute, bool realtime, int64_t& deadline) {
    deadline = 0;
    if (!timeout_addr) return 0;
    ktimespec ts;
    if (!guest_read(timeout_addr, &ts, sizeof ts)) return -EFAULT_;
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) return -EINVAL_;
    if (absolute) {
        int64_t target = add_time(scale_time(ts.tv_sec, 1000000000, 1), ts.tv_nsec);
        int64_t now = realtime ? realtime_ns() : monotonic_ns();
        int64_t left = target - now;
        deadline = left <= 0 ? -1 : add_time(ticks_now(), scale_time(left, ticks_per_second(), 1000000000));
    } else {
        int64_t ticks = ticks_from_timespec_relative(ts);
        deadline = ticks == 0 ? -1 : add_time(ticks_now(), ticks);
    }
    return 0;
}

}  // namespace

uint64_t futex_key(uint64_t address, int op) { return (op & FUTEX_PRIVATE_FLAG_) ? address : address_space().futex_key(address); }

int64_t do_futex(GuestThread& t, uint64_t uaddr, int op, uint32_t val, uint64_t timeout, uint64_t uaddr2, uint32_t val3) {
    int cmd = op & 127;
    const uint64_t key = futex_key(uaddr, op);
    bool realtime = (op & FUTEX_CLOCK_REALTIME_) != 0;
    switch (cmd) {
        case FUTEX_WAIT_: {
            int64_t deadline;
            if (int64_t e = timeout_deadline(timeout, false, false, deadline)) return e;
            return futex_wait(t, uaddr, key, val, deadline, ~0u);
        }
        case FUTEX_WAIT_BITSET_: {
            int64_t deadline;
            if (int64_t e = timeout_deadline(timeout, true, realtime, deadline)) return e;
            const int64_t result = futex_wait(t, uaddr, key, val, deadline, val3);
            if (trace_enabled("wait")) {
                static thread_local unsigned reports = 0;
                if (reports++ < 16) {
                    ktimespec ts{};
                    if (timeout) guest_read(timeout, &ts, sizeof ts);
                    LOGI("wait", "tid=%d name=%s op=%x timeout=%lld.%09lld realtime=%d now=%lld deadline=%lld result=%lld",
                         t.tid, t.name.c_str(), op, (long long)ts.tv_sec, (long long)ts.tv_nsec,
                         realtime, (long long)(realtime ? realtime_ns() : monotonic_ns()),
                         (long long)deadline, (long long)result);
                }
            }
            return result;
        }
        case FUTEX_WAKE_: return futex_wake(key, static_cast<int>(val), ~0u);
        case FUTEX_WAKE_BITSET_: return futex_wake(key, static_cast<int>(val), val3);
        case FUTEX_REQUEUE_:
            return futex_requeue(key, futex_key(uaddr2, op), uaddr, static_cast<int>(val), static_cast<int>(timeout), false, 0);
        case FUTEX_CMP_REQUEUE_:
            return futex_requeue(key, futex_key(uaddr2, op), uaddr, static_cast<int>(val), static_cast<int>(timeout), true, val3);
        case FUTEX_WAKE_OP_:
            return futex_wake_op(key, futex_key(uaddr2, op), uaddr2, static_cast<int>(val), static_cast<int>(timeout), val3);
        case FUTEX_LOCK_PI_:
        case FUTEX_LOCK_PI2_: {
            int64_t deadline;
            if (int64_t e = timeout_deadline(timeout, true, cmd == FUTEX_LOCK_PI_ || realtime, deadline)) return e;
            return futex_lock_pi(t, uaddr, key, deadline, false);
        }
        case FUTEX_TRYLOCK_PI_: return futex_lock_pi(t, uaddr, key, 0, true);
        case FUTEX_UNLOCK_PI_: return futex_unlock_pi(t, uaddr, key);
        default:
            LOGW("futex", "unsupported futex op %d", op);
            return -ENOSYS_;
    }
}

// ---------------------------------------------------------------------------
// Thread lifecycle

static void register_thread(GuestThread* thread) {
    std::lock_guard<std::mutex> held(process().threads_lock);
    process().threads[thread->tid] = thread;
}

static void unregister_thread(GuestThread* thread) {
    std::lock_guard<std::mutex> held(process().threads_lock);
    process().threads.erase(thread->tid);
}

int64_t wake_futex(uint64_t address, int count) { return futex_wake(address, count, ~0u); }
int64_t wake_futex_bitset(uint64_t address, int count, uint32_t bitset) { return futex_wake(address, count, bitset); }

// Calls `use` with the thread `tid` while it cannot go away (a thread leaves
// the table before it is deleted). False if there is no such thread.
template <class Use>
static bool with_thread(int tid, Use&& use) {
    std::lock_guard<std::mutex> held(process().threads_lock);
    auto it = process().threads.find(tid);
    if (it == process().threads.end()) return false;
    use(*it->second);
    return true;
}

void register_main_thread(GuestThread* thread) { register_thread(thread); }

// The end of a thread, as the kernel does it: CLONE_CHILD_CLEARTID's word is
// zeroed and woken (pthread_join waits on it), robust futexes are released.
void finish_thread(GuestThread& thread) {
    if (thread.robust_list) {
        // struct robust_list_head { next; futex_offset; list_op_pending; }
        uint64_t head[3] = {};
        if (guest_read(thread.robust_list, head, sizeof head)) {
            auto release = [&](uint64_t entry) {
                uint64_t word = entry + head[1];
                uint32_t value = 0;
                if (!guest_read(word, &value, 4)) return;
                if ((value & FUTEX_TID_MASK_) != static_cast<uint32_t>(thread.tid)) return;
                uint32_t updated = (value & FUTEX_WAITERS_) | FUTEX_OWNER_DIED_;
                guest_write(word, &updated, 4);
                if (value & FUTEX_WAITERS_) futex_wake(futex_key(word, 0), 1, ~0u);
            };
            uint64_t entry = head[0];
            for (int guard = 0; entry && entry != thread.robust_list && guard < 2048; ++guard) {
                release(entry);
                if (!guest_read(entry, &entry, 8)) break;
            }
            if (head[2]) release(head[2]);
        }
    }
    if (thread.clear_child_tid) {
        uint32_t zero = 0;
        guest_write(thread.clear_child_tid, &zero, 4);
        futex_wake(futex_key(thread.clear_child_tid, 0), 1 << 30, ~0u);
    }
    unregister_thread(&thread);
    // Nothing holds the thread's event beyond this: it can be closed.
    await_wakers();
}

static void thread_entry(void* param) {
    os::this_thread_is_interactive();
    auto* thread = static_cast<GuestThread*>(param);
    set_current_thread(thread);
    attach_cpu(*thread);
    CpuContext* start = static_cast<CpuContext*>(thread->java_thread);  // the child's first register state
    thread->java_thread = nullptr;
    load_context(*thread, *start);
    delete start;
    try {
        run_guest(*thread, false);
    } catch (const ThreadExit& exit) {
        thread->exit_code = exit.code;
    }
    finish_thread(*thread);
    detach_cpu(*thread);
    if (thread->host_thread) os::thread_close(thread->host_thread);
    delete thread;
}

// Host-side stacks are large because the Java interpreter and nested guest
// calls recurse on them; only touched pages are committed.
constexpr size_t kHostStack = 64ull << 20;

static int64_t do_clone(GuestThread& parent, uint64_t flags, uint64_t newsp, uint64_t ptid, uint64_t tls, uint64_t ctid) {
    if (!(flags & CLONE_VM_) || (flags & CLONE_VFORK_)) {
        // fork/vfork: a second address space is not something one process can
        // provide. Callers (crash handlers, Runtime.exec) see the failure.
        LOGW("thread", "fork-style clone (flags %llx) refused", (unsigned long long)flags);
        return -ENOSYS_;
    }
    auto* child = new GuestThread();
    child->tid = process().next_tid.fetch_add(1);
    child->tpidr = (flags & CLONE_SETTLS_) ? tls : parent.tpidr;
    child->sigmask = parent.sigmask;
    child->name = parent.name;
    if (!reserve_cpu(*child)) {
        delete child;
        return -EAGAIN_;
    }
    if (flags & CLONE_CHILD_CLEARTID_) child->clear_child_tid = ctid;
    auto* start = new CpuContext();
    save_context(parent, *start);
    start->x[0] = 0;
    if (newsp) start->sp = newsp;
    child->java_thread = start;
    if (flags & CLONE_PARENT_SETTID_) guest_write(ptid, &child->tid, 4);
    if (flags & CLONE_CHILD_SETTID_) guest_write(ctid, &child->tid, 4);
    os::Thread h = os::thread_start(thread_entry, child, kHostStack, true, &child->host_tid);
    if (!h) {
        unreserve_cpu(*child);
        delete start;
        delete child;
        return -EAGAIN_;
    }
    child->host_thread = h;
    int tid = child->tid;
    register_thread(child);  // complete before others can find it
    TRACE("thread", "clone flags %llx -> tid %d", (unsigned long long)flags, tid);
    os::thread_resume(h);
    return tid;
}

int guest_cpu_count() {
    static int count = [] {
        if (const char* text = std::getenv("AXRB_DIRECT_CPUS")) return std::clamp(std::atoi(text), 1, 64);
        return std::clamp(os::processor_count(), 2, 8);
    }();
    return count;
}

int64_t sys_threads(GuestThread& t, uint64_t nr, const uint64_t* a, bool& handled) {
    handled = true;
    switch (nr) {
        case 98:  // futex
            return do_futex(t, a[0], static_cast<int>(a[1]), static_cast<uint32_t>(a[2]), a[3], a[4], static_cast<uint32_t>(a[5]));
        case 220:  // clone(flags, newsp, ptid, tls, ctid)
            return do_clone(t, a[0], a[1], a[2], a[3], a[4]);
        case 435: {  // clone3
            uint64_t args[11] = {};
            if (!guest_read(a[0], args, std::min<uint64_t>(a[1], sizeof args))) return -EFAULT_;
            // flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls
            uint64_t sp = args[5] ? args[5] + args[6] : 0;
            return do_clone(t, args[0] | (args[4] & 0xff), sp, args[3], args[7], args[2]);
        }
        case 93:  // exit
            throw ThreadExit{static_cast<int>(a[0])};
        case 94: {  // exit_group
            LOGI("process", "exit_group(%d)", static_cast<int>(a[0]));
            if (trace_enabled("exit")) {
                dump_thread_state(t, "exit_group caller (diagnostic trace)");
                CpuContext context;
                save_context(t, context);
                auto describe_mapping = [](uint64_t address) {
                    address_space().for_each([&](const Vma& vma) {
                        if (address >= vma.start && address < vma.end)
                            LOGI("process", "exit address %llx: %s file-offset=%llx mapping=%llx-%llx",
                                 (unsigned long long)address, vma.name.c_str(),
                                 (unsigned long long)(vma.offset + address - vma.start),
                                 (unsigned long long)vma.start, (unsigned long long)vma.end);
                    });
                };
                describe_mapping(context.pc);
                describe_mapping(context.x[30]);
                uint64_t fp = context.x[29];
                for (int depth = 0; depth < 16 && fp; ++depth) {
                    uint64_t frame[2];
                    if ((fp & 7) || !guest_read(fp, frame, sizeof frame)) break;
                    describe_mapping(frame[1]);
                    if (frame[0] <= fp) break;
                    fp = frame[0];
                }
            }
            process().exiting = true;
            log_flush();
            os::exit_process(static_cast<int>(a[0] & 0xff));
        }
        case 96:  // set_tid_address
            t.clear_child_tid = a[0];
            return t.tid;
        case 99:  // set_robust_list
            t.robust_list = a[0];
            t.robust_list_len = a[1];
            return 0;
        case 100: {  // get_robust_list
            uint64_t head = t.robust_list, len = t.robust_list_len;
            if (a[0] && static_cast<int>(a[0]) != t.tid &&
                !with_thread(static_cast<int>(a[0]), [&](GuestThread& target) {
                    head = target.robust_list;
                    len = target.robust_list_len;
                }))
                return -ESRCH_;
            if (!guest_write(a[1], &head, 8) || !guest_write(a[2], &len, 8)) return -EFAULT_;
            return 0;
        }
        case 178: return t.tid;                       // gettid
        case 172: return process().pid;               // getpid
        case 173: return 1;                           // getppid
        case 124: os::yield(); return 0;              // sched_yield
        case 122: return 0;                           // sched_setaffinity
        case 123: {                                   // sched_getaffinity
            uint64_t size = a[1];
            if (size < 8) return -EINVAL_;
            uint64_t mask = (guest_cpu_count() >= 64) ? ~0ull : ((1ull << guest_cpu_count()) - 1);
            std::vector<uint8_t> bytes(static_cast<size_t>(std::min<uint64_t>(size, 128)), 0);
            std::memcpy(bytes.data(), &mask, 8);
            if (!guest_write(a[2], bytes.data(), bytes.size())) return -EFAULT_;
            return static_cast<int64_t>(bytes.size());
        }
        case 118: case 119: return 0;                 // sched_setparam, sched_setscheduler
        case 120: return 0;                           // sched_getscheduler: SCHED_OTHER
        case 121: {                                   // sched_getparam
            int32_t zero = 0;
            return guest_write(a[1], &zero, 4) ? 0 : -EFAULT_;
        }
        case 125: return (a[0] == 1 || a[0] == 2) ? 99 : 0;  // sched_get_priority_max
        case 126: return (a[0] == 1 || a[0] == 2) ? 1 : 0;   // sched_get_priority_min
        case 274: return 0;                           // sched_setattr
        case 275: return -ENOSYS_;                    // sched_getattr
        case 140: {                                   // setpriority(which, who, nice)
            if (a[0] == 0) {  // PRIO_PROCESS: a thread id on Linux
                const int nice = static_cast<int>(a[2]);
                if (!a[1] || static_cast<int>(a[1]) == t.tid)
                    os::thread_set_nice(t.host_thread, nice);
                else
                    with_thread(static_cast<int>(a[1]), [&](GuestThread& target) {
                        if (target.host_thread) os::thread_set_nice(target.host_thread, nice);
                    });
            }
            return 0;
        }
        case 141: return 20;                          // getpriority: nice 0
        case 168: {                                   // getcpu
            uint32_t cpu = os::current_processor() % static_cast<uint32_t>(guest_cpu_count()), node = 0;
            if (a[0]) guest_write(a[0], &cpu, 4);
            if (a[1]) guest_write(a[1], &node, 4);
            return 0;
        }
        case 101:    // nanosleep
        case 115: {  // clock_nanosleep
            uint64_t req = nr == 101 ? a[0] : a[2], rem = nr == 101 ? a[1] : a[3];
            bool absolute = nr == 115 && (a[1] & TIMER_ABSTIME_);
            int64_t deadline;
            if (int64_t e = timeout_deadline(req, absolute, nr == 115 && a[0] == CLOCK_REALTIME_, deadline)) return e;
            if (deadline == -1) return 0;
            int64_t r = block_until(t, [] { return false; }, deadline, "sleep");
            if (r == -EINTR_) {
                if (rem && !absolute) {
                    int64_t left = scale_time(std::max<int64_t>(0, deadline - ticks_now()), 1000000000, ticks_per_second());
                    ktimespec out{left / 1000000000, left % 1000000000};
                    guest_write(rem, &out, sizeof out);
                }
                return -EINTR_;
            }
            return 0;
        }
        default:
            handled = false;
            return 0;
    }
}

}  // namespace axrb
