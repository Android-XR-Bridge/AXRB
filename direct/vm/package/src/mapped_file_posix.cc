// Read-only mapped host files on macOS and Linux (elf_image.h).
#include "arun/elf_image.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <utility>

namespace arun::elf {

namespace {
Status OsErr(const char* what, int error) {
  return Err(ReasonCode::kHostOsError, std::string(what) + ": " + std::strerror(error));
}
}  // namespace

MappedFile::~MappedFile() { Close(); }

MappedFile::MappedFile(MappedFile&& o) noexcept
    : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)) {}

MappedFile& MappedFile::operator=(MappedFile&& o) noexcept {
  if (this != &o) {
    Close();
    data_ = std::exchange(o.data_, nullptr);
    size_ = std::exchange(o.size_, 0);
  }
  return *this;
}

void MappedFile::Close() {
  if (data_ != nullptr) munmap(const_cast<std::uint8_t*>(data_), size_);
  data_ = nullptr;
  size_ = 0;
}

Result<MappedFile> MappedFile::Open(const std::wstring& path) {
  // Paths made for Windows have its separator (src/platform/host_fs.h).
  std::wstring native = path;
  std::replace(native.begin(), native.end(), L'\\', L'/');
  const int file = open(std::filesystem::path(native).c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0) return OsErr("open", errno);
  struct stat info {};
  if (fstat(file, &info) != 0 || info.st_size == 0) {
    const int error = errno;
    const bool empty = info.st_size == 0;
    close(file);
    return empty ? Err(ReasonCode::kElfMalformed, "file is empty") : OsErr("fstat", error);
  }
  const auto size = static_cast<std::size_t>(info.st_size);
  void* view = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, file, 0);
  const int error = errno;
  close(file);
  if (view == MAP_FAILED) return OsErr("mmap", error);
  MappedFile m;
  m.data_ = static_cast<const std::uint8_t*>(view);
  m.size_ = size;
  return m;
}

}  // namespace arun::elf
