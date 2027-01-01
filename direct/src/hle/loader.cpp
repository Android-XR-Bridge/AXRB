#include "loader.h"

#include "hle.h"
#include "ifunc_arg.h"
#include "library_scope.h"

#include "../code_store.h"
#include "../cpu.h"
#include "../files.h"
#include "../log.h"
#include "../memory.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>

namespace axrb::hle {
using namespace linux_abi;

namespace {

#pragma pack(push, 1)
struct Ehdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};
struct Dyn {
    int64_t tag;
    uint64_t val;
};
struct Sym {
    uint32_t name;
    uint8_t info, other;
    uint16_t shndx;
    uint64_t value, size;
};
struct Rela {
    uint64_t offset, info;
    int64_t addend;
};
#pragma pack(pop)
static_assert(sizeof(Ehdr) == 64 && sizeof(Phdr) == 56 && sizeof(Sym) == 24 && sizeof(Rela) == 24);

constexpr uint32_t PT_LOAD = 1, PT_DYNAMIC = 2, PT_TLS = 7, PT_GNU_RELRO = 0x6474e552;
constexpr uint16_t ET_DYN = 3, EM_AARCH64 = 183;
constexpr int64_t DT_NULL = 0, DT_NEEDED = 1, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7,
                  DT_RELASZ = 8, DT_STRSZ = 10, DT_INIT = 12, DT_FINI = 13, DT_SONAME = 14, DT_SYMBOLIC = 16,
                  DT_JMPREL = 23, DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27, DT_FINI_ARRAYSZ = 28,
                  DT_FLAGS = 30, DT_PREINIT_ARRAY = 32, DT_PREINIT_ARRAYSZ = 33, DT_RELRSZ = 35, DT_RELR = 36,
                  DT_GNU_HASH = 0x6ffffef5, DT_VERSYM = 0x6ffffff0, DT_FLAGS_1 = 0x6ffffffb,
                  DT_ANDROID_RELA = 0x60000011, DT_ANDROID_RELASZ = 0x60000012, DT_ANDROID_RELR = 0x6fffe000,
                  DT_ANDROID_RELRSZ = 0x6fffe001;
constexpr uint32_t R_AARCH64_NONE = 0, R_AARCH64_ABS64 = 257, R_AARCH64_ABS32 = 258, R_AARCH64_COPY = 1024,
                   R_AARCH64_GLOB_DAT = 1025, R_AARCH64_JUMP_SLOT = 1026, R_AARCH64_RELATIVE = 1027,
                   R_AARCH64_TLS_DTPMOD64 = 1028, R_AARCH64_TLS_DTPREL64 = 1029, R_AARCH64_TLS_TPREL64 = 1030,
                   R_AARCH64_TLSDESC = 1031, R_AARCH64_IRELATIVE = 1032;
constexpr uint8_t STB_LOCAL = 0, STB_WEAK = 2, STT_TLS = 6, STT_GNU_IFUNC = 10;
// The first TLS block starts after bionic's eight slots (TP+0..TP+63).
constexpr uint64_t kFirstTlsOffset = 64;

uint32_t segment_prot(uint32_t flags) {
    uint32_t prot = 0;
    if (flags & 4) prot |= PROT_READ_;
    if (flags & 2) prot |= PROT_WRITE_;
    if (flags & 1) prot |= PROT_EXEC_;
    return prot;
}

}  // namespace

struct Library {
    std::string soname;
    std::string path;          // guest path
    HostLibrary* host = nullptr;
    const Library* companion = nullptr;  // of libc.so and libm.so: guest code for some of their functions (set_companion)
    uint64_t path_string = 0;  // guest copy of path

    // ELF libraries.
    uint64_t bias = 0, map_start = 0, map_end = 0;
    uint64_t phdr = 0;
    uint16_t phnum = 0;
    const Sym* symtab = nullptr;
    const char* strtab = nullptr;
    uint64_t strsz = 0;
    const uint16_t* versym = nullptr;
    const uint32_t* sysv_hash = nullptr;
    const uint32_t* gnu_hash = nullptr;
    uint32_t symbol_count = 0;
    bool symbolic = false;
    std::vector<std::string> needed_names;
    std::vector<Library*> needed;
    uint64_t walk = 0;  // library_scope.h
    Library* group = nullptr;  // the library whose dlopen loaded this one (bionic's local_group_root_)
    uint64_t init = 0, fini = 0;
    uint64_t init_array = 0, init_array_count = 0, fini_array = 0, fini_array_count = 0;

    // TLS
    uint64_t tls_module = 0;  // 0: none
    int64_t tls_offset = 0;   // from TP
    uint64_t tls_image = 0, tls_filesz = 0, tls_memsz = 0, tls_align = 1;

    bool global = false;
    bool interposes = false;  // library_scope.h
    bool constructed = false;
    int refs = 0;

    ~Library();
    uint64_t lookup_local(const char* name, uint32_t gnu, uint32_t elf) const;
    std::string symbol_near(uint64_t address, uint64_t& at) const;
    // dladdr's index (made on first use, under the loader's lock): symbols by
    // start address, and the largest symbol's size.
    struct Span {
        uint64_t start, end;
        uint32_t symbol;
    };
    mutable std::vector<Span> near_index;
    mutable uint64_t near_max_size = 0;
    mutable bool near_indexed = false;
};

