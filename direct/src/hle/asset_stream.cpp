#include "asset_stream.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <new>

namespace axrb::hle {

namespace {

constexpr size_t kPiece = 64 * 1024;  // unpacked at a time; zlib looks back at half of it

bool stored(const arun::pkg::ZipEntry& entry) { return entry.method == arun::pkg::CompressionMethod::kStore; }

}  // namespace

// Unpacks a compressed asset from the start on, a piece at a time.
struct AssetStream::Unpacker {
    std::span<const uint8_t> packed;
    int64_t length;
    uint32_t expected_crc;

    z_stream stream{};
    bool ready = false;  // stream is; after damage it is not
    size_t taken = 0;    // of `packed`, by stream
    uint32_t crc = 0;
    // The piece: `size` bytes of the asset from `start` on, and room for one that should not be there.
    int64_t start = 0;
    size_t size = 0;
    std::unique_ptr<uint8_t[]> piece{new uint8_t[kPiece + 1]};

    Unpacker(std::span<const uint8_t> packed_, const arun::pkg::ZipEntry& entry)
        : packed(packed_), length(static_cast<int64_t>(entry.uncompressed_size)), expected_crc(entry.crc32) {
        restart();
    }
    Unpacker(const Unpacker&) = delete;
    Unpacker& operator=(const Unpacker&) = delete;
    ~Unpacker() { inflateEnd(&stream); }

    int64_t end() const { return start + static_cast<int64_t>(size); }
    std::span<const uint8_t> from(int64_t position, size_t count) const {  // a position in the piece
        const auto at = static_cast<size_t>(position - start);
        return {piece.get() + at, std::min(count, size - at)};
    }

    void restart() {
        start = 0;
        size = taken = 0;
        crc = 0;
        inflateEnd(&stream);
        stream = {};
        ready = inflateInit2(&stream, -MAX_WBITS) == Z_OK;  // negative: no zlib header
    }

    // The piece after this one, which there must be.
    bool advance() {
        if (!ready) return false;
        start = end();
        size = 0;
        const size_t wanted = static_cast<size_t>(std::min<int64_t>(kPiece, length - start));
        // After the last one the stream has to end: it gets room to go on.
        const bool last = start + static_cast<int64_t>(wanted) == length;
        stream.next_out = piece.get();
        stream.avail_out = static_cast<uInt>(wanted + last);
        int result = Z_OK;
        while (result == Z_OK && stream.avail_out != 0) {
            if (stream.avail_in == 0) {  // zlib counts in 32 bits
                stream.next_in = const_cast<Bytef*>(packed.data() + taken);
                stream.avail_in = static_cast<uInt>(std::min<size_t>(packed.size() - taken, size_t{1} << 30));
                taken += stream.avail_in;
            }
            result = inflate(&stream, Z_NO_FLUSH);  // Z_BUF_ERROR when the input has run out
        }
        ready = stream.avail_out == static_cast<uInt>(last);
        if (!ready) return false;
        crc = static_cast<uint32_t>(crc32_z(crc, piece.get(), wanted));
        if (last && crc != expected_crc) return ready = false;
        size = wanted;
        return true;
    }
};

AssetStream::AssetStream(std::shared_ptr<const arun::pkg::ZipReader> apk, const arun::pkg::ZipEntry& entry)
    : apk_(std::move(apk)), entry_(entry), length_(static_cast<int64_t>(entry.uncompressed_size)) {
    if (!stored(entry_) || entry_.compressed_size != entry_.uncompressed_size) return;
    if (const auto data = apk_->RawData(entry_); data.ok()) content_ = data->data();
}
AssetStream::~AssetStream() = default;

bool AssetStream::seek(int64_t position) {
    if (position < 0 || position > length_) return false;
    position_ = position;
    return true;
}

AssetStream::Unpacker& AssetStream::unpacker() {
    if (!unpacker_) {
        const auto packed = apk_->RawData(entry_);
        unpacker_ = std::make_unique<Unpacker>(packed.ok() ? *packed : std::span<const uint8_t>(), entry_);
    }
    return *unpacker_;
}

// All of it into whole_. Both ways check the CRC-32.
bool AssetStream::load() {
    try {
        if (stored(entry_) || length_ <= kSmall) {
            auto bytes = apk_->Extract(entry_);
            if (!bytes.ok()) return false;
            whole_ = std::move(*bytes);
        } else {
            std::vector<uint8_t> all(static_cast<size_t>(length_));
            Unpacker& from = unpacker();
            from.restart();
            while (from.end() < length_) {
                if (!from.advance()) return false;
                std::memcpy(all.data() + from.start, from.piece.get(), from.size);
            }
            whole_ = std::move(all);
        }
    } catch (const std::bad_alloc&) {
        return false;
    }
    content_ = whole_.data();
    checked_ = length_;
    unpacker_.reset();
    return true;
}

const uint8_t* AssetStream::buffer() {
    // zipalign puts stored files at multiples of 4, and apps rely on it.
    const bool usable = content_ && (allocated() || reinterpret_cast<uintptr_t>(content_) % 4 == 0);
    return usable || load() ? content_ : nullptr;
}

std::optional<std::span<const uint8_t>> AssetStream::next_of_content(size_t count) {
    const std::span bytes(content_ + position_, std::min(count, kPiece));
    const int64_t end = position_ + static_cast<int64_t>(bytes.size());
    if (position_ <= checked_ && checked_ < end) {
        const auto crc = static_cast<uint32_t>(crc32_z(crc_, content_ + checked_, static_cast<size_t>(end - checked_)));
        if (end == length_ && crc != entry_.crc32) return std::nullopt;
        crc_ = crc;
        checked_ = end;
    }
    position_ = end;
    return bytes;
}

// Makes the unpacker's piece the one with the position in it, or has it all in content_.
bool AssetStream::unpack_position() {
    Unpacker& from = unpacker();
    if (position_ < from.start) {
        // Back means from the start again. Reading here and there would do that
        // over and over: then all of it is unpacked, once.
        unpacked_again_ += from.end();
        if (unpacked_again_ > length_ / 4) {
            if (load()) return true;
            unpacked_again_ = 0;
        }
        from.restart();
    }
    while (position_ >= from.end())
        if (!from.advance()) return false;
    return true;
}

std::optional<std::span<const uint8_t>> AssetStream::next(size_t count) {
    count = static_cast<size_t>(std::min<uint64_t>(count, static_cast<uint64_t>(length_ - position_)));
    if (count == 0) return std::span<const uint8_t>();
    if (!content_ && (stored(entry_) || length_ <= kSmall) && !load()) return std::nullopt;
    if (!content_ && !unpack_position()) return std::nullopt;
    if (content_) return next_of_content(count);
    const auto bytes = unpacker_->from(position_, count);
    position_ += static_cast<int64_t>(bytes.size());
    return bytes;
}

int64_t AssetStream::read(void* out, size_t count) {
    size_t done = 0;
    while (done < count) {
        const auto bytes = next(count - done);
        if (!bytes) return -1;
        if (bytes->empty()) break;
        std::memcpy(static_cast<uint8_t*>(out) + done, bytes->data(), bytes->size());
        done += bytes->size();
    }
    return static_cast<int64_t>(done);
}

}  // namespace axrb::hle
