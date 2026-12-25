// The content of one asset of the app's package, as AAsset and
// AssetManager.open hand it out: a stored one comes straight from the mapped
// APK, a large compressed one is unpacked only as far as it is read.
//
// Damage in the APK is an error of the reads that meet it, not of the whole
// asset. A wrong CRC-32 is one of the read that reaches the end, for which every
// byte before it must have been read (compressed ones are, if only to skip them).
#pragma once

#include "arun/zip_reader.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace axrb::hle {

// For one thread at a time, as AAsset is.
class AssetStream {
public:
    // Up to this size a compressed asset is unpacked at once, as Android does.
    static constexpr int64_t kSmall = 64 * 1024;

    AssetStream(std::shared_ptr<const arun::pkg::ZipReader> apk, const arun::pkg::ZipEntry& entry);  // the entry is the apk's
    ~AssetStream();

    int64_t length() const { return length_; }
    int64_t position() const { return position_; }
    bool seek(int64_t position);  // only within 0..length()

    // The bytes at the position, one to `count` of them, which it moves past.
    // None at the end; nullopt if they cannot be had. Valid until the next call.
    std::optional<std::span<const uint8_t>> next(size_t count);
    // Fills `out` as far as the asset goes. -1 if any of it cannot be had.
    int64_t read(void* out, size_t count);

    // All of it, valid as long as the stream. Null if it cannot be had. A stored
    // asset is not checked: that would read all of it.
    const uint8_t* buffer();
    bool allocated() const { return !whole_.empty(); }  // buffer() is memory, not the APK

private:
    struct Unpacker;

    Unpacker& unpacker();
    bool load();
    std::optional<std::span<const uint8_t>> next_of_content(size_t count);
    bool unpack_position();

    std::shared_ptr<const arun::pkg::ZipReader> apk_;
    const arun::pkg::ZipEntry& entry_;
    int64_t length_;
    int64_t position_ = 0;
    const uint8_t* content_ = nullptr;  // all of it: in the APK or in whole_
    std::vector<uint8_t> whole_;
    // The CRC-32 of the first checked_ bytes of a stored asset.
    int64_t checked_ = 0;
    uint32_t crc_ = 0;
    std::unique_ptr<Unpacker> unpacker_;
    int64_t unpacked_again_ = 0;  // what going back has cost so far, in bytes
};

}  // namespace axrb::hle