namespace {

uint32_t gnu_hash_of(const char* s) {
    uint32_t h = 5381;
    for (; *s; ++s) h = h * 33 + static_cast<uint8_t>(*s);
    return h;
}
uint32_t elf_hash_of(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) {
        h = (h << 4) + static_cast<uint8_t>(*s);
        uint32_t g = h & 0xf0000000u;
        if (g) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

struct Loader {
    // The threads and the libraries whose TLS block each of them has. Their own
    // lock, as in bionic (tls_modules.rwlock beside g_dl_mutex): `lock` is held
    // while constructors run, and a constructor may wait for a thread to start or
    // end. Taken after `lock`, never before it.
    std::mutex tls_lock;
    std::set<uint64_t> thread_pointers;
    std::set<const Library*> tls_libraries;  // relocated, so their images are ready

    std::recursive_mutex lock;
    std::vector<std::unique_ptr<Library>> libraries;  // load order
    std::vector<std::string> search_paths;
    uint64_t argc = 0, argv = 0, envp = 0, hwcap = 0, hwcap2 = 0;
    Library* last_resort = nullptr;  // set_last_resort
    uint64_t ifunc_arg = 0;  // the guest's __ifunc_arg_t (ifunc_arg.h)
    uint64_t adds = 0;
    uint64_t walks = 0;  // library_scope.h

    // TLS
    uint64_t next_tls_module = 1;
    uint64_t next_tls_offset = kFirstTlsOffset;
    uint64_t tlsdesc_static = 0;  // guest code: ldr x0, [x0, #8]; ret

    Library* by_name(const std::string& name) {
        for (auto& library : libraries)
            if (library->soname == name || library->path == name) return library.get();
        const size_t slash = name.rfind('/');
        if (slash != std::string::npos) {
            std::string base = name.substr(slash + 1);
            for (auto& library : libraries)
                if (library->soname == base && library->path.size() >= base.size() &&
                    library->path.compare(library->path.size() - base.size(), base.size(), base) == 0)
                    return library.get();
        }
        return nullptr;
    }
    Library* containing(uint64_t address) {
        for (auto& library : libraries)
            if (!library->host && address >= library->map_start && address < library->map_end) return library.get();
        return nullptr;
    }
};

Loader& loader() {
    static Loader instance;
    return instance;
}

uint64_t guest_string_copy(const std::string& s) {
    uint64_t at = guest_static(s.size() + 1, 1);
    std::memcpy(reinterpret_cast<void*>(at), s.c_str(), s.size() + 1);
    return at;
}

}  // namespace

// New threads must not copy the TLS image of a library that is gone.
Library::~Library() {
    if (!tls_module) return;
    std::lock_guard<std::mutex> held(loader().tls_lock);
    loader().tls_libraries.erase(this);
}

uint64_t Library::lookup_local(const char* name, uint32_t gnu, uint32_t elf) const {
    if (host) {
        if (const uint64_t at = companion ? companion->lookup_local(name, gnu, elf) : 0) return at;
        return host->lookup(name);
    }
    auto matches = [&](uint32_t index) -> uint64_t {
        const Sym& s = symtab[index];
        if (s.shndx == 0) return 0;  // undefined here
        if ((s.info >> 4) == STB_LOCAL) return 0;
        if (versym && (versym[index] & 0x8000)) return 0;  // hidden version
        if (std::strcmp(strtab + s.name, name) != 0) return 0;
        if ((s.info & 0xf) == STT_TLS) return s.value ? s.value : ~0ull;  // the caller handles TLS
        return bias + s.value;
    };
    if (gnu_hash) {
        const uint32_t nbuckets = gnu_hash[0], symoffset = gnu_hash[1], bloom_size = gnu_hash[2], shift = gnu_hash[3];
        const uint64_t* bloom = reinterpret_cast<const uint64_t*>(gnu_hash + 4);
        const uint32_t* buckets = reinterpret_cast<const uint32_t*>(bloom + bloom_size);
        const uint32_t* chain = buckets + nbuckets;
        const uint64_t word = bloom[(gnu / 64) % bloom_size];
        const uint64_t mask = (1ull << (gnu % 64)) | (1ull << ((gnu >> shift) % 64));
        if ((word & mask) != mask) return 0;
        uint32_t index = buckets[gnu % nbuckets];
        if (index < symoffset) return 0;
        for (;; ++index) {
            const uint32_t h = chain[index - symoffset];
            if ((h | 1) == (gnu | 1))
                if (uint64_t at = matches(index)) return at;
            if (h & 1) break;
        }
        return 0;
    }
    if (sysv_hash) {
        const uint32_t nbucket = sysv_hash[0];
        const uint32_t* bucket = sysv_hash + 2;
        const uint32_t* chain = bucket + nbucket;
        for (uint32_t index = bucket[elf % nbucket]; index; index = chain[index])
            if (uint64_t at = matches(index)) return at;
    }
    return 0;
}

std::string Library::symbol_near(uint64_t address, uint64_t& at) const {
    at = 0;
    if (host) {
        std::string name = host->name_of(address);
        if (!name.empty()) at = address;
        return name;
    }
    if (!near_indexed) {
        near_indexed = true;
        for (uint32_t i = 1; i < symbol_count; ++i) {
            const Sym& s = symtab[i];
            if (s.shndx == 0 || (s.info & 0xf) == STT_TLS) continue;
            const uint64_t start = bias + s.value;
            near_index.push_back({start, start + (s.size ? s.size : 1), i});
            near_max_size = std::max<uint64_t>(near_max_size, s.size ? s.size : 1);
        }
        std::sort(near_index.begin(), near_index.end(), [](const Span& x, const Span& y) { return x.start < y.start; });
    }
    // The containing symbol that starts last (a symbol of size 0 contains only its address).
    const Sym* best = nullptr;
    auto it = std::upper_bound(near_index.begin(), near_index.end(), address,
                               [](uint64_t a, const Span& span) { return a < span.start; });
    while (it != near_index.begin()) {
        --it;
        if (address - it->start >= near_max_size) break;
        if (address < it->end) {
            best = &symtab[it->symbol];
            break;
        }
    }
    if (!best) return {};
    at = bias + best->value;
    return strtab + best->name;
}

namespace {

// The libraries searched for an import of `library` (null: the global group
// alone) or, with `tree_only`, for dlsym on its handle.
std::vector<Library*> lookup_scope(Library* library, bool tree_only = false) {
    Loader& l = loader();
    // AXRB_DIRECT_QUICK_LIBRARIES=0 follows every path from library to library, as it was once done.
    static const bool quick = [] {
        const char* value = std::getenv("AXRB_DIRECT_QUICK_LIBRARIES");
        return !(value && value[0] == '0');
    }();
    return quick ? library_scope(l.libraries, library, tree_only, l.walks) : library_scope_by_paths(l.libraries, library, tree_only);
}

// Android's search order (library_scope.h); AXRB_DIRECT_LIBRARY_ORDER=0 is the one
// before, with libc and the runtime's other libraries always first.
bool android_order() {
    static const bool on = [] {
        const char* value = std::getenv("AXRB_DIRECT_LIBRARY_ORDER");
        return !(value && value[0] == '0');
    }();
    return on;
}

struct Found {
    Library* library = nullptr;
    uint64_t address = 0;  // for TLS symbols: the offset within the module's block
};

Found find_in(const std::vector<Library*>& scope, const char* name) {
    const uint32_t gnu = gnu_hash_of(name), elf = elf_hash_of(name);
    for (Library* candidate : scope)
        if (uint64_t at = candidate->lookup_local(name, gnu, elf)) return {candidate, at == ~0ull ? 0 : at};
    if (Library* last = loader().last_resort)
        if (uint64_t at = last->lookup_local(name, gnu, elf)) return {last, at == ~0ull ? 0 : at};
    return {};
}

bool read_file(GuestThread& t, const std::string& path, std::shared_ptr<OpenFile>& file) {
    return open_path(t, path, O_RDONLY_ | O_CLOEXEC_, 0, file) == 0 && file->mappable();
}

// Android's packed relocations (APS2): SLEB128 groups of r_offset deltas,
// r_info and r_addend.
bool unpack_android_rela(const uint8_t* data, uint64_t size, std::vector<Rela>& out) {
    if (size < 4 || std::memcmp(data, "APS2", 4) != 0) return false;
    const uint8_t* p = data + 4;
    const uint8_t* end = data + size;
    auto sleb = [&]() -> int64_t {
        int64_t value = 0;
        int shift = 0;
        uint8_t byte;
        do {
            if (p >= end) return 0;
            byte = *p++;
            value |= static_cast<int64_t>(byte & 0x7f) << shift;
            shift += 7;
        } while (byte & 0x80);
        if (shift < 64 && (byte & 0x40)) value |= -(1ll << shift);
        return value;
    };
    constexpr int64_t kGroupedByInfo = 1, kGroupedByOffsetDelta = 2, kGroupedByAddend = 4, kHasAddend = 8;
    int64_t count = sleb();
    uint64_t offset = static_cast<uint64_t>(sleb());
    uint64_t info = 0;
    int64_t addend = 0;
    while (count > 0) {
        const int64_t group_size = sleb();
        const int64_t flags = sleb();
        int64_t group_delta = 0;
        if (flags & kGroupedByOffsetDelta) group_delta = sleb();
        if (flags & kGroupedByInfo) info = static_cast<uint64_t>(sleb());
        if ((flags & kGroupedByAddend) && (flags & kHasAddend)) addend += sleb();
        if (!(flags & kHasAddend)) addend = 0;
        for (int64_t i = 0; i < group_size; ++i) {
            offset += (flags & kGroupedByOffsetDelta) ? group_delta : sleb();
            if (!(flags & kGroupedByInfo)) info = static_cast<uint64_t>(sleb());
            if ((flags & kHasAddend) && !(flags & kGroupedByAddend)) addend += sleb();
            out.push_back({offset, info, addend});
        }
        count -= group_size;
        if (group_size <= 0) return false;
    }
    return true;
}

class Linker {
public:
    Linker(GuestThread& thread) : thread_(thread) {}

