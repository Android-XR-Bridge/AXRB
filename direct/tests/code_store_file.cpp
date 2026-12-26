// The file translated code is kept in (src/code_store_file.h): whatever is done
// to it, a reader gets a block as it was written or none, and never reads
// outside of the file. Files here are made in memory, with inaccessible pages
// on both sides.
#include "code_store_file.h"

#include <windows.h>

#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace axrb::code_store;

namespace {

int g_failures = 0;
void fail(const char* what, uint64_t detail) {
    if (g_failures++ < 20) std::printf("FAILED: %s (%llu)\n", what, static_cast<unsigned long long>(detail));
}

using Bytes = std::vector<uint8_t>;
using Blocks = std::map<uint64_t, std::vector<Bytes>>;  // by location, all that were ever written there

constexpr uint64_t kProgram[2] = {0x1111, 0x2222}, kOtherProgram[2] = {0x1111, 0x2223};

struct Maker {
    std::mt19937_64 random;
    Blocks blocks;

    Bytes file(uint64_t id, int chunks, int records, uint32_t most_words) {
        FileHeader header{};
        std::memcpy(header.magic, "AXRBCODE", 8);
        header.layout = kLayout;
        std::memcpy(header.program, kProgram, sizeof kProgram);
        header.options = 5;
        header.id = id;
        header.seal();
        Session session{Session::kFine, 0, 0};
        session.seal(id);
        Bytes out(reinterpret_cast<const uint8_t*>(&header), reinterpret_cast<const uint8_t*>(&header + 1));
        out.insert(out.end(), reinterpret_cast<const uint8_t*>(&session), reinterpret_cast<const uint8_t*>(&session + 1));
        for (int c = 0; c < chunks; ++c) {
            Bytes chunk(sizeof(ChunkHeader));
            for (int r = 0; r < records; ++r) {
                Bytes block(8 * (1 + random() % most_words));
                for (uint8_t& b : block) b = static_cast<uint8_t>(random() % 3 ? random() : 0);
                const uint64_t location = random() % 4 ? random() : random() % 8;  // some of them again
                blocks[location].push_back(block);
                append_record(chunk, location, block.data(), static_cast<uint32_t>(block.size()));
            }
            ChunkHeader head{kChunkMagic, static_cast<uint32_t>(records), chunk.size(), out.size(), 0};
            head.seal(id);
            std::memcpy(chunk.data(), &head, sizeof head);
            out.insert(out.end(), chunk.begin(), chunk.end());
        }
        return out;
    }
};

// The bytes, ending where a page nobody may read begins.
class Guarded {
public:
    explicit Guarded(size_t most) : pages_((most + 4095) / 4096 + 1) {
        base_ = static_cast<uint8_t*>(VirtualAlloc(nullptr, (pages_ + 1) * 4096, MEM_RESERVE, PAGE_NOACCESS));
        VirtualAlloc(base_ + 4096, (pages_ - 1) * 4096, MEM_COMMIT, PAGE_READWRITE);
    }
    ~Guarded() { VirtualFree(base_, 0, MEM_RELEASE); }
    const uint8_t* put(const Bytes& bytes) {
        uint8_t* at = base_ + pages_ * 4096 - (bytes.size() + 7) / 8 * 8;
        std::memcpy(at, bytes.data(), bytes.size());
        return at;
    }

private:
    size_t pages_;
    uint8_t* base_;
};

struct Seen {
    bool ours = false, ended_well = false;
    uint64_t end = 0;
    size_t good = 0, bad = 0;
};

// Reads it as code_store.cpp does; every block it accepts must be one of `blocks`.
Seen read_all(const uint8_t* file, uint64_t size, const Blocks& blocks, const char* what, uint64_t detail) {
    Seen seen;
    const auto read = [&](void* to, const void* from, size_t bytes) {
        const auto* at = static_cast<const uint8_t*>(from);
        if (at < file || at > file + size || bytes > static_cast<size_t>(file + size - at)) {
            fail("a read outside of the file", detail);
            return false;
        }
        std::memcpy(to, from, bytes);
        return true;
    };
    FileHeader header;
    if (!read_header(file, size, kProgram, read, header)) return seen;
    seen.ours = true;
    Session session{};
    seen.ended_well = next_run(session, read_session(file, size, header.id, read, session)).keep;
    std::vector<uint64_t> block;
    ChunkHeader chunk;
    for (seen.end = kChunksAt; read_chunk(file, size, header.id, seen.end, read, chunk); seen.end += chunk.bytes)
        each_record(file + seen.end, chunk, read, [&](uint64_t location, const Record* record) {
            const uint32_t bytes = take_block(record, location, kMaxBlockBytes, read, block);
            if (!bytes) {
                ++seen.bad;
                return;
            }
            const auto known = blocks.find(location);
            bool same = false;
            if (known != blocks.end())
                for (const Bytes& b : known->second) same = same || (b.size() == bytes && !std::memcmp(b.data(), block.data(), bytes));
            if (!same) fail(what, detail);
            ++seen.good;
        });
    return seen;
}

// What a run does with the file, by what became of those before it.
void sessions() {
    std::mt19937_64 random{3};
    for (int sequence = 0; sequence < 2000; ++sequence) {
        bool file = false, good = false;  // there is one with blocks in it; its record of the last run can be read
        Session last{};
        int bad = 0;  // runs in a row that did not end well, though they could use blocks
        for (int run = 0; run < 40; ++run) {
            const Plan plan = file ? next_run(last, good) : Plan{false, true, 0};
            if (plan.keep && !plan.use) fail("a file that is kept and not used", run);
            if (plan.keep != (file && good && last.state == Session::kFine)) fail("a file kept after a run that did not end well, or not kept", run);
            if (bad >= 2 && plan.use) fail("blocks used after two bad runs", run);
            if (bad == 0 && !plan.use) fail("no blocks used, and no run was bad", run);
            file = true;
            const uint64_t end = random() % 8;  // most runs end well
            last = {end < 5 ? Session::kFine : end == 5 ? Session::kBad : Session::kRunning, end < 5 ? 0 : plan.bad_ends, 0};
            good = random() % 50 != 0;
            bad = !good ? 1 : end < 5 ? 0 : bad + 1;  // how often is in the record, too
        }
    }
}

}  // namespace

