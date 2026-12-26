// malloc and friends: mimalloc, confined to one guest-arena mapping so every
// allocation is a guest address below 2^39 (engines pack pointers into 39 bits
// as on Android). Each guest thread allocates from its own heap in that arena;
// any thread may free.

#include "libc.h"

#include "../log.h"
#include "../memory.h"

#include <mimalloc.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <mutex>

#if defined(__linux__)
#include <unistd.h>
#endif

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

constexpr uint64_t kHeapWanted = 96ull << 30;
uint64_t g_heap_size = kHeapWanted;
mi_arena_id_t g_arena{};
std::once_flag g_heap_once;

mi_heap_t* heap() {
    thread_local mi_heap_t* t_heap = nullptr;
    if (!t_heap) {
        heap_init();
        t_heap = mi_heap_new_in_arena(g_arena);
        if (!t_heap) fatal("cannot create a guest heap");
    }
    return t_heap;
}

}  // namespace

void heap_init() {
    std::call_once(g_heap_once, [] {
        // Never handed back to the system: purging would decommit pages the
        // address space considers mapped (they recommit on touch, but slowly).
        mi_option_set(mi_option_purge_delay, -1);
        mi_option_set(mi_option_arena_eager_commit, 0);
        // mimalloc's arena blocks (and segments) are 32 MiB aligned.
        constexpr uint64_t kAlign = 64ull << 20;
        // Apple Silicon leaves about 60 GiB below 2^39; keep room for the rest
        // of the guest and fit the heap into the arena that was reserved.
        constexpr uint64_t kKeep = 16ull << 30;
        const uint64_t arena = address_space().arena_end() - address_space().arena_base();
        g_heap_size = kHeapWanted;
        if (arena && g_heap_size + kAlign + kKeep > arena) {
            g_heap_size = arena > kAlign + kKeep ? arena - kAlign - kKeep : arena / 2;
            g_heap_size &= ~(kAlign - 1);
        }
        int64_t at = address_space().mmap(0, g_heap_size + kAlign, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_NORESERVE_,
                                          nullptr, 0, "[anon:libc_malloc]");
        if (at < 0) fatal("cannot reserve the guest heap");
        const uint64_t start = (static_cast<uint64_t>(at) + kAlign - 1) & ~(kAlign - 1);
        // Committed from mimalloc's point of view: the address space commits
        // pages on first touch.
        if (!mi_manage_os_memory_ex(reinterpret_cast<void*>(start), g_heap_size, true, false, true, -1, true, &g_arena))
            fatal("mimalloc refused the guest heap");
    });
}

void* gmalloc(size_t size) { return mi_heap_malloc(heap(), size); }
void* gcalloc(size_t count, size_t size) { return mi_heap_calloc(heap(), count, size); }
void* grealloc(void* p, size_t size) { return mi_heap_realloc(heap(), p, size); }
void gfree(void* p) { mi_free(p); }
void* gmemalign(size_t align, size_t size) {
    if (align < sizeof(void*)) align = sizeof(void*);
    // mimalloc wants a power of two, and adds the alignment to the size.
    // The alignment is checked first: above PTRDIFF_MAX the subtraction wraps.
    if ((align & (align - 1)) || align > PTRDIFF_MAX || size > PTRDIFF_MAX - align) return nullptr;
    return mi_heap_malloc_aligned(heap(), size, align);
}
size_t gusable(void* p) { return p ? mi_usable_size(p) : 0; }
char* gstrdup(const char* s) {
    const size_t n = std::strlen(s) + 1;
    char* copy = static_cast<char*>(gmalloc(n));
    if (copy) std::memcpy(copy, s, n);
    return copy;
}

