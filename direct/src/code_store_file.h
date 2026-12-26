#pragma once

// The file of code_store.h, without the translator and the guest, so that
// tests/code_store_file.cpp can damage it.
//
//   header   magic, layout, the program that wrote it, the translator's
//            options, checksum
//   session  what became of the run that used the file last
//   chunks   header (blocks, bytes, position, checksum), then the records:
//            location, bytes, checksum of both and of the block, the block
//
// Chunks are only appended. One is valid by itself, so a chunk that was cut off
// (the process ended, the disk was full) ends the file for readers, and the
// next writer writes over it. A record is checked when it is used, and copied
// before that: what is executed is what was checked, whatever happens to the
// file. All numbers read from it are compared with its size first.
//
// The checksum finds damage, not intent: see code_store.h on who may write.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace axrb::code_store {

constexpr uint32_t kLayout = 2;
constexpr uint32_t kChunkMagic = 0x4b4e4843;  // "CHNK"
constexpr uint32_t kMaxBlockBytes = 1u << 20;
constexpr uint64_t kMaxChunkBytes = 16u << 20;

// An app's folder. The name may come from an APK that somebody made up: it is one
// name, and never the folder above or a file's that is there already.
inline std::string folder_name(std::string app) {
    for (char& c : app)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-')) c = '_';
    if (app.empty() || app.front() == '.') app.insert(0, "_");
    return app;
}

// Four lanes of 64 bits at a time; every bit of the input changes the result.
inline uint64_t checksum(const void* data, size_t bytes, uint64_t seed) {
    constexpr uint64_t k1 = 0x9E3779B185EBCA87ull, k2 = 0xC2B2AE3D27D4EB4Full, k3 = 0x165667B19E3779F9ull;
    const auto rotl = [](uint64_t v, int n) { return v << n | v >> (64 - n); };
    const auto* at = static_cast<const uint8_t*>(data);
    const auto load = [&] {
        uint64_t v;
        std::memcpy(&v, at, 8);
        at += 8;
        return v;
    };
    const auto round = [&](uint64_t lane, uint64_t v) { return rotl(lane + v * k2, 31) * k1; };
    uint64_t hash = seed + k3 + bytes;
    size_t left = bytes;
    if (left >= 32) {
        uint64_t a = seed + k1 + k2, b = seed + k2, c = seed, d = seed - k1;
        for (; left >= 32; left -= 32) {
            a = round(a, load());
            b = round(b, load());
            c = round(c, load());
            d = round(d, load());
        }
        for (const uint64_t lane : {a, b, c, d}) hash = (rotl(hash, 27) ^ round(0, lane)) * k1 + k3;
    }
    for (; left >= 8; left -= 8) hash = rotl(hash ^ round(0, load()), 27) * k1 + k3;
    for (; left; --left) hash = rotl(hash ^ *at++ * k3, 11) * k1;
    hash = (hash ^ hash >> 33) * k2;
    hash = (hash ^ hash >> 29) * k3;
    return hash ^ hash >> 32;
}

struct FileHeader {
    char magic[8];
    uint32_t layout;
    uint32_t reserved;
    uint64_t program[2];  // which build wrote the file
    uint64_t options;     // Jit::BlockStoreKey
    uint64_t id;          // random: chunks of another file are not this one's
    uint64_t checksum;

    void seal() { checksum = sum(); }
    bool good() const {
        return std::memcmp(magic, "AXRBCODE", 8) == 0 && layout == kLayout && checksum == sum();
    }
    uint64_t sum() const { return code_store::checksum(this, offsetof(FileHeader, checksum), kLayout); }
};
static_assert(sizeof(FileHeader) == 56);

// Behind the header, written over in place. A wrong block that got into the file
// in spite of everything would do its harm at every start, so a file does not
// outlive a run that crashed or was killed early.
struct Session {
    enum State : uint32_t {
        kRunning = 1,  // for less than a few minutes, or it ended in that time and nobody knows how
        kFine,         // ended in order, or has run for a few minutes
        kBad,          // crashed, or found a wrong block
    };
    uint32_t state;
    uint32_t bad_ends;  // of the runs before it, in a row
    uint64_t checksum;

    void seal(uint64_t id) { checksum = sum(id); }
    bool good(uint64_t id) const { return state >= kRunning && state <= kBad && checksum == sum(id); }
    uint64_t sum(uint64_t id) const { return code_store::checksum(this, offsetof(Session, checksum), id); }
};
static_assert(sizeof(Session) == 16);
constexpr uint64_t kSessionAt = sizeof(FileHeader), kChunksAt = kSessionAt + sizeof(Session);

