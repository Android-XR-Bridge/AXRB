#include "code_store.h"

#include "cpu.h"
#include "log.h"

#if defined(_WIN32) && defined(_M_X64)

#include "code_store_file.h"
#include "files.h"
#include "jit_warm.h"
#include "memory.h"
#include "platform/faults.h"
#include "platform/host_fs.h"
#include "platform/os.h"
#include "vfs.h"

#include <windows.h>
#include <memoryapi.h>

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <span>
#include <thread>

namespace axrb {
namespace {

using namespace code_store;

constexpr uint64_t kSizeLimit = 768ull << 20;         // of one app's file
constexpr uint64_t kDiskReserve = 1ull << 30;         // left free on the drive
constexpr size_t kQueueLimit = 64u << 20;             // translated and not written yet
constexpr size_t kChunkBytes = 512u << 10;
constexpr uint64_t kPrefetch = 8ull << 20;
// Blocks contain guest addresses, so libraries have to lie where they lay when
// the blocks were made. Windows puts something of its own at random places
// below 2^39 in four of ten processes; the arena is the larger part of what it
// leaves, which has the middle in it.
constexpr uint64_t kLibraries = 253ull << 30, kLibrariesSize = 4ull << 30;

std::atomic<bool> g_check{false};
std::atomic<uint64_t> g_code_generation{1};
std::atomic<uint64_t> g_loaded{0}, g_load_ns{0}, g_written{0}, g_refused{0};

uint64_t mix(uint64_t v) {
    v = (v ^ v >> 31) * 0x9E3779B97F4A7C15ull;
    return v ^ v >> 29;
}

// --- where the records are ------------------------------------------------------

// Location -> record, in the mapped file. Read without a lock; one thread adds.
class Index {
public:
    // For about `blocks` without growing. Once, before it is used.
    void reserve(size_t blocks) {
        size_t slots = 1u << 16;
        while (slots * 2 < blocks * 3) slots *= 2;
        if (tables_.empty() || slots > tables_.back()->mask + 1) grow(slots);
    }