    // After a load that failed: forgets all it loaded, as bionic does (find_library
    // and soinfo_unload in linker.cpp), so that the next attempt starts afresh. None
    // of it has run a constructor, no library from before refers to any of it, and
    // the lock was held all the time, so no other thread has seen it.
    void undo() {
        Loader& l = loader();
        l.libraries.resize(libraries_before_);
        l.next_tls_module = tls_module_before_;
        l.next_tls_offset = tls_offset_before_;
        for (const auto& [start, length] : reserved_) {
            invalidate_code(start, length);  // IFUNC resolvers may have run
            // Its place among the libraries (code_store.h) stays closed to other mappings.
            if (!code_store_library_gone(start) ||
                address_space().mmap(start, length, PROT_NONE_, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_NORESERVE_ | MAP_FIXED_, nullptr, 0,
                                     "[anon:libraries]") < 0)
                address_space().munmap(start, length);
        }
    }

    Library* load(const std::string& name, int flags, std::string& error, Library* requester) {
        Loader& l = loader();
        if (Library* existing = l.by_name(name)) {
            if (flags & kRtldGlobal) existing->global = true;
            return existing;
        }
        if (flags & kRtldNoLoad) return nullptr;
        const std::string base = name.substr(name.rfind('/') == std::string::npos ? 0 : name.rfind('/') + 1);
        // Sonames the core or a module registered resolve to the host's
        // implementation even when the APK carries its own copy.
        if (HostLibrary* host = find_host_library(base)) {
            auto library = std::make_unique<Library>();
            library->soname = base;
            library->path = "/system/lib64/" + base;
            library->host = host;
            library->global = (flags & kRtldGlobal) != 0;
            library->interposes = library->global && base == "libsigchain.so";
            library->constructed = true;
            Library* result = library.get();
            l.libraries.push_back(std::move(library));
            return result;
        }
        std::shared_ptr<OpenFile> file;
        std::string path;
        if (name.find('/') != std::string::npos) {
            if (read_file(thread_, name, file)) path = name;
        } else {
            for (const std::string& dir : l.search_paths)
                if (read_file(thread_, dir + "/" + name, file)) {
                    path = dir + "/" + name;
                    break;
                }
        }
        if (path.empty()) {
            error = "dlopen failed: library \"" + name + "\" not found";
            if (requester) error += " (needed by " + requester->path + ")";
            return nullptr;
        }
        auto library = std::make_unique<Library>();
        library->path = path;
        library->soname = base;
        library->global = (flags & kRtldGlobal) != 0;
        if (!map(*library, *file, error)) return nullptr;
        if (!library->soname.empty() && l.by_name(library->soname) && l.by_name(library->soname)->soname == library->soname) {
            // Loaded already under another path (by soname).
            return l.by_name(library->soname);
        }
        Library* result = library.get();
        l.libraries.push_back(std::move(library));
        ++l.adds;
        loaded_.push_back(result);
        result->group = loaded_.front();
        for (const std::string& dependency : result->needed_names) {
            Library* needed = load(dependency, 0, error, result);
            if (!needed) return nullptr;
            result->needed.push_back(needed);
        }
        return result;
    }

