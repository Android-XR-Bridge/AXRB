// Safe ZIP/APK reader (spec 13.3: treat archive input as hostile data).
//
// Ownership: ZipReader owns its file mapping. Entry views borrow from it.
// Thread affinity: const after Open(); concurrent reads are safe.
// Error propagation: Status/Result with package_* reason codes.
// Pointers: host pointers into the mapped file only. Entry names are raw bytes
//   from the archive and are NEVER turned into host paths by this class.
//
// Deliberately NOT a general-purpose unzip: it refuses rather than accommodates.
// Every limit below exists because the alternative is a decompression bomb, an
// integer overflow, or a path escape.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "arun/elf_image.h"  // MappedFile
#include "arun/status.h"

namespace arun::pkg {

struct ZipLimits {
  std::uint32_t max_entries = 200'000;
  std::uint64_t max_entry_uncompressed = 4ull << 30;    // 4 GiB per entry
  std::uint64_t max_total_uncompressed = 16ull << 30;   // 16 GiB total
  // Per entry: the most DEFLATE can do (258 bytes from 2 bits), so only a false
  // header is above it. Games do ship small entries of 400:1 and more; what an
  // entry may cost is bounded by the sizes above.
  std::uint32_t max_compression_ratio = 1032;
  std::uint32_t max_name_length = 4096;
};

enum class CompressionMethod : std::uint16_t {
  kStore = 0,
  kDeflate = 8,
};

// How the readers opened from now on read their archives. Off by default: opening
// one reads the local header of every entry, and fails if one is damaged; names
// are searched one by one; inflate.cc and a CRC table unpack. On, which the HLE
// runtime and axrb-container choose at their start: a local header is read when
// its entry is used, and damage is an error of that entry; Find has an index;
// zlib unpacks. The results are the same but for damaged local headers, and a
// few damaged streams that only zlib refuses.
void UseFastZipReading(bool on);

// The offset of an entry's data in the archive.
class ZipDataOffset {
 public:
  ZipDataOffset() = default;
  ZipDataOffset(std::uint64_t offset) : offset_(offset) {}
  // Read from the entry's local header, at `local_header` in `archive`, each time
  // it is asked for. 0 if that header is damaged or the data does not fit.
  ZipDataOffset(std::span<const std::uint8_t> archive, std::uint64_t local_header,
                std::uint64_t data_size)
      : archive_(archive), offset_(local_header), data_size_(data_size) {}
  operator std::uint64_t() const { return archive_.empty() ? offset_ : Read(); }

 private:
  std::uint64_t Read() const;

  std::span<const std::uint8_t> archive_;  // empty: offset_ is the data's
  std::uint64_t offset_ = 0;
  std::uint64_t data_size_ = 0;
};

struct ZipEntry {
  // Raw bytes from the archive. May contain anything; not a host path.
  std::string name;
  CompressionMethod method = CompressionMethod::kStore;
  std::uint64_t compressed_size = 0;
  std::uint64_t uncompressed_size = 0;
  std::uint32_t crc32 = 0;
  std::uint64_t local_header_offset = 0;
  bool is_directory = false;
  // Offset of the entry's data, resolved from the local header. Only valid after
  // ResolveDataOffset; 0 means not yet resolved. With fast reading it is resolved
  // here, and 0 means a damaged local header.
  ZipDataOffset data_offset;
};

class ZipReader {
 public:
  static Result<ZipReader> Open(const std::wstring& path, ZipLimits limits = {});
  // For in-memory archives (tests, embedded payloads).
  static Result<ZipReader> FromBytes(std::span<const std::uint8_t> bytes, std::string name,
                                     ZipLimits limits = {});

  const std::vector<ZipEntry>& entries() const { return entries_; }
  const std::string& name() const { return name_; }
  std::uint64_t archive_size() const { return bytes_.size(); }

  // The first entry of that name. With fast reading null as well, and a line in the
  // log, when its local header is damaged: its data_offset is never 0.
  const ZipEntry* Find(std::string_view entry_name) const;

  // Returns the stored bytes WITHOUT decompressing. Valid only for kStore
  // entries; this is how an uncompressed asset can be exposed by offset/length
  // (spec 12.6) without materialising it.
  Result<std::span<const std::uint8_t>> RawData(const ZipEntry& entry) const;

  // Decompresses (or copies) an entry into a fresh buffer, enforcing the limits.
  Result<std::vector<std::uint8_t>> Extract(const ZipEntry& entry) const;

  // SHA-256 of the whole archive, for package identity (spec 2.3).
  Result<std::string> Sha256Hex() const;

 private:
  Status ParseCentralDirectory();
  Status ResolveDataOffset(ZipEntry& entry);

  elf::MappedFile file_;                 // empty for FromBytes
  std::span<const std::uint8_t> bytes_;
  std::string name_;
  ZipLimits limits_;
  std::vector<ZipEntry> entries_;
  bool fast_ = false;  // UseFastZipReading when it was opened
  // Only with fast reading: hash of the name and position in entries_, sorted. Not
  // a hash table: names chosen to collide would make filling one quadratic.
  std::vector<std::pair<std::size_t, std::uint32_t>> index_;
};

// True if the name is safe to use as a relative path component sequence, i.e. no
// traversal, no absolute form, no drive letter, no NUL, no backslash, no Windows
// device name, no trailing dot/space. Used at the HOST boundary only -- the
// virtual filesystem can represent names this rejects (spec 12.4).
bool IsSafeRelativeArchiveName(std::string_view name);

}  // namespace arun::pkg
