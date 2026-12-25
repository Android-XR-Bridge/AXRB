// How assets are read (src/hle/asset_stream.h), against APKs made here: stored
// and compressed ones of sizes around the pieces they are unpacked in, forwards
// and back, and damaged ones.
#include "hle/asset_stream.h"

#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using axrb::hle::AssetStream;
using arun::pkg::ZipReader;
using Bytes = std::vector<uint8_t>;

namespace {

int failures = 0;
#define CHECK(condition) \
    ((condition) ? void() : (std::printf("FAIL line %d: %s\n", __LINE__, #condition), void(++failures)))

constexpr size_t kPiece = AssetStream::kSmall;

uint32_t crc_of(const Bytes& data) { return static_cast<uint32_t>(crc32_z(0, data.data(), data.size())); }

// A little of everything: runs, repeats and bytes that do not compress.
Bytes content(size_t size) {
    std::mt19937 random(static_cast<unsigned>(size));
    Bytes out(size);
    for (size_t i = 0; i < size; ++i) out[i] = static_cast<uint8_t>(i >> 12 & 1 ? random() : i >> 8 & 1 ? i * i / 7 : i >> 14);
    return out;
}

Bytes deflated(const Bytes& data) {
    z_stream z{};
    deflateInit2(&z, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    Bytes out(deflateBound(&z, static_cast<uLong>(data.size())) + 16);
    z.next_in = const_cast<Bytef*>(data.data());
    z.avail_in = static_cast<uInt>(data.size());
    z.next_out = out.data();
    z.avail_out = static_cast<uInt>(out.size());
    CHECK(deflate(&z, Z_FINISH) == Z_STREAM_END);
    out.resize(z.total_out);
    deflateEnd(&z);
    return out;
}

// An APK of one entry, "a", whose data starts `skew` bytes after a multiple of 4.
struct Apk {
    Bytes bytes;
    std::shared_ptr<ZipReader> zip;

    Apk(bool compressed, const Bytes& packed, uint32_t crc, size_t size, size_t skew = 0) {
        const auto put = [&](uint64_t value, int count) {
            for (int i = 0; i < count; ++i) bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
        };
        const auto common = [&](size_t extra) {  // version, flags, method, time, CRC, sizes, name and extra lengths
            put(20, 2), put(0, 2), put(compressed ? 8 : 0, 2), put(0, 4), put(crc, 4);
            put(packed.size(), 4), put(size, 4), put(1, 2), put(extra, 2);
        };
        bytes.reserve(packed.size() + 256);  // so that the data stays where it is
        const size_t extra = 1 + (skew + 4 - reinterpret_cast<uintptr_t>(bytes.data()) % 4) % 4;  // 30 + 1 + 1 is one
        put(0x04034b50, 4), common(extra), put('a', 1), put(0, static_cast<int>(extra));
        bytes.insert(bytes.end(), packed.begin(), packed.end());
        const size_t directory = bytes.size();
        put(0x02014b50, 4), put(20, 2), common(0);
        put(0, 2), put(0, 2), put(0, 2), put(0, 4), put(0, 4), put('a', 1);
        const size_t directory_size = bytes.size() - directory;
        put(0x06054b50, 4), put(0, 4), put(1, 2), put(1, 2);
        put(directory_size, 4), put(directory, 4), put(0, 2);
        auto opened = ZipReader::FromBytes(bytes, "test");
        CHECK(opened.ok());
        if (opened.ok()) zip = std::make_shared<ZipReader>(std::move(*opened));
    }
    Apk(const Apk&) = delete;
    AssetStream open() const { return AssetStream(zip, *zip->Find("a")); }
};

// Reads from the position on in steps of `step`, up to the end or damage.
Bytes rest(AssetStream& asset, size_t step, bool* damaged = nullptr) {
    Bytes out, buffer(step);
    for (;;) {
        const int64_t got = asset.read(buffer.data(), step);
        if (damaged) *damaged = got < 0;
        if (got <= 0) return out;
        out.insert(out.end(), buffer.begin(), buffer.begin() + static_cast<size_t>(got));
        if (static_cast<size_t>(got) < step) CHECK(asset.position() == asset.length());
    }
}

void whole(bool compressed, size_t size) {
    const Bytes data = content(size), packed = compressed ? deflated(data) : data;
    const Apk apk(compressed, packed, crc_of(data), size);
    bool damaged = true;
    for (const size_t step : {size_t{1}, size_t{7}, size_t{4096}, kPiece - 1, kPiece, size + 10}) {
        if (step < 100 && size > 3 * kPiece) continue;
        AssetStream asset = apk.open();
        CHECK(asset.length() == static_cast<int64_t>(size) && asset.position() == 0);
        CHECK(rest(asset, step, &damaged) == data && !damaged);
        uint8_t byte = 0;
        CHECK(asset.read(&byte, 1) == 0 && asset.position() == asset.length());
        CHECK(asset.seek(0) && rest(asset, 5000, &damaged) == data && !damaged);
    }
    AssetStream asset = apk.open();
    CHECK(!asset.seek(-1) && !asset.seek(static_cast<int64_t>(size) + 1) && asset.position() == 0);
    CHECK(asset.seek(static_cast<int64_t>(size)) && rest(asset, 100, &damaged).empty() && !damaged);
    CHECK(asset.seek(static_cast<int64_t>(size / 2)));
    const uint8_t* buffer = asset.buffer();
    CHECK((size == 0 || buffer) && asset.position() == static_cast<int64_t>(size / 2));
    CHECK(size == 0 || std::memcmp(buffer, data.data(), size) == 0);
    CHECK(asset.allocated() == (compressed && size != 0));
    CHECK(rest(asset, 999) == Bytes(data.begin() + static_cast<ptrdiff_t>(size / 2), data.end()));
    CHECK(asset.buffer() == buffer);
}

// Reads all over the place see what is there, and are not slower and slower.
void back_and_forth(bool compressed) {
    const size_t size = 20 * kPiece + 1234;
    const Bytes data = content(size), packed = compressed ? deflated(data) : data;
    const Apk apk(compressed, packed, crc_of(data), size);
    std::mt19937 random(1);
    Bytes buffer(3 * kPiece);
    for (int round = 0; round < 20; ++round) {
        AssetStream asset = apk.open();
        int wrong = 0;
        for (int i = 0; i < 200; ++i) {
            const size_t at = random() % (size + 1), count = random() % (i % 10 ? 1000 : buffer.size());
            const size_t there = std::min(count, size - at);
            wrong += !asset.seek(static_cast<int64_t>(at));
            wrong += asset.read(buffer.data(), count) != static_cast<int64_t>(there) || std::memcmp(buffer.data(), data.data() + at, there) != 0;
            wrong += asset.position() != static_cast<int64_t>(at + there);
        }
        CHECK(wrong == 0);
        CHECK(asset.allocated() == compressed);
    }
    // A header, and then all: nothing of it stays in memory.
    AssetStream asset = apk.open();
    CHECK(asset.read(buffer.data(), 16) == 16 && asset.seek(0) && rest(asset, 10000) == data && !asset.allocated());
}

void alignment() {
    const Bytes data = content(3 * kPiece);
    for (size_t skew = 0; skew < 4; ++skew) {
        const Apk apk(false, data, crc_of(data), data.size(), skew);
        AssetStream asset = apk.open();
        const uint8_t* buffer = asset.buffer();
        const bool inside = buffer >= apk.bytes.data() && buffer < apk.bytes.data() + apk.bytes.size();
        CHECK(buffer && reinterpret_cast<uintptr_t>(buffer) % 4 == 0 && !std::memcmp(buffer, data.data(), data.size()));
        CHECK(inside == (skew == 0) && asset.allocated() == !inside);
    }
}

// Of a damaged asset, what comes before the damage can be read, and what follows
// is an error, again and again; the parts before it stay readable.
void damaged(const Apk& apk, const Bytes& data, size_t good) {
    AssetStream asset = apk.open();
    Bytes buffer(data.size() + 100);
    for (int i = 0; i < 3; ++i) {
        CHECK(asset.seek(0));
        CHECK(asset.read(buffer.data(), good) == static_cast<int64_t>(good) && !std::memcmp(buffer.data(), data.data(), good));
        bool error = false;
        const Bytes more = rest(asset, 1000, &error);
        CHECK(error && more.size() < data.size() - good);
        CHECK(asset.read(buffer.data(), 1) == -1);
        CHECK(asset.seek(0) && asset.read(buffer.data(), buffer.size()) == -1);
    }
}

void damage() {
    const size_t size = 10 * kPiece;
    const Bytes data = content(size), packed = deflated(data);
    const uint32_t crc = crc_of(data);
    Bytes buffer(size);

    // A wrong CRC-32: the read that reaches the end.
    const Apk stored_crc(false, data, crc ^ 1, size), packed_crc(true, packed, crc ^ 1, size);
    damaged(stored_crc, data, size - 1);
    damaged(packed_crc, data, size - kPiece);
    AssetStream asset = stored_crc.open();  // not all of it read: nobody knows
    CHECK(asset.seek(size - 10) && asset.read(buffer.data(), 100) == 10);
    CHECK(packed_crc.open().buffer() == nullptr);

    // The compressed data ends early, or there is something else in the middle of it.
    damaged(Apk(true, Bytes(packed.begin(), packed.begin() + static_cast<ptrdiff_t>(packed.size() / 2)), crc, size), data, 2 * kPiece);
    damaged(Apk(true, Bytes(packed.begin(), packed.end() - 1), crc, size), data, size - kPiece);
    Bytes broken = packed;
    std::fill(broken.begin() + static_cast<ptrdiff_t>(broken.size() / 2), broken.end(), uint8_t{0xff});
    damaged(Apk(true, broken, crc, size), data, 2 * kPiece);
    // It holds more or less than the directory says.
    damaged(Apk(true, packed, crc, size + 1), data, size - kPiece);
    damaged(Apk(true, packed, crc, size + kPiece), data, size - kPiece);
    damaged(Apk(true, packed, crc, size - 1), data, size - 2 * kPiece);
    damaged(Apk(true, packed, crc, size - kPiece), data, size - 2 * kPiece);

    // All of a small one is unpacked first, and none of these can be had.
    const Bytes few = content(5000), few_packed = deflated(few);
    const Apk none[] = {{true, few_packed, crc_of(few) ^ 1, few.size()},
                        {true, Bytes(few_packed.begin(), few_packed.end() - 1), crc_of(few), few.size()},
                        {true, few_packed, crc_of(few), few.size() + 1},
                        {true, {}, 0, 1},
                        {false, few, crc_of(few), few.size() + 1},
                        {false, data, crc, size - 1}};
    for (const Apk& apk : none) {
        AssetStream bad = apk.open();
        CHECK(bad.read(buffer.data(), 1) == -1 && bad.read(buffer.data(), 1) == -1 && bad.position() == 0);
        CHECK(!bad.buffer() && bad.read(buffer.data(), 0) == 0);
    }
    // Except that a small stored one is not unpacked.
    CHECK(Apk(false, few, crc_of(few) ^ 1, few.size()).open().read(buffer.data(), 1) == 1);
}

}  // namespace

int main() {
    for (const bool compressed : {false, true}) {
        for (const size_t size : {size_t{0}, size_t{1}, size_t{5000}, kPiece - 1, kPiece, kPiece + 1, 2 * kPiece, 2 * kPiece + 1, 9 * kPiece + 77})
            whole(compressed, size);
        back_and_forth(compressed);
    }
    alignment();
    damage();
    std::printf("asset stream: %d failure(s)\n", failures);
    return failures != 0;
}