    // Relocates everything loaded by this Linker, dependencies first.
    bool relocate_all(std::string& error) {
        for (auto it = loaded_.rbegin(); it != loaded_.rend(); ++it)
            if (!relocate(**it, error)) return false;
        for (Library* library : loaded_)
            if (!library->host) arm_guest_hooks(library->path.substr(library->path.find_last_of('/') + 1), library->bias);
        // Imports nothing provides are bound to stubs that report their first call.
        for (auto& [library, names] : missing_) {
            std::string list;
            for (const std::string& n : names) list += (list.empty() ? "" : " ") + n;
            LOGW("loader", "%s: %zu import(s) not provided: %s", library->soname.c_str(), names.size(), list.c_str());
        }
        return true;
    }

    void construct(Library& library) {
        if (library.constructed) return;
        library.constructed = true;
        for (Library* dependency : library.needed) construct(*dependency);
        TRACE("loader", "constructors of %s", library.path.c_str());
        if (library.init) call_guest(thread_, library.init, {loader().argc, loader().argv, loader().envp});
        for (uint64_t i = 0; i < library.init_array_count; ++i) {
            uint64_t fn = reinterpret_cast<const uint64_t*>(library.init_array)[i];
            if (fn && fn != ~0ull) call_guest(thread_, fn, {loader().argc, loader().argv, loader().envp});
        }
    }

private:
    bool map(Library& library, OpenFile& file, std::string& error) {
        Ehdr eh{};
        auto fail = [&](const char* why) {
            error = "dlopen failed: \"" + library.path + "\": " + why;
            return false;
        };
        if (file.pread_host(&eh, sizeof eh, 0) != sizeof eh || std::memcmp(eh.ident, "\x7f" "ELF", 4) != 0)
            return fail("not an ELF file");
        if (eh.ident[4] != 2 || eh.machine != EM_AARCH64) return fail("not a 64-bit ARM library");
        if (eh.type != ET_DYN || eh.phentsize != sizeof(Phdr) || !eh.phnum || eh.phnum > 256)
            return fail("unsupported ELF type");
        std::vector<Phdr> ph(eh.phnum);
        const int64_t bytes = static_cast<int64_t>(ph.size() * sizeof(Phdr));
        if (file.pread_host(ph.data(), static_cast<uint64_t>(bytes), eh.phoff) != bytes) return fail("truncated");

        uint64_t lo = ~0ull, hi = 0, align = kPageSize;
        for (const Phdr& p : ph)
            if (p.type == PT_LOAD) {
                lo = std::min(lo, page_down(p.vaddr));
                hi = std::max(hi, page_up(p.vaddr + p.memsz));
                align = std::max<uint64_t>(align, p.align);
            }
        if (lo >= hi) return fail("no loadable segments");
        uint8_t last;  // of each segment: bionic refuses a file that was cut off, too
        for (const Phdr& p : ph)
            if (p.type == PT_LOAD && p.filesz && file.pread_host(&last, 1, p.offset + p.filesz - 1) != 1)
                return fail("load segment past end of file");
        align = std::min<uint64_t>(align, 64 * 1024);
        // Reserve the image (aligned like the largest segment alignment, as
        // libraries built for 16 KiB pages expect), then map segments into it.
        const uint64_t length = hi - lo + align;
        // With a store of translated code, at the same address in every run.
        int64_t at = -1;
        if (const uint64_t place = code_store_library_address(library.path, length))
            at = address_space().mmap(place, length, PROT_NONE_, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_FIXED_, nullptr, 0);
        if (at < 0) at = address_space().mmap(0, length, PROT_NONE_, MAP_PRIVATE_ | MAP_ANONYMOUS_, nullptr, 0);
        if (at < 0) return fail("out of address space");
        reserved_.push_back({static_cast<uint64_t>(at), hi - lo + align});
        uint64_t start = (static_cast<uint64_t>(at) + align - 1) & ~(align - 1);
        library.bias = start - lo;
        library.map_start = start;
        library.map_end = start + (hi - lo);
        auto self = std::static_pointer_cast<OpenFile>(file.shared_from_this());
        for (const Phdr& p : ph) {
            if (p.type != PT_LOAD || !p.memsz) continue;
            const uint32_t prot = segment_prot(p.flags);
            const uint64_t seg = library.bias + p.vaddr;
            const uint64_t map_start = page_down(seg);
            const uint64_t file_end = seg + p.filesz, mem_end = seg + p.memsz;
            if (p.filesz) {
                const uint64_t length = page_up(file_end) - map_start;
                const uint64_t offset = page_down(p.offset);
                if (p.offset - offset == seg - map_start) {
                    // Writable until relocation is done.
                    if (address_space().mmap(map_start, length, PROT_READ_ | PROT_WRITE_ | (prot & PROT_EXEC_),
                                             MAP_PRIVATE_ | MAP_FIXED_, self, offset, library.path.c_str()) < 0)
                        return fail("cannot map segment");
                } else {
                    // Misaligned file offset: copy instead of mapping.
                    if (address_space().mmap(map_start, length, PROT_READ_ | PROT_WRITE_ | (prot & PROT_EXEC_),
                                             MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_FIXED_, nullptr, 0, library.path.c_str()) < 0)
                        return fail("cannot map segment");
                    address_space().populate(seg, p.filesz);
                    if (file.pread_host(reinterpret_cast<void*>(seg), p.filesz, p.offset) != static_cast<int64_t>(p.filesz))
                        return fail("truncated segment");
                }
                if (mem_end > file_end && page_up(file_end) > file_end) {
                    const uint64_t clear_end = std::min(page_up(file_end), mem_end);
                    address_space().populate(file_end, clear_end - file_end);
                    std::memset(reinterpret_cast<void*>(file_end), 0, static_cast<size_t>(clear_end - file_end));
                }
            }
            const uint64_t anon_start = p.filesz ? page_up(file_end) : map_start;
            if (page_up(mem_end) > anon_start) {
                if (address_space().mmap(anon_start, page_up(mem_end) - anon_start, PROT_READ_ | PROT_WRITE_,
                                         MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_FIXED_, nullptr, 0) < 0)
                    return fail("cannot map bss");
                address_space().name_range(anon_start, page_up(mem_end) - anon_start, "[anon:.bss]");
            }
            segments_[&library].push_back({map_start, page_up(mem_end) - map_start, prot});
        }
        library.phnum = eh.phnum;
        for (const Phdr& p : ph)
            if (p.type == PT_LOAD && eh.phoff >= p.offset && eh.phoff + bytes <= p.offset + p.filesz)
                library.phdr = library.bias + p.vaddr + (eh.phoff - p.offset);
        if (!library.phdr) {
            library.phdr = guest_static(static_cast<size_t>(bytes), 8);
            std::memcpy(reinterpret_cast<void*>(library.phdr), ph.data(), static_cast<size_t>(bytes));
        }
        const Dyn* dynamic = nullptr;
        for (const Phdr& p : ph) {
            if (p.type == PT_DYNAMIC) dynamic = reinterpret_cast<const Dyn*>(library.bias + p.vaddr);
            if (p.type == PT_GNU_RELRO) relro_[&library] = {library.bias + p.vaddr, p.memsz};
            if (p.type == PT_TLS && p.memsz) {
                Loader& l = loader();
                library.tls_module = l.next_tls_module++;
                library.tls_align = std::max<uint64_t>(1, p.align);
                library.tls_image = library.bias + p.vaddr;
                library.tls_filesz = p.filesz;
                library.tls_memsz = p.memsz;
                uint64_t offset = (l.next_tls_offset + library.tls_align - 1) & ~(library.tls_align - 1);
                if (offset + p.memsz > kThreadTlsSize - kTlsSlotsBelow) return fail("out of static TLS space");
                library.tls_offset = static_cast<int64_t>(offset);
                l.next_tls_offset = offset + p.memsz;
            }
        }
        if (!dynamic) return fail("no dynamic section");
        address_space().populate(reinterpret_cast<uint64_t>(dynamic), sizeof(Dyn));
        for (const Dyn* d = dynamic; d->tag != DT_NULL; ++d) dynamic_[&library].push_back(*d);
        uint64_t soname = 0;
        std::vector<uint64_t> needed;
        for (const Dyn& d : dynamic_[&library]) {
            const uint64_t address = library.bias + d.val;
            switch (d.tag) {
                case DT_STRTAB: library.strtab = reinterpret_cast<const char*>(address); break;
                case DT_STRSZ: library.strsz = d.val; break;
                case DT_SYMTAB: library.symtab = reinterpret_cast<const Sym*>(address); break;
                case DT_HASH: library.sysv_hash = reinterpret_cast<const uint32_t*>(address); break;
                case DT_GNU_HASH: library.gnu_hash = reinterpret_cast<const uint32_t*>(address); break;
                case DT_VERSYM: library.versym = reinterpret_cast<const uint16_t*>(address); break;
                case DT_SONAME: soname = d.val; break;
                case DT_NEEDED: needed.push_back(d.val); break;
                case DT_SYMBOLIC: library.symbolic = true; break;
                case DT_FLAGS: if (d.val & 2) library.symbolic = true; break;  // DF_SYMBOLIC
                case DT_INIT: library.init = address; break;
                case DT_FINI: library.fini = address; break;
                case DT_INIT_ARRAY: library.init_array = address; break;
                case DT_INIT_ARRAYSZ: library.init_array_count = d.val / 8; break;
                case DT_FINI_ARRAY: library.fini_array = address; break;
                case DT_FINI_ARRAYSZ: library.fini_array_count = d.val / 8; break;
                default: break;
            }
        }
        if (!library.strtab || !library.symtab) return fail("no symbol table");
        if (soname) library.soname = library.strtab + soname;
        for (uint64_t n : needed) library.needed_names.push_back(library.strtab + n);
        // Symbol count, for dladdr.
        if (library.sysv_hash) {
            library.symbol_count = library.sysv_hash[1];
        } else if (library.gnu_hash) {
            const uint32_t nbuckets = library.gnu_hash[0], symoffset = library.gnu_hash[1], bloom_size = library.gnu_hash[2];
            const uint32_t* buckets = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint64_t*>(library.gnu_hash + 4) + bloom_size);
            const uint32_t* chain = buckets + nbuckets;
            uint32_t last = 0;
            for (uint32_t b = 0; b < nbuckets; ++b) last = std::max(last, buckets[b]);
            if (last >= symoffset) {
                while (!(chain[last - symoffset] & 1)) ++last;
                ++last;
            } else {
                last = symoffset;
            }
            library.symbol_count = last;
        }
        library.path_string = guest_string_copy(library.path);
        TRACE("loader", "mapped %s at %llx-%llx", library.path.c_str(), (unsigned long long)library.map_start,
              (unsigned long long)library.map_end);
        return true;
    }