    const Record* find(uint64_t location) const {
        const Table* table = table_.load(std::memory_order_acquire);
        const uint64_t hash = mix(location);
        for (size_t i = hash >> 16 & table->mask;; i = (i + 1) & table->mask) {
            const uint64_t entry = table->slots[i].load(std::memory_order_acquire);
            if (!entry) return nullptr;
            // The location itself is in the file, and compared when the record is copied.
            if (entry >> 48 == (hash & 0xffff)) {
                const auto* record = reinterpret_cast<const Record*>(entry & 0xffff'ffff'ffffull);
                if (is_at(record, location)) return record;
            }
        }
    }
    // A later record for a location takes the place of the earlier one.
    void add(uint64_t location, const Record* record) {
        Table* table = table_.load(std::memory_order_relaxed);
        if ((count_ + 1) * 3 > (table->mask + 1) * 2) {
            grow((table->mask + 1) * 2);
            table = table_.load(std::memory_order_relaxed);
        }
        count_ += insert(*table, location, record);
    }
    size_t count() const { return count_; }

private:
    struct Table {
        explicit Table(size_t slots) : mask(slots - 1), slots(new std::atomic<uint64_t>[slots]()) {}
        size_t mask;
        std::unique_ptr<std::atomic<uint64_t>[]> slots;
    };
    static bool is_at(const Record* record, uint64_t location) {
        uint64_t found = ~location;
        read(&found, &record->location, sizeof found);
        return found == location;
    }
    static bool insert(Table& table, uint64_t location, const Record* record) {
        const uint64_t hash = mix(location);
        const uint64_t entry = reinterpret_cast<uint64_t>(record) | hash << 48;
        for (size_t i = hash >> 16 & table.mask;; i = (i + 1) & table.mask) {
            const uint64_t old = table.slots[i].load(std::memory_order_relaxed);
            const bool same = old && old >> 48 == entry >> 48 && is_at(reinterpret_cast<const Record*>(old & 0xffff'ffff'ffffull), location);
            if (old && !same) continue;
            table.slots[i].store(entry, std::memory_order_release);
            return !old;
        }
    }
    void grow(size_t slots) {
        auto next = std::make_unique<Table>(slots);
        if (!tables_.empty())
            for (size_t i = 0; i <= tables_.back()->mask; ++i)
                if (const uint64_t entry = tables_.back()->slots[i].load(std::memory_order_relaxed)) {
                    const auto* record = reinterpret_cast<const Record*>(entry & 0xffff'ffff'ffffull);
                    uint64_t location;
                    if (read(&location, &record->location, sizeof location)) insert(*next, location, record);
                }
        table_.store(next.get(), std::memory_order_release);
        tables_.push_back(std::move(next));  // threads may still be looking at the old ones
    }

public:
    // The file can be on a disk that is gone.
    static bool read(void* to, const void* from, size_t bytes) {
        __try {
            std::memcpy(to, from, bytes);
            return true;
        } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                        ? EXCEPTION_EXECUTE_HANDLER
                        : EXCEPTION_CONTINUE_SEARCH) {
            return false;
        }
    }

private:
    std::atomic<Table*> table_{nullptr};
    std::vector<std::unique_ptr<Table>> tables_;
    size_t count_ = 0;
};

// Locations handed to the writer in this run, as 32 bits of their hash: a
// location whose bits are another's is not stored in this run.
class Seen {
public:
    // Whether it is new; it is not afterwards.
    bool add(uint64_t location) {
        const uint64_t hash = mix(location);
        const uint32_t tag = static_cast<uint32_t>(hash) | 1;
        for (size_t i = hash >> 40, tries = 0; tries < 32; ++i, ++tries) {
            auto& slot = slots_[i % kSlots];
            uint32_t found = slot.load(std::memory_order_relaxed);
            if (!found && slot.compare_exchange_strong(found, tag, std::memory_order_relaxed)) return true;
            if (found == tag) return false;
        }
        return false;
    }

private:
    static constexpr size_t kSlots = 1u << 21;
    std::unique_ptr<std::atomic<uint32_t>[]> slots_{new std::atomic<uint32_t>[kSlots]()};
};

// --- this program ---------------------------------------------------------------

struct Program {
    const uint8_t* base = nullptr;
    size_t size = 0;
    uint64_t id[2]{};
};

const IMAGE_NT_HEADERS64* headers(const uint8_t* program) {
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(program + reinterpret_cast<const IMAGE_DOS_HEADER*>(program)->e_lfanew);
}

// Which build this is: the linker's time stamp and all of the program's code
// (blocks call into it by offset, and were made by it). The code has no
// relocations in it: it is the same wherever Windows puts the program.
void identify(Program& program) {
    const IMAGE_NT_HEADERS64* nt = headers(program.base);
    program.id[0] = checksum(&nt->FileHeader, sizeof nt->FileHeader, program.size);
    program.id[1] = 0;
    const auto* section = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        if (section->Characteristics & IMAGE_SCN_MEM_EXECUTE)
            program.id[1] = checksum(program.base + section->VirtualAddress, section->Misc.VirtualSize, program.id[1]);
}

// --- the store ------------------------------------------------------------------

struct Added {
    uint64_t location;
    uint64_t code_buffer;
    uint64_t code_buffer_size;
    uint32_t bytes;
};

struct Store {
    std::wstring directory, path;
    Program program;
    std::atomic<uint64_t> options{0};  // of the first translator
    std::atomic<bool> ready{false};    // the index may be used
    std::atomic<bool> writing{true};   // blocks are wanted
    Index index;
    Seen seen;

    std::mutex lock;  // of the rest
    std::condition_variable wake;
    std::vector<uint8_t> queue;  // Added, block, Added, block...