namespace {

void* malloc_(size_t n) {
    void* p = gmalloc(n);
    if (!p) set_errno(ENOMEM_);
    return p;
}
void* calloc_(size_t count, size_t n) {
    void* p = gcalloc(count, n);
    if (!p) set_errno(ENOMEM_);
    return p;
}
void* realloc_(void* p, size_t n) {
    void* r = grealloc(p, n);
    if (!r && n) set_errno(ENOMEM_);
    return r;
}
void free_(void* p) { gfree(p); }
constexpr size_t kPageSize = 4096;
constexpr bool power_of_two(size_t n) { return n && !(n & (n - 1)); }
// An aligned allocation; null with errno ENOMEM when it cannot be made.
void* aligned_(size_t align, size_t n) {
    void* p = gmemalign(align, n);
    if (!p) set_errno(ENOMEM_);
    return p;
}
void* memalign_(size_t align, size_t n) {
    // As bionic: an alignment that is no power of two is rounded up to one.
    if (align && !power_of_two(align)) {
        size_t rounded = 1;
        while (rounded < align) {
            if (rounded > SIZE_MAX / 2) {
                set_errno(EINVAL_);
                return nullptr;
            }
            rounded <<= 1;
        }
        align = rounded;
    }
    return aligned_(align, n);
}
void* aligned_alloc_(size_t align, size_t n) {
    if (!power_of_two(align)) {
        set_errno(EINVAL_);
        return nullptr;
    }
    return aligned_(align, n);
}
void* valloc_(size_t n) { return aligned_(kPageSize, n); }
void* pvalloc_(size_t n) {
    // Rounding up to whole pages must not wrap to a small size.
    if (n > SIZE_MAX - (kPageSize - 1)) {
        set_errno(ENOMEM_);
        return nullptr;
    }
    return aligned_(kPageSize, (n + kPageSize - 1) & ~(kPageSize - 1));
}
int posix_memalign_(void** out, size_t align, size_t n) {
    // Reports through its result; errno is left alone.
    if (!power_of_two(align) || align % sizeof(void*)) return EINVAL_;
    void* p = gmemalign(align, n);
    if (!p) return ENOMEM_;
    *out = p;
    return 0;
}
size_t malloc_usable_size_(void* p) { return gusable(p); }
void* reallocarray_(void* p, size_t count, size_t n) {
    size_t total;
    if (n && count > SIZE_MAX / n) {
        set_errno(ENOMEM_);
        return nullptr;
    }
    total = count * n;
    return realloc_(p, total);
}
void* reallocf_(void* p, size_t n) {
    void* r = grealloc(p, n);
    if (!r) {
        gfree(p);
        set_errno(ENOMEM_);
    }
    return r;
}

// struct mallinfo: ten size_t fields on 64-bit bionic. Android's allocator gives
// the memory it holds in hblkhd and usmblks (Debug.getNativeHeapSize), what of
// it is allocated in uordblks. The heap keeps no such count: they are the
// process's memory, committed or resident, whichever is less (a translator
// commits tables most of which are never touched).
struct GuestMallinfo {
    uint64_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost;
};
GuestMallinfo mallinfo_() {
    GuestMallinfo info{};
    size_t elapsed, user, sys, current_rss, peak_rss, current_commit, peak_commit, faults;
    mi_process_info(&elapsed, &user, &sys, &current_rss, &peak_rss, &current_commit, &peak_commit, &faults);
    size_t used = std::min(current_commit, current_rss);
#if defined(__APPLE__)  // elsewhere than on Windows `current_commit` is what mimalloc got from the system itself
    used = current_rss;
#elif defined(__linux__)  // and both numbers are that one
    if (FILE* file = std::fopen("/proc/self/statm", "re")) {
        size_t pages = 0;
        if (std::fscanf(file, "%*u %zu", &pages) == 1) used = pages * static_cast<size_t>(::sysconf(_SC_PAGESIZE));
        std::fclose(file);
    }
#endif
    info.arena = info.hblkhd = info.usmblks = info.uordblks = used;
    return info;
}
static_assert(sizeof(GuestMallinfo) == 80);

int mallopt_(int, int) { return 1; }
int malloc_trim_(size_t) { return 0; }

// sbrk/brk: Android's allocator never uses them; a few programs ask.
void* sbrk_(int64_t increment) {
    const int64_t current = sys_raw(214, 0);
    if (!increment) return reinterpret_cast<void*>(current);
    const int64_t next = sys_raw(214, static_cast<u64>(current + increment));
    if (next != current + increment) {
        set_errno(ENOMEM_);
        return reinterpret_cast<void*>(-1);
    }
    return reinterpret_cast<void*>(current);
}

void* mmap_(u64 addr, u64 length, int prot, int flags, int fd, int64_t offset) {
    const int64_t r = sys(222, addr, length, static_cast<u64>(prot), static_cast<u64>(flags), static_cast<u64>(fd),
                          static_cast<u64>(offset));
    return reinterpret_cast<void*>(r);
}
void* mremap_(u64 old_addr, u64 old_size, u64 new_size, int flags, VarArgs& rest) {
    const u64 new_addr = (flags & MREMAP_FIXED_) ? rest.next_int() : 0;
    return reinterpret_cast<void*>(sys(216, old_addr, old_size, new_size, static_cast<u64>(flags), new_addr));
}
int mincore_(u64 addr, u64 length, u64 present) {
    if (addr % kPageSize) {
        set_errno(EINVAL_);
        return -1;
    }
    return static_cast<int>(sys(232, addr, length, present));
}

}  // namespace

void register_libc_memory(HostLibrary& lib) {
    heap_init();
    lib.fn<&malloc_>("malloc");
    lib.fn<&calloc_>("calloc");
    lib.fn<&realloc_>("realloc");
    lib.fn<&free_>("free");
    lib.fn<&memalign_>("memalign");
    lib.fn<&aligned_alloc_>("aligned_alloc");
    lib.fn<&valloc_>("valloc");
    lib.fn<&pvalloc_>("pvalloc");
    lib.fn<&posix_memalign_>("posix_memalign");
    lib.fn<&malloc_usable_size_>("malloc_usable_size");
    lib.fn<&reallocarray_>("reallocarray");
    lib.fn<&reallocf_>("reallocf");
    lib.fn<&mallinfo_>("mallinfo");
    lib.fn<&mallinfo_>("mallinfo2");
    lib.fn<&mallopt_>("mallopt");
    lib.fn<&malloc_trim_>("malloc_trim");
    lib.fn<&sbrk_>("sbrk");
    lib.fn<&mmap_>("mmap");
    lib.fn<&mmap_>("mmap64");
    lib.fn<&mremap_>("mremap");
    syscall_export<215, int, u64, u64>(lib, "munmap");
    syscall_export<226, int, u64, u64, int>(lib, "mprotect");
    syscall_export<227, int, u64, u64, int>(lib, "msync");
    syscall_export<228, int, u64, u64>(lib, "mlock");
    syscall_export<229, int, u64, u64>(lib, "munlock");
    syscall_export<230, int, int>(lib, "mlockall");
    syscall_export<231, int>(lib, "munlockall");
    lib.fn<&mincore_>("mincore");
    syscall_export<233, int, u64, u64, int>(lib, "madvise");
    syscall_export<233, int, u64, u64, int>(lib, "posix_madvise");
    syscall_export<214, int, u64>(lib, "brk");
}

}  // namespace axrb::hle::libc