    uint64_t resolve(Library& library, uint32_t symbol_index, bool& tls, Library*& tls_owner, bool& ok) {
        ok = true;
        tls = false;
        if (!symbol_index) {
            // TLS relocations without a symbol refer to the library's own block.
            tls_owner = &library;
            return 0;
        }
        const Sym& s = library.symtab[symbol_index];
        const char* name = library.strtab + s.name;
        if ((s.info & 0xf) == STT_TLS) tls = true;
        if ((s.info >> 4) == STB_LOCAL) {
            tls_owner = &library;
            return tls ? s.value : library.bias + s.value;
        }
        auto& scope = scope_cache_[&library];
        if (scope.empty())
            scope = android_order() ? import_scope(loader().libraries, &library, library.group, loader().walks) : lookup_scope(&library);
        Found found = find_in(scope, name);
        if (found.library) {
            tls_owner = found.library;
            return found.address;
        }
        if (s.shndx != 0) {  // defined here but not found through the scope (protected/symbolic)
            tls_owner = &library;
            return tls ? s.value : library.bias + s.value;
        }
        if ((s.info >> 4) == STB_WEAK) return 0;
        if (tls) {
            LOGW("loader", "%s: TLS symbol %s not found", library.path.c_str(), name);
            ok = false;
            return 0;
        }
        missing_[&library].insert(name);
        return missing_symbol_stub(library.soname, name);
    }