// What the next run does with a file.
struct Plan {
    bool keep;          // else it starts again, empty
    bool use;           // else the run goes without stored blocks, to see whether they are to blame
    uint32_t bad_ends;  // in a row so far
};
inline Plan next_run(const Session& last, bool good) {
    if (good && last.state == Session::kFine) return {true, true, 0};
    const uint32_t bad_ends = good && last.bad_ends ? 2 : 1;
    return {false, bad_ends < 2, bad_ends};
}

struct ChunkHeader {
    uint32_t magic;
    uint32_t blocks;
    uint64_t bytes;  // with this header; a multiple of 8
    uint64_t position;
    uint64_t checksum;

    void seal(uint64_t id) { checksum = sum(id); }
    // Of a chunk at `at` in a file of `size` bytes.
    bool good(uint64_t id, uint64_t at, uint64_t size) const {
        return magic == kChunkMagic && checksum == sum(id) && position == at && bytes % 8 == 0 && bytes >= sizeof(ChunkHeader) &&
               bytes <= kMaxChunkBytes && at <= size && bytes <= size - at;
    }
    uint64_t sum(uint64_t id) const { return code_store::checksum(this, offsetof(ChunkHeader, checksum), id); }
};
static_assert(sizeof(ChunkHeader) == 32);

struct Record {
    uint64_t location;
    uint32_t bytes;  // of the block, which follows; a multiple of 8
    uint32_t reserved;
    uint64_t checksum;

    uint64_t sum(const void* block) const { return code_store::checksum(block, bytes, location * 0x9E3779B97F4A7C15ull ^ (uint64_t{reserved} << 32 | bytes)); }
};
static_assert(sizeof(Record) == 24);

// The bytes of the record at `at`, if one can be there: else 0.
inline uint64_t record_size(const Record& record, uint64_t left) {
    if (left < sizeof(Record) || record.bytes == 0 || record.bytes % 8 != 0 || record.bytes > kMaxBlockBytes ||
        record.bytes > left - sizeof(Record))
        return 0;
    return sizeof(Record) + record.bytes;
}

// --- reading ------------------------------------------------------------------------
//
// `read(to, from, bytes)` copies from the file's bytes; false if they cannot be
// read (a mapped file on a disk that failed).

// The header of a file that this program wrote.
template <class Read>
bool read_header(const uint8_t* file, uint64_t size, const uint64_t (&program)[2], const Read& read, FileHeader& header) {
    return size >= sizeof header && read(&header, file, sizeof header) && header.good() && std::memcmp(header.program, program, sizeof header.program) == 0;
}

// The session's, or false: it is damaged, as good as a bad end.
template <class Read>
bool read_session(const uint8_t* file, uint64_t size, uint64_t id, const Read& read, Session& session) {
    return size >= kChunksAt && read(&session, file + kSessionAt, sizeof session) && session.good(id);
}

// The header of the chunk at `at`, or false: the file ends there.
template <class Read>
bool read_chunk(const uint8_t* file, uint64_t size, uint64_t id, uint64_t at, const Read& read, ChunkHeader& chunk) {
    return at <= size && size - at >= sizeof chunk && read(&chunk, file + at, sizeof chunk) && chunk.good(id, at, size);
}

// Calls each(location, record) for the records of a chunk whose header is good.
// They may be damaged: take_block finds out.
template <class Read, class Each>
void each_record(const uint8_t* chunk, const ChunkHeader& header, const Read& read, const Each& each) {
    uint64_t at = sizeof header;
    for (uint32_t i = 0; i < header.blocks; ++i) {
        Record record;
        if (header.bytes - at < sizeof record || !read(&record, chunk + at, sizeof record)) return;
        const uint64_t size = record_size(record, header.bytes - at);
        if (!size) return;
        each(record.location, reinterpret_cast<const Record*>(chunk + at));
        at += size;
    }
}

// Copies a record's block to `block`: its size, or 0 if it is damaged or not of
// this location. `record` is one that each_record gave, so its header and as
// much as that said are in the file, but both are looked at anew.
template <class Read>
uint32_t take_block(const Record* record, uint64_t location, uint32_t limit, const Read& read, std::vector<uint64_t>& block) {
    Record head;
    if (!read(&head, record, sizeof head) || head.location != location || !record_size(head, uint64_t{sizeof head} + limit)) return 0;
    if (block.size() * 8 < head.bytes) block.resize(head.bytes / 8);
    if (!read(block.data(), record + 1, head.bytes) || head.sum(block.data()) != head.checksum) return 0;
    return head.bytes;
}

inline void append_record(std::vector<uint8_t>& chunk, uint64_t location, const void* block, uint32_t bytes) {
    Record record{location, bytes, 0, 0};
    record.checksum = record.sum(block);
    const size_t at = chunk.size();
    chunk.resize(at + sizeof record + bytes);
    std::memcpy(chunk.data() + at, &record, sizeof record);
    std::memcpy(chunk.data() + at + sizeof record, block, bytes);
}

}  // namespace axrb::code_store
