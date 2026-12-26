// Raw DEFLATE decompression (RFC 1951) with the bundled zlib, for the HLE runtime
// (UseFastZipReading), whose libz.so is made of it as well.
//
// Ownership: pure function over caller-provided buffers.
// Thread affinity: none; no global state.
// Error propagation: Status with package_malformed / resource_exhausted.
// Pointers: host pointers into caller buffers only.
//
// Input is hostile (spec 13.3). zlib writes nothing outside the output, whose
// size is the one the caller declared, and gives up as soon as it can neither
// read nor write any more, so a corrupt stream ends with an error.

#include <algorithm>
#include <cstdint>
#include <format>
#include <span>

#include <zlib.h>

#include "arun/status.h"

namespace arun::pkg {

// Decompresses a raw DEFLATE stream into `output`, which must already be sized to
// the expected uncompressed length. Producing a different length is an error: the
// ZIP central directory told us what to expect, and a mismatch means the archive
// is malformed or tampered with.
Status InflateZlib(std::span<const std::uint8_t> input, std::span<std::uint8_t> output) {
  z_stream stream{};
  if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {  // negative: no zlib header, no checksum
    return Err(ReasonCode::kResourceExhausted, "deflate: no memory for the decompressor");
  }

  // zlib counts in 32 bits, and an entry can be larger: it gets both buffers in
  // pieces. It takes no null output, which is what an empty entry has.
  constexpr std::size_t kPiece = std::size_t{1} << 30;
  std::uint8_t nothing = 0;
  std::size_t in_left = input.size();
  std::size_t out_left = output.size();
  stream.next_in = const_cast<Bytef*>(input.data());
  stream.next_out = output.empty() ? &nothing : output.data();
  int result = Z_OK;
  while (result == Z_OK) {
    if (stream.avail_in == 0) {
      stream.avail_in = static_cast<uInt>(std::min(in_left, kPiece));
      in_left -= stream.avail_in;
    }
    if (stream.avail_out == 0) {
      stream.avail_out = static_cast<uInt>(std::min(out_left, kPiece));
      out_left -= stream.avail_out;
    }
    // Z_FINISH saves zlib its copy of the last 32 KiB for the next piece.
    result = inflate(&stream, in_left == 0 && out_left == 0 ? Z_FINISH : Z_NO_FLUSH);
  }
  in_left += stream.avail_in;
  out_left += stream.avail_out;
  const char* const message = stream.msg;  // a literal
  inflateEnd(&stream);

  switch (result) {
    case Z_STREAM_END:
      break;
    case Z_BUF_ERROR:  // no further
      return Err(ReasonCode::kPackageMalformed,
                 in_left == 0 ? "deflate: truncated stream"
                              : "deflate: output exceeds the declared uncompressed size");
    case Z_MEM_ERROR:
      return Err(ReasonCode::kResourceExhausted, "deflate: no memory for the decompressor");
    default:
      return Err(ReasonCode::kPackageMalformed,
                 std::format("deflate: {}", message != nullptr ? message : "corrupt stream"));
  }
  if (out_left != 0) {
    return Err(ReasonCode::kPackageMalformed,
               std::format("deflate: produced {} bytes but the directory declared {}",
                           output.size() - out_left, output.size()));
  }
  return Status::Ok();
}

}  // namespace arun::pkg