    bool apply(Library& library, const Rela& r, std::string& error) {
        const uint32_t type = static_cast<uint32_t>(r.info);
        const uint32_t symbol = static_cast<uint32_t>(r.info >> 32);
        const uint64_t where = library.bias + r.offset;
        auto* slot = reinterpret_cast<uint64_t*>(where);
        switch (type) {
            case R_AARCH64_NONE: return true;
            case R_AARCH64_RELATIVE: *slot = library.bias + r.addend; return true;
            case R_AARCH64_IRELATIVE: {
                const uint64_t resolver = library.bias + r.addend;
                irelative_.push_back({slot, resolver});
                return true;
            }
            default: break;
        }
        bool tls = false, ok = true;
        Library* owner = nullptr;
        const uint64_t value = resolve(library, symbol, tls, owner, ok);
        if (!ok) {
            error = "dlopen failed: cannot locate TLS symbol \"" + std::string(library.strtab + library.symtab[symbol].name) +
                    "\" referenced by \"" + library.path + "\"";
            return false;
        }
        switch (type) {
            case R_AARCH64_ABS64:
            case R_AARCH64_GLOB_DAT:
            case R_AARCH64_JUMP_SLOT:
                *slot = value ? value + r.addend : 0;
                if (value && symbol && (library.symtab[symbol].info & 0xf) == STT_GNU_IFUNC && owner && !owner->host) {
                    irelative_.push_back({slot, value + r.addend});
                }
                return true;
            case R_AARCH64_ABS32: *reinterpret_cast<uint32_t*>(where) = static_cast<uint32_t>(value + r.addend); return true;
            case R_AARCH64_TLS_DTPMOD64: *slot = owner ? owner->tls_module : 0; return true;
            case R_AARCH64_TLS_DTPREL64: *slot = value + r.addend; return true;
            case R_AARCH64_TLS_TPREL64:
                *slot = owner ? static_cast<uint64_t>(owner->tls_offset) + value + r.addend : 0;
                return true;
            case R_AARCH64_TLSDESC:
                slot[0] = loader().tlsdesc_static;
                slot[1] = owner ? static_cast<uint64_t>(owner->tls_offset) + value + r.addend : 0;
                return true;
            case R_AARCH64_COPY:
                error = "dlopen failed: copy relocation in shared object \"" + library.path + "\"";
                return false;
            default:
                error = "dlopen failed: unknown relocation type " + std::to_string(type) + " in \"" + library.path + "\"";
                return false;
        }
    }

