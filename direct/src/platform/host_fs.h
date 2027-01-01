#pragma once
// Files of the host for the Linux system calls (files.cpp) and for the
// runtime's own data. Paths are wide strings everywhere, as Windows has them;
// on POSIX hosts they are UTF-8 at the system call, and a backslash in one is
// a separator like the slash (a guest name with a backslash in it reaches the
// host escaped, see escape_component in vfs.cpp). Results are 0 (or a count)
// or Linux's negative errno.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>

namespace axrb::os {

#ifdef _WIN32
constexpr wchar_t kSeparator = L'\\', kOtherSeparator = L'/';
#else
constexpr wchar_t kSeparator = L'/', kOtherSeparator = L'\\';
// The path as the system calls take it.
std::string native_path(const std::wstring& path);
#endif

// The host's error number of a failed system call.
int64_t last_errno();

// An open file: a HANDLE, or a descriptor in the same clothes.
using File = void*;
inline const File kNoFile = reinterpret_cast<File>(static_cast<intptr_t>(-1));

struct FileInfo {
    bool directory = false;
    uint64_t size = 0;
    uint32_t links = 1;
    int64_t modified_ns = 0, accessed_ns = 0, created_ns = 0;  // since 1970
};

// Which file it is, whatever name it was opened by.
struct FileId {
    uint64_t device = 0, file = 0;
    auto operator<=>(const FileId&) const = default;
};

struct OpenHow {
    bool read = false, write = false;  // neither: the file's attributes only
    bool create = false;               // if it is not there
    bool exclusive = false;            // with create: it must not be there
    bool truncate = false;
    bool directory = false;            // it is one (path_info)
};

// Windows: files opened from now on are read ahead when they are read in order
// (see FileHandles in host_fs_windows.cpp). Off by default; the HLE runtime
// turns it on before its first file. The other hosts always read ahead.
void set_file_read_ahead(bool on);
int64_t file_open(const std::wstring& path, const OpenHow& how, File& out);
void file_close(File file);
#ifdef _WIN32
// The HANDLE of an open file, for calls that neither read nor write it.
void* file_handle(File file);
#endif
// Positioned; several threads may use one file at once. A read is shorter
// than asked for only at the end of the file.
int64_t file_read(File file, void* buffer, uint64_t bytes, uint64_t offset);
int64_t file_write(File file, const void* buffer, uint64_t bytes, uint64_t offset);
// As the offset of a write: behind what is in the file, whoever else writes there at the same time.
inline constexpr uint64_t kFileEnd = ~0ull;
int64_t file_size(File file);
int64_t file_resize(File file, uint64_t bytes);
void file_sync(File file);
int64_t file_info(File file, FileInfo& out);
bool file_id(File file, FileId& out);
// A new file that is gone when it is closed; `path` is where it was made.
int64_t file_temporary(File& out, std::wstring& path);
// A file to read and write under this name for as long as it is open here, at
// most until this process ends. Whoever opens it as well has to share it for
// deletion. Only Windows deletes it then; elsewhere it stays.
int64_t file_until_exit(const std::wstring& path, File& out);

int64_t path_info(const std::wstring& path, FileInfo& out);
bool path_exists(const std::wstring& path, bool* directory = nullptr);
// The same answers for less (Vfs::set_quick). `certain`: whether the answer is
// everybody's, so that java.io need not ask itself. It is not for a link (this
// describes the link, Java the file behind it), for what is neither a file nor
// a directory, for a time outside FileInfo's range, for a path too long for
// this and for errors other than a missing file. The size of a directory is
// not the same: Windows has several opinions on it.
int64_t quick_path_info(const std::wstring& path, FileInfo& out, bool* certain = nullptr);
bool quick_path_exists(const std::wstring& path, bool* directory = nullptr);
int64_t remove_file(const std::wstring& path);  // open handles keep working
int64_t remove_empty_directory(const std::wstring& path);
// `replace`: over a file that is there, at once.
int64_t rename_path(const std::wstring& from, const std::wstring& to, bool replace);
int64_t make_directory(const std::wstring& path);
// Writes `target` so that it is either as it was or complete: the data goes to
// `temp` (same volume), is on disk, and then takes the target's name.
bool write_file_atomically(const std::wstring& temp, const std::wstring& target, const void* data, size_t size);
// The whole file, if it is not larger than `limit`.
bool read_file(const std::wstring& path, uint64_t limit, std::string& out);
void make_directories(const std::wstring& path);  // with the missing parents
void list_directory(const std::wstring& path, const std::function<void(const std::wstring& name, bool directory)>& each);
struct DiskSpace {
    uint64_t total = 0, free = 0, available = 0;
};
DiskSpace disk_space();
// Absolute, without "." and "..".
std::wstring full_path(const std::wstring& path);
std::wstring temporary_directory();  // with a separator at the end
std::FILE* open_stdio(const std::wstring& path, const char* mode);

// For the functions of std::filesystem and the file streams.
inline std::filesystem::path fs_path(const std::wstring& path) {
#ifdef _WIN32
    return path;
#else
    return native_path(path);
#endif
}

}  // namespace axrb::os