int main() {
    sessions();
    Maker maker{std::mt19937_64{7}};
    std::mt19937_64 random{11};
    const Bytes small = maker.file(77, 3, 5, 12);
    const Bytes large = maker.file(78, 12, 60, 90);
    const Bytes other = maker.file(79, 3, 5, 12);
    Guarded memory(large.size() + 8192);
    const auto check = [&](const Bytes& file, const char* what, uint64_t detail) { return read_all(memory.put(file), file.size(), maker.blocks, what, detail); };

    // An app cannot choose another folder by its name.
    const std::pair<const char*, const char*> names[] = {{"com.example.app", "com.example.app"}, {"", "_"}, {".", "_."}, {"..", "_.."}, {"...", "_..."},
                                                         {"../..", "_.._.."}, {"..\\x", "_.._x"}, {"C:\\x", "C__x"}, {"a/b", "a_b"}, {"a:b\xc3\xa4", "a_b__"}};
    for (const auto& [app, folder] : names)
        if (folder_name(app) != folder) fail(folder, 0);

    // As written.
    const Seen whole = check(small, "undamaged", 0), whole_large = check(large, "undamaged", 1);
    if (!whole.ours || whole.good != 15 || whole.bad || whole.end != small.size()) fail("the small file is not read whole", whole.good);
    if (!whole_large.ours || whole_large.good != 720 || whole_large.bad || whole_large.end != large.size()) fail("the large file is not read whole", whole_large.good);

    // Every bit of the small file.
    size_t lost = 0;
    for (size_t bit = 0; bit < small.size() * 8; ++bit) {
        Bytes file = small;
        file[bit / 8] ^= static_cast<uint8_t>(1 << bit % 8);
        const Seen seen = check(file, "a block with a flipped bit", bit);
        if (bit < sizeof(FileHeader) * 8 && seen.ours) fail("a header with a flipped bit", bit);
        if (bit >= kSessionAt * 8 && bit < kChunksAt * 8) {
            if (seen.ended_well) fail("the last run's state with a flipped bit", bit);
            continue;
        }
        if (seen.good > 14) lost += seen.good - 14;  // in the padding, or nowhere
    }
    if (lost) fail("flipped bits that nobody noticed", lost);

    // Every length, as after a crash; and longer than written, as after a power cut.
    for (size_t size = 0; size <= small.size(); ++size) check(Bytes(small.begin(), small.begin() + size), "a truncated file", size);
    for (size_t size = 0; size < large.size(); size += 1 + random() % 400) check(Bytes(large.begin(), large.begin() + size), "a truncated file", size);
    for (size_t size = 0; size <= small.size(); size += 8) {
        Bytes file(small.begin(), small.begin() + size);
        file.resize(small.size() + 4096, 0);
        const Seen seen = check(file, "a file with zeros behind it", size);
        if (seen.ours && seen.end > small.size()) fail("zeros read as chunks", size);
    }

    // Several damages at once: bits, ranges, pieces moved, pieces of another file.
    for (int i = 0; i < 60000; ++i) {
        Bytes file = i % 4 ? small : large;
        const bool keep_header = random() % 4 != 0;
        const size_t from = keep_header ? kChunksAt : 0;
        for (int n = 1 + static_cast<int>(random() % 4); n > 0; --n) {
            const size_t at = from + random() % (file.size() - from), length = std::min<size_t>(file.size() - at, 1 + random() % 200);
            switch (random() % 6) {
                case 0: file[at] ^= static_cast<uint8_t>(1 << random() % 8); break;
                case 1: std::memset(file.data() + at, random() % 2 ? 0 : 0xFF, length); break;
                case 2:
                    for (size_t j = 0; j < length; ++j) file[at + j] = static_cast<uint8_t>(random());
                    break;
                case 3: std::memmove(file.data() + at, file.data() + from + random() % (file.size() - from - length + 1), length); break;
                case 4: std::memcpy(file.data() + at, other.data(), std::min(other.size(), length)); break;
                default: {  // a number: sizes and counts with large values
                    const uint64_t values[] = {~0ull, 0x7fffffffffffffffull, 0xffffffffull, 0x80000000ull, 1, 7, 8, file.size()};
                    const size_t place = at & ~size_t{7};
                    if (place >= from && place + 8 <= file.size()) std::memcpy(file.data() + place, &values[random() % 8], random() % 2 ? 4 : 8);
                }
            }
        }
        if (random() % 8 == 0) file.resize(random() % (file.size() + 1));
        check(file, "a damaged file", static_cast<uint64_t>(i));
    }

    // Chunk headers that are right about themselves, not about what follows.
    for (int i = 0; i < 60000; ++i) {
        Bytes file = small;
        ChunkHeader chunk;
        std::memcpy(&chunk, file.data() + kChunksAt, sizeof chunk);
        if (random() % 2) chunk.blocks = static_cast<uint32_t>(random() % 2 ? random() : random() % 40);
        if (random() % 2) chunk.bytes = random() % 2 ? random() : (random() % 80) * 8 + random() % 2;
        if (random() % 8 == 0) chunk.position ^= 8;
        chunk.seal(random() % 8 ? 77 : 79);
        std::memcpy(file.data() + kChunksAt, &chunk, sizeof chunk);
        for (int n = static_cast<int>(random() % 3); n > 0; --n) file[random() % file.size()] ^= static_cast<uint8_t>(1 << random() % 8);
        check(file, "a chunk header that is wrong", static_cast<uint64_t>(i));
    }

    // Another program's, another layout's.
    {
        Bytes file = small;
        FileHeader header;
        std::memcpy(&header, file.data(), sizeof header);
        std::memcpy(header.program, kOtherProgram, sizeof header.program);
        header.seal();
        std::memcpy(file.data(), &header, sizeof header);
        if (check(file, "another program's file", 0).ours) fail("another program's file is taken", 0);
        std::memcpy(header.program, kProgram, sizeof header.program);
        header.layout = kLayout + 1;
        header.seal();
        std::memcpy(file.data(), &header, sizeof header);
        if (check(file, "a file with another layout", 0).ours) fail("another layout is taken", 0);
    }
    // A chunk of another file at the right place.
    {
        Bytes file = small;
        std::memcpy(file.data() + kSessionAt, other.data() + kSessionAt, std::min(small.size(), other.size()) - kSessionAt);
        const Seen seen = check(file, "another file's chunks", 0);
        if (seen.good || seen.ended_well) fail("another file's chunks or state are taken", 0);
    }

    std::printf(g_failures ? "CODE_STORE_FILE_FAIL %d\n" : "CODE_STORE_FILE_PASS\n", g_failures);
    return g_failures ? 1 : 0;
}