    bool relocate(Library& library, std::string& error) {
        uint64_t rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0, relr = 0, relrsz = 0, arela = 0, arelasz = 0;
        for (const Dyn& d : dynamic_[&library]) {
            switch (d.tag) {
                case DT_RELA: rela = library.bias + d.val; break;
                case DT_RELASZ: relasz = d.val; break;
                case DT_JMPREL: jmprel = library.bias + d.val; break;
                case DT_PLTRELSZ: pltrelsz = d.val; break;
                case DT_RELR: case DT_ANDROID_RELR: relr = library.bias + d.val; break;
                case DT_RELRSZ: case DT_ANDROID_RELRSZ: relrsz = d.val; break;
                case DT_ANDROID_RELA: arela = library.bias + d.val; break;
                case DT_ANDROID_RELASZ: arelasz = d.val; break;
                default: break;
            }
        }
        if (relr && relrsz) {
            // Relative relocations as an address followed by bitmaps.
            const uint64_t* entry = reinterpret_cast<const uint64_t*>(relr);
            const uint64_t* end = entry + relrsz / 8;
            uint64_t* where = nullptr;
            for (; entry < end; ++entry) {
                const uint64_t e = *entry;
                if (!(e & 1)) {
                    where = reinterpret_cast<uint64_t*>(library.bias + e);
                    *where++ += library.bias;
                } else {
                    uint64_t bits = e >> 1;
                    for (uint64_t* p = where; bits; bits >>= 1, ++p)
                        if (bits & 1) *p += library.bias;
                    where += 63;
                }
            }
        }
        if (arela && arelasz) {
            std::vector<Rela> unpacked;
            if (!unpack_android_rela(reinterpret_cast<const uint8_t*>(arela), arelasz, unpacked)) {
                error = "dlopen failed: bad packed relocations in \"" + library.path + "\"";
                return false;
            }
            for (const Rela& r : unpacked)
                if (!apply(library, r, error)) return false;
        }
        for (uint64_t i = 0; i < relasz / sizeof(Rela); ++i)
            if (!apply(library, reinterpret_cast<const Rela*>(rela)[i], error)) return false;
        for (uint64_t i = 0; i < pltrelsz / sizeof(Rela); ++i)
            if (!apply(library, reinterpret_cast<const Rela*>(jmprel)[i], error)) return false;
        // IFUNC resolvers are guest code; they run once the library's own
        // relocations are in place. They get AT_HWCAP with _IFUNC_ARG_HWCAP and
        // the __ifunc_arg_t that bit promises (ifunc_arg.h).
        if (!irelative_.empty()) {
            Loader& l = loader();
            if (!l.ifunc_arg) l.ifunc_arg = guest_static(sizeof(IfuncArg), alignof(IfuncArg));
            const IfuncCall call = ifunc_call(reinterpret_cast<IfuncArg*>(l.ifunc_arg), l.hwcap, l.hwcap2);
            for (auto& [slot, resolver] : irelative_) *slot = call_guest(thread_, resolver, {call.x0, call.x1});
        }
        irelative_.clear();
        // Final protections: RELRO becomes read-only, code read+execute.
        for (const Segment& s : segments_[&library]) address_space().mprotect(s.start, s.length, s.prot);
        if (auto it = relro_.find(&library); it != relro_.end()) {
            const uint64_t start = page_down(it->second.first);
            const uint64_t end = page_down(it->second.first + it->second.second);
            if (end > start) address_space().mprotect(start, end - start, PROT_READ_);
        }
        // Static TLS: for the threads there are, and from now on for every new one.
        if (library.tls_module) {
            std::lock_guard<std::mutex> held(loader().tls_lock);
            loader().tls_libraries.insert(&library);
            for (uint64_t tp : loader().thread_pointers) init_tls_block(library, tp);
        }
        return true;
    }

public:
    static void init_tls_block(const Library& library, uint64_t tp) {
        auto* block = reinterpret_cast<uint8_t*>(tp + library.tls_offset);
        address_space().populate(reinterpret_cast<uint64_t>(block), library.tls_memsz);
        address_space().populate(library.tls_image, library.tls_filesz);
        std::memcpy(block, reinterpret_cast<const void*>(library.tls_image), static_cast<size_t>(library.tls_filesz));
        std::memset(block + library.tls_filesz, 0, static_cast<size_t>(library.tls_memsz - library.tls_filesz));
    }

private:
    struct Segment {
        uint64_t start, length;
        uint32_t prot;
    };
    GuestThread& thread_;
    const size_t libraries_before_ = loader().libraries.size();
    const uint64_t tls_module_before_ = loader().next_tls_module, tls_offset_before_ = loader().next_tls_offset;
    std::vector<std::pair<uint64_t, uint64_t>> reserved_;  // start and length of each image
    std::vector<Library*> loaded_;
    std::map<Library*, std::vector<Dyn>> dynamic_;
    std::map<Library*, std::vector<Segment>> segments_;
    std::map<Library*, std::pair<uint64_t, uint64_t>> relro_;
    std::map<Library*, std::vector<Library*>> scope_cache_;
    std::vector<std::pair<uint64_t*, uint64_t>> irelative_;
    std::map<Library*, std::set<std::string>> missing_;
};

}  // namespace

void loader_add_search_path(const std::string& guest_dir) {
    std::lock_guard<std::recursive_mutex> held(loader().lock);
    loader().search_paths.push_back(guest_dir);
}

void loader_set_startup(uint64_t argc, uint64_t argv, uint64_t envp, uint64_t hwcap, uint64_t hwcap2) {
    Loader& l = loader();
    l.argc = argc;
    l.argv = argv;
    l.envp = envp;
    l.hwcap = hwcap;
    l.hwcap2 = hwcap2;
}

Library* load_library(GuestThread& thread, const std::string& name, int flags, std::string& error) {
    Loader& l = loader();
    std::lock_guard<std::recursive_mutex> held(l.lock);
    if (!l.tlsdesc_static) {
        static const uint32_t code[] = {0xf9400400u /* ldr x0, [x0, #8] */, 0xd65f03c0u /* ret */};
        l.tlsdesc_static = guest_code(code, 2);
    }
    Linker linker(thread);
    const uint64_t before = l.adds;
    Library* library = linker.load(name, flags, error, nullptr);
    if (!library || !linker.relocate_all(error)) {
        linker.undo();
        return nullptr;
    }
    linker.construct(*library);
    ++library->refs;
    if (l.adds != before) LOGI("loader", "loaded %s", library->path.c_str());
    return library;
}