    // The store's thread alone.
    HANDLE file = INVALID_HANDLE_VALUE;
    FileHeader header{};
    uint64_t end = 0;  // of the last good chunk
};
Store* g_store = nullptr;

struct View {
    const uint8_t* at = nullptr;  // of the byte asked for
};

// Never unmapped once blocks in it are in the index.
View map_file(HANDLE file, uint64_t offset, uint64_t bytes, void** whole = nullptr) {
    const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, static_cast<DWORD>((offset + bytes) >> 32),
                                              static_cast<DWORD>(offset + bytes), nullptr);
    if (!mapping) return {};
    const uint64_t from = offset & ~0xffffull;
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, static_cast<DWORD>(from >> 32), static_cast<DWORD>(from),
                               static_cast<size_t>(offset + bytes - from));
    CloseHandle(mapping);
    if (whole) *whole = view;
    return {view ? static_cast<const uint8_t*>(view) + (offset - from) : nullptr};
}

// Adds a chunk's records to the index. Reads all of its pages.
void index_chunk(Store& s, const uint8_t* chunk, const ChunkHeader& header) {
    each_record(chunk, header, Index::read, [&](uint64_t location, const Record* record) { s.index.add(location, record); });
}

HANDLE open_file(const std::wstring& path, bool write, DWORD share, DWORD how) {
    return CreateFileW(path.c_str(), GENERIC_READ | (write ? GENERIC_WRITE : 0), share, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// On this file's own handle: the os:: functions of these names take what os::file_open gives.
bool write_at(HANDLE file, const void* data, uint64_t bytes, uint64_t offset) {
    while (bytes) {
        OVERLAPPED at{};
        at.Offset = static_cast<DWORD>(offset);
        at.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD written = 0;
        if (!WriteFile(file, data, static_cast<DWORD>(std::min<uint64_t>(bytes, 64u << 20)), &written, &at) || !written) return false;
        data = static_cast<const uint8_t*>(data) + written;
        bytes -= written;
        offset += written;
    }
    return true;
}
uint64_t size_of(HANDLE file) {
    LARGE_INTEGER size{};
    return GetFileSizeEx(file, &size) ? static_cast<uint64_t>(size.QuadPart) : 0;
}
void cut_off(HANDLE file, uint64_t bytes) {
    FILE_END_OF_FILE_INFO info{};
    info.EndOfFile.QuadPart = static_cast<LONGLONG>(bytes);
    SetFileInformationByHandle(file, FileEndOfFileInfo, &info, sizeof info);
}

// Makes an empty file, if no other process has it open.
bool start_file(Store& s) {
    if (s.file != INVALID_HANDLE_VALUE) CloseHandle(s.file);
    s.file = open_file(s.path, true, 0, CREATE_ALWAYS);
    if (s.file == INVALID_HANDLE_VALUE) return false;
    std::memset(&s.header, 0, sizeof s.header);
    std::memcpy(s.header.magic, "AXRBCODE", 8);
    s.header.layout = kLayout;
    std::memcpy(s.header.program, s.program.id, sizeof s.header.program);
    s.header.options = s.options.load();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    s.header.id = mix(static_cast<uint64_t>(now.QuadPart) ^ static_cast<uint64_t>(GetCurrentProcessId()) << 40 ^ static_cast<uint64_t>(os::realtime_ns()));
    s.header.seal();
    s.end = sizeof s.header;
    return write_at(s.file, &s.header, sizeof s.header, 0);
}

void load(Store& s) {
    const int64_t started = os::ticks_now();
    identify(s.program);
    s.file = open_file(s.path, true, FILE_SHARE_READ, OPEN_EXISTING);
    if (s.file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION) {
        // Another instance of the app adds to it.
        s.writing.store(false);
        s.file = open_file(s.path, false, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
    }
    uint64_t size = 0;
    const uint8_t* bytes = nullptr;
    void* whole = nullptr;
    if (s.file != INVALID_HANDLE_VALUE) {
        size = size_of(s.file);
        if (size >= sizeof(FileHeader) && size < (1ull << 40) && (bytes = map_file(s.file, 0, size, &whole).at)) {
            if (read_header(bytes, size, s.program.id, Index::read, s.header)) s.end = sizeof s.header;
        }
    }
    // Until the translator's options are known the index is built, but not used.
    // They are when the first guest thread is made, after all mounts.
    const bool ours = s.end != 0;
    bool reachable = false, known = false;
    const auto options_known = [&] {
        const uint64_t options = s.options.load(std::memory_order_acquire);
        if (!options || known) return known;
        known = true;
        reachable = vfs().reaches(s.directory);
        if (ours && options == s.header.options && !reachable) s.ready.store(true, std::memory_order_release);
        return true;
    };
    if (ours) {
        s.index.reserve(size / 256);  // fewer: a block takes about 380 bytes
        uint64_t prefetched = 0;
        for (ChunkHeader chunk; s.end < size; s.end += chunk.bytes) {
            for (; prefetched < size && prefetched < s.end + kPrefetch; prefetched += kPrefetch) {
                WIN32_MEMORY_RANGE_ENTRY range{const_cast<uint8_t*>(bytes) + prefetched, static_cast<SIZE_T>(std::min(kPrefetch, size - prefetched))};
                PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0);
            }
            if (!read_chunk(bytes, size, s.header.id, s.end, Index::read, chunk)) break;
            index_chunk(s, bytes + s.end, chunk);
            options_known();
        }
    }
    const double ms = static_cast<double>(os::ticks_now() - started) * 1000 / static_cast<double>(os::ticks_per_second());
    while (!options_known()) {
        std::unique_lock<std::mutex> held(s.lock);
        s.wake.wait_for(held, std::chrono::milliseconds(50));
    }
    if (s.ready.load()) {
        LOGI("cpu", "code cache: %zu blocks, %.1f MiB, read in %.0f ms%s", s.index.count(), static_cast<double>(s.end) / 1048576, ms,
             s.writing.load() ? "" : " (another instance adds to it)");
        return;
    }
    // None, or not for this build and these options.
    if (whole) UnmapViewOfFile(whole);
    if (reachable) {
        s.writing.store(false);
        LOGW("cpu", "code cache: off, its folder is in one the app can use");
        return;
    }
    const bool made = s.writing.load() && start_file(s);
    if (made) {
        LOGI("cpu", "code cache: new");
        s.ready.store(true, std::memory_order_release);
    } else {
        s.writing.store(false);
        LOGW("cpu", "code cache: not used, its file is in use or cannot be made");
    }
}

// The libraries' files, to compare code with.
class LibraryCode {
public:
    // Whether these words are what the file mapped there has, in code that is settled.
    bool is(uint64_t first, const uint32_t* words, size_t count) {
        const uint64_t bytes = count * 4;
        const uint64_t generation = g_code_generation.load(std::memory_order_acquire);
        if (generation != generation_ || first < mapping_.start || first + bytes > mapping_.end) {
            generation_ = generation;
            mapping_ = {};
            if (!address_space().find(first, mapping_) || !warm_mapping_eligible(mapping_.prot, mapping_.file != nullptr, mapping_.name, true) ||
                first + bytes > mapping_.end) {
                mapping_ = {};
                return false;
            }
            for (Page& page : pages_) page.file = nullptr;
        }
        uint64_t offset = mapping_.offset + (first - mapping_.start);
        const auto* at = reinterpret_cast<const uint8_t*>(words);
        for (uint64_t left = bytes; left;) {
            const uint64_t home = offset & ~(kPage - 1), in_page = offset - home, n = std::min(left, kPage - in_page);
            Page& page = pages_[(offset / kPage) % pages_.size()];
            if (page.file != mapping_.file.get() || page.offset != home) {
                if (page.bytes.empty()) page.bytes.resize(kPage);
                page.file = nullptr;
                if (mapping_.file->pread_host(page.bytes.data(), kPage, home) < static_cast<int64_t>(in_page + n)) return false;
                page.file = mapping_.file.get();
                page.offset = home;
            }
            if (std::memcmp(page.bytes.data() + in_page, at, n) != 0) return false;
            at += n;
            offset += n;
            left -= n;
        }
        return true;
    }

private:
    static constexpr uint64_t kPage = 16 << 10;
    struct Page {
        const void* file = nullptr;
        uint64_t offset = 0;
        std::vector<uint8_t> bytes;
    };
    Vma mapping_;
    uint64_t generation_ = 0;
    std::array<Page, 256> pages_;
};

// Whether an immediate in translated code is an address of the host's side.
bool is_host_address(const Program& program, const Added& added, uint64_t value, bool is_64_bit) {
    if (value - reinterpret_cast<uint64_t>(program.base) < program.size || value - added.code_buffer < added.code_buffer_size) return true;
    if (!is_64_bit || value < 0x10000 || value >= 0x7fff'ffff'0000ull || address_space().overlaps_guest(value, 1)) return false;
    MEMORY_BASIC_INFORMATION info;
    return VirtualQuery(reinterpret_cast<const void*>(value), &info, sizeof info) && info.State != MEM_FREE;
}

bool disk_has_room(const std::wstring& directory) {
    ULARGE_INTEGER available;
    return GetDiskFreeSpaceExW(directory.c_str(), &available, nullptr, nullptr) && available.QuadPart > kDiskReserve;
}

void stop_writing(Store& s, const char* why) {
    s.writing.store(false);
    LOGW("cpu", "code cache: nothing more is stored: %s", why);
}

void write_chunk(Store& s, std::vector<uint8_t>& chunk, uint32_t blocks) {
    ChunkHeader header{kChunkMagic, blocks, chunk.size(), s.end, 0};
    header.seal(s.header.id);
    std::memcpy(chunk.data(), &header, sizeof header);
    if (s.end + chunk.size() > kSizeLimit) return stop_writing(s, "the file has its full size");
    if (!disk_has_room(s.directory)) return stop_writing(s, "the disk is nearly full");
    if (!write_at(s.file, chunk.data(), chunk.size(), s.end)) {
        cut_off(s.file, s.end);
        return stop_writing(s, "the file cannot be written");
    }
    // From here on the file's own bytes: other threads can use the blocks.
    if (const uint8_t* at = map_file(s.file, s.end, chunk.size()).at) index_chunk(s, at, header);
    s.end += chunk.size();
    g_written.fetch_add(blocks);
}

void write_blocks(Store& s) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    LibraryCode library;
    std::vector<uint8_t> chunk(sizeof(ChunkHeader)), queue;
    uint32_t blocks = 0;
    int64_t oldest = 0;
    bool reported = false;
    const int64_t started = os::ticks_now();
    while (s.writing.load(std::memory_order_relaxed)) {
        {
            std::unique_lock<std::mutex> held(s.lock);
            if (s.queue.empty()) s.wake.wait_for(held, std::chrono::milliseconds(blocks ? 200 : 1000));
            queue.swap(s.queue);
        }
        for (size_t at = 0; at < queue.size();) {
            Added added;
            std::memcpy(&added, queue.data() + at, sizeof added);
            const std::span<const uint8_t> block{queue.data() + at + sizeof added, added.bytes};
            at += sizeof added + added.bytes;
            const char* flaw = Dynarmic::A64::Jit::FlawInStoredBlock(
                block, s.program.size, [&](uint64_t value, bool is_64_bit) { return is_host_address(s.program, added, value, is_64_bit); },
                [&](uint64_t first, const uint32_t* words, size_t count) { return library.is(first, words, count); });
            if (flaw) {
                g_refused.fetch_add(1, std::memory_order_relaxed);
                TRACE("code", "block %llx not stored: %s", (unsigned long long)added.location, flaw);
                continue;
            }
            if (!blocks++) oldest = os::ticks_now();
            append_record(chunk, added.location, block.data(), added.bytes);
            if (chunk.size() >= kChunkBytes) {
                write_chunk(s, chunk, blocks);
                chunk.resize(sizeof(ChunkHeader));
                blocks = 0;
                if (!s.writing.load()) break;
            }
        }
        if (blocks && os::ticks_now() - oldest > os::ticks_per_second()) {
            write_chunk(s, chunk, blocks);
            chunk.resize(sizeof(ChunkHeader));
            blocks = 0;
        }
        if (!reported && os::ticks_now() - started > 30 * os::ticks_per_second()) {
            reported = true;
            code_store_report();
        }
        if (queue.capacity() > (4u << 20)) std::vector<uint8_t>().swap(queue);
        queue.clear();
    }
    std::lock_guard<std::mutex> held(s.lock);
    std::vector<uint8_t>().swap(s.queue);
}

void run(Store& s) {
    os::set_this_thread_name("AXRB code cache");
    load(s);
    write_blocks(s);
}

// --- one thread's side ------------------------------------------------------------

class ThreadStore final : public Dynarmic::A64::BlockStore {
public:
    explicit ThreadStore(Store& s) : s_(s) {
        program = s.program.base;
        program_size = s.program.size;
    }

    std::span<const uint8_t> Find(uint64_t location) override {
        if (!s_.ready.load(std::memory_order_acquire)) return {};
        const Record* at = s_.index.find(location);
        if (!at) return {};
        // Checked and used from here, not from the file.
        const uint32_t bytes = take_block(at, location, kMaxBlockBytes, Index::read, block_);
        return {reinterpret_cast<const uint8_t*>(block_.data()), bytes};
    }

    bool CodeIs(uint64_t first, const uint32_t* words, size_t count) override {
        if (!settled(first, count * 4)) return false;
        bool same = false;
        return faults::guarded([&] { same = std::memcmp(reinterpret_cast<const void*>(first), words, count * 4) == 0; }) && same;
    }

    bool Wants(uint64_t location) override { return s_.writing.load(std::memory_order_relaxed) && s_.seen.add(location); }

    bool MayStore(uint64_t first, size_t count) override { return settled(first, count * 4); }

    void Add(uint64_t location, std::span<const uint8_t> block, const void* code_buffer, size_t code_buffer_size) override {
        const Added added{location, reinterpret_cast<uint64_t>(code_buffer), code_buffer_size, static_cast<uint32_t>(block.size())};
        std::lock_guard<std::mutex> held(s_.lock);
        const size_t at = s_.queue.size();
        if (at > kQueueLimit) return;
        s_.queue.resize(at + sizeof added + block.size());
        std::memcpy(s_.queue.data() + at, &added, sizeof added);
        std::memcpy(s_.queue.data() + at + sizeof added, block.data(), block.size());
        if (at < kChunkBytes && at + block.size() >= kChunkBytes) s_.wake.notify_one();
    }

    void Refused(const char* reason) override {
        g_refused.fetch_add(1, std::memory_order_relaxed);
        TRACE("code", "not storable: %s", reason);
    }

    void Differs(uint64_t location, const char* what) override {
        fatal("code cache: block %llx (pc %s) is not what is translated now: %s", (unsigned long long)location,
              describe_address(location & 0x00ff'ffff'ffff'ffffull).c_str(), what);
    }

private:
    // In a mapping as jit_warm.h's settled_code_only has it. The last few are
    // remembered until executable mappings change.
    bool settled(uint64_t first, uint64_t bytes) {
        const uint64_t generation = g_code_generation.load(std::memory_order_acquire);
        if (generation != generation_) {
            generation_ = generation;
            ranges_ = {};
        }
        for (const Range& range : ranges_)
            if (first >= range.start && first < range.end) return bytes <= range.end - first;
        Vma vma;
        if (!address_space().find(first, vma) || !warm_mapping_eligible(vma.prot, vma.file != nullptr, vma.name, true)) return false;
        ranges_[next_++ % ranges_.size()] = {vma.start, vma.end};
        return bytes <= vma.end - first;
    }

    Store& s_;
    struct Range {
        uint64_t start = 0, end = 0;
    };
    std::array<Range, 8> ranges_{};
    size_t next_ = 0;
    uint64_t generation_ = 0;
    std::vector<uint64_t> block_;
};

}  // namespace

void code_store_start(const std::wstring& parent, const std::string& app, const std::string& version) {
    const char* setting = std::getenv("AXRB_DIRECT_CODE_CACHE");
    if (setting && setting[0] == '0') return;
    const char* translator = std::getenv("AXRB_DIRECT_TRANSLATOR");
    if (translator && *translator && std::strcmp(translator, "dynarmic")) return;  // CpuEngine's other one has no stored blocks
    g_check.store(setting && !std::strcmp(setting, "check"));
    if (!address_space().keep_for_libraries(kLibraries, kLibrariesSize)) {
        LOGW("cpu", "code cache: off in this run, the libraries' addresses are in use");
        return;
    }
    const std::wstring extension = L".axrbcode", directory = parent + L"\\" + widen(folder_name(app)), name = widen(version) + extension;
    os::make_directories(directory);
    os::list_directory(directory, [&](const std::wstring& file, bool is_directory) {
        if (!is_directory && file != name && file.ends_with(extension)) os::remove_file(directory + L"\\" + file);
    });
    auto* s = new Store;  // for the life of the process
    s->directory = directory;
    s->path = directory + L"\\" + name;
    s->program.base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    s->program.size = headers(s->program.base)->OptionalHeader.SizeOfImage;
    s->index.reserve(0);
    g_store = s;
    std::thread([s] { run(*s); }).detach();
}

std::unique_ptr<Dynarmic::A64::BlockStore> code_store_attach(Dynarmic::A64::UserConfig& config) {
    if (!g_store) return nullptr;
    Store& s = *g_store;
    const uint64_t options = Dynarmic::A64::Jit::BlockStoreKey(config);
    uint64_t first = 0;
    if (!options || (!s.options.compare_exchange_strong(first, options) && first != options)) return nullptr;
    if (!first) s.wake.notify_all();
    auto store = std::make_unique<ThreadStore>(s);
    config.block_store = store.get();
    config.check_stored_blocks = g_check.load(std::memory_order_relaxed);
    return store;
}

uint64_t code_store_library_address(const std::string& path, uint64_t size) {
    if (!g_store || size >= kLibrariesSize) return 0;
    // By the path's hash: the order in which libraries are loaded matters only
    // to those that would overlap.
    constexpr uint64_t kStep = 64ull << 10;
    const uint64_t places = (kLibrariesSize - size) / kStep + 1;
    static std::mutex lock;
    static std::vector<std::pair<uint64_t, uint64_t>> taken;
    std::lock_guard<std::mutex> held(lock);
    for (uint64_t attempt = 0; attempt < 256; ++attempt) {
        const uint64_t start = kLibraries + checksum(path.data(), path.size(), attempt) % places * kStep, end = start + size;
        if (std::any_of(taken.begin(), taken.end(), [&](const auto& other) { return start < other.second && end > other.first; })) continue;
        taken.push_back({start, end});
        return start;
    }
    return 0;
}

void code_store_report() {
    if (!g_store) return;
    LOGI("cpu", "code cache: %llu blocks taken from it (%.0f ms), %llu added, %llu not storable", (unsigned long long)g_loaded.load(),
         static_cast<double>(g_load_ns.load()) / 1e6, (unsigned long long)g_written.load(), (unsigned long long)g_refused.load());
}

void code_store_code_changed() { g_code_generation.fetch_add(1, std::memory_order_acq_rel); }

void code_store_count_loaded(uint64_t nanoseconds) {
    g_loaded.fetch_add(1, std::memory_order_relaxed);
    g_load_ns.fetch_add(nanoseconds, std::memory_order_relaxed);
}

}  // namespace axrb

#else  // no other host's translator stores blocks

#include <dynarmic/interface/A64/config.h>

namespace axrb {
void code_store_start(const std::wstring&, const std::string&, const std::string&) {}
std::unique_ptr<Dynarmic::A64::BlockStore> code_store_attach(Dynarmic::A64::UserConfig&) { return nullptr; }
uint64_t code_store_library_address(const std::string&, uint64_t) { return 0; }
void code_store_code_changed() {}
void code_store_count_loaded(uint64_t) {}
void code_store_report() {}
}  // namespace axrb

#endif