uint64_t find_symbol(Library* handle, const std::string& name, uint64_t caller_address, bool next) {
    Loader& l = loader();
    std::lock_guard<std::recursive_mutex> held(l.lock);
    std::vector<Library*> scope;
    Library* caller = handle ? nullptr : l.containing(caller_address);
    if (caller && android_order()) {
        const uint32_t gnu = gnu_hash_of(name.c_str()), elf = elf_hash_of(name.c_str());
        uint64_t at = 0;
        search_from(l.libraries, caller, caller->group, next, l.walks,
                    [&](Library* candidate) { return (at = candidate->lookup_local(name.c_str(), gnu, elf)) != 0; });
        if (at) return at == ~0ull ? 0 : at;
        // Only the last resort is left.
    } else if (next) {
        bool after = !caller;
        for (auto& library : l.libraries) {
            if (after) scope.push_back(library.get());
            if (library.get() == caller) after = true;
        }
    } else if (handle) {
        // The library, then what it needs (dlsym_handle_lookup in bionic's linker.cpp).
        scope = android_order() ? library_tree(handle, l.walks) : lookup_scope(handle, true);
    } else {
        for (auto& library : l.libraries) scope.push_back(library.get());
    }
    Found found = find_in(scope, name.c_str());
    if (!found.library) return 0;
    return found.address;
}

uint64_t global_scope_handle() {
    // An address of the runtime's own: no guest mapping and no Library is there.
    static const char marker = 0;
    return reinterpret_cast<uint64_t>(&marker);
}

uint64_t find_global_symbol(const std::string& name) {
    Loader& l = loader();
    std::lock_guard<std::recursive_mutex> held(l.lock);
    Found found = find_in(lookup_scope(nullptr), name.c_str());
    if (!found.library) return 0;
    return found.address;
}

void set_last_resort(Library* library) {
    std::lock_guard<std::recursive_mutex> held(loader().lock);
    loader().last_resort = library;
}

void set_companion(Library* library) {
    std::lock_guard<std::recursive_mutex> held(loader().lock);
    if (!android_order()) return;  // there the companion comes first as a global library
    for (const char* name : {"libc.so", "libm.so"})
        if (Library* replaced = loader().by_name(name)) replaced->companion = library;
}

int close_library(Library* handle) {
    std::lock_guard<std::recursive_mutex> held(loader().lock);
    if (handle && handle->refs > 0) --handle->refs;
    return 0;
}

bool is_library_handle(uint64_t handle) {
    Loader& l = loader();
    std::lock_guard<std::recursive_mutex> held(l.lock);
    for (auto& library : l.libraries)
        if (reinterpret_cast<uint64_t>(library.get()) == handle) return true;
    return false;
}

void for_each_export(Library* library, const std::function<void(const char*, uint64_t)>& visit) {
    if (!library || library->host) return;
    for (uint32_t i = 1; i < library->symbol_count; ++i) {
        const Sym& s = library->symtab[i];
        if (s.shndx == 0 || (s.info >> 4) == STB_LOCAL || (s.info & 0xf) == STT_TLS) continue;
        visit(library->strtab + s.name, library->bias + s.value);
    }
}

bool describe(uint64_t address, AddressInfo& out) {
    Loader& l = loader();
    std::lock_guard<std::recursive_mutex> held(l.lock);
    Library* library = l.containing(address);
    if (!library) {
        for (auto& candidate : l.libraries)
            if (candidate->host) {
                std::string name = candidate->host->name_of(address);
                if (!name.empty()) {
                    out = {candidate->path, 0, name, address};
                    return true;
                }
            }
        return false;
    }
    out.path = library->path;
    out.base = library->map_start;
    out.symbol = library->symbol_near(address, out.symbol_address);
    return true;
}

uint64_t library_path_string(Library* library) { return library ? library->path_string : 0; }

int for_each_phdr(const std::function<int(const PhdrInfo&)>& visit, uint64_t thread_pointer) {
    std::vector<PhdrInfo> infos;
    {
        Loader& l = loader();
        std::lock_guard<std::recursive_mutex> held(l.lock);
        for (auto& library : l.libraries) {
            if (library->host) continue;
            infos.push_back({library->bias, library->path_string, library->phdr, library->phnum, library->tls_module,
                             library->tls_module && thread_pointer ? thread_pointer + library->tls_offset : 0});
        }
    }
    for (const PhdrInfo& info : infos)
        if (int r = visit(info)) return r;
    return 0;
}

uint64_t phdr_adds() { return loader().adds; }

void tls_thread_created(uint64_t tp) {
    Loader& l = loader();
    std::lock_guard<std::mutex> held(l.tls_lock);
    l.thread_pointers.insert(tp);
    for (const Library* library : l.tls_libraries) Linker::init_tls_block(*library, tp);
}

void tls_thread_exited(uint64_t tp) {
    Loader& l = loader();
    std::lock_guard<std::mutex> held(l.tls_lock);
    l.thread_pointers.erase(tp);
}

std::string describe_guest_address(uint64_t address) {
    AddressInfo info;
    char text[64];
    if (!describe(address, info)) {
        std::snprintf(text, sizeof text, "%llx", static_cast<unsigned long long>(address));
        return text;
    }
    std::string base = info.path.substr(info.path.rfind('/') + 1);
    std::snprintf(text, sizeof text, "+0x%llx", static_cast<unsigned long long>(address - info.base));
    std::string result = base + text;
    if (!info.symbol.empty()) {
        std::snprintf(text, sizeof text, "+0x%llx", static_cast<unsigned long long>(address - info.symbol_address));
        result += " (" + info.symbol + text + ")";
    }
    return result;
}

}  // namespace axrb::hle
