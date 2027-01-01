// host_fs.h on Windows.

#include "host_fs.h"

#include "../linux.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace axrb::os {
using namespace linux_abi;

namespace {

int64_t errno_from_win32(DWORD error) {
    switch (error) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_NAME:
        case ERROR_BAD_PATHNAME:
        case ERROR_INVALID_DRIVE: return -ENOENT_;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION: return -EACCES_;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS: return -EEXIST_;
        case ERROR_DIR_NOT_EMPTY: return -ENOTEMPTY_;
        case ERROR_DIRECTORY: return -ENOTDIR_;
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL: return -ENOSPC_;
        case ERROR_INVALID_HANDLE: return -EBADF_;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY: return -ENOMEM_;
        case ERROR_FILENAME_EXCED_RANGE: return -ENAMETOOLONG_;
        case ERROR_NOT_SAME_DEVICE: return -EXDEV_;
        case ERROR_WRITE_PROTECT: return -EROFS_;
        case ERROR_NOACCESS: return -EFAULT_;
        case ERROR_BROKEN_PIPE: return -EPIPE_;
        default: return -EIO_;
    }
}

int64_t unix_ns(const FILETIME& ft) {
    const uint64_t t = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return static_cast<int64_t>((t - 116444736000000000ull) * 100);
}

uint64_t join(DWORD high, DWORD low) { return (static_cast<uint64_t>(high) << 32) | low; }

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// Regular files are opened for overlapped I/O: Windows serializes every
// read and write on a synchronous handle, and engines read one package file
// from several threads at once. Each call still waits for its own transfer.
int64_t transfer(HANDLE handle, bool write, void* buf, uint64_t len, uint64_t offset) {
    struct Event {
        HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ~Event() { if (handle) CloseHandle(handle); }
    };
    thread_local Event event;
    uint64_t done = 0;
    while (done < len) {
        OVERLAPPED ov{};
        uint64_t at = offset == kFileEnd ? offset : offset + done;  // WriteFile has the same number for the end
        ov.Offset = static_cast<DWORD>(at);
        ov.OffsetHigh = static_cast<DWORD>(at >> 32);
        ov.hEvent = event.handle;
        DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(len - done, 64ull << 20)), moved = 0;
        uint8_t* data = static_cast<uint8_t*>(buf) + done;
        BOOL ok = write ? WriteFile(handle, data, chunk, nullptr, &ov) : ReadFile(handle, data, chunk, nullptr, &ov);
        if (ok || GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResult(handle, &ov, &moved, TRUE);
        if (!ok) {
            DWORD error = GetLastError();
            if (!write && error == ERROR_HANDLE_EOF) break;
            return done ? static_cast<int64_t>(done) : errno_from_win32(error);
        }
        done += moved;
        if (write ? !moved : moved < chunk) break;
    }
    return static_cast<int64_t>(done);
}

std::atomic<bool> g_read_ahead{false};

// What a File points at. An overlapped handle is all there is by default. But
// Windows reads ahead only on a synchronous one, which makes small reads in
// order many times faster when the file is not in its cache. With read-ahead
// on, a read takes the synchronous handle if no other thread is using it and
// the overlapped one otherwise. A file opened only for reading starts with the
// synchronous handle, one opened for writing too gets it when it is read in
// order. All other calls on a file that can be written stay on the overlapped
// handle, as without read-ahead.
struct FileHandles {
    HANDLE overlapped = INVALID_HANDLE_VALUE;  // or a directory's only handle
    HANDLE synchronous = INVALID_HANDLE_VALUE;
    bool read_ahead = false;
    bool read_only = false;             // with read_ahead: synchronous came first
    std::mutex turn;                    // held to use synchronous and the next two
    uint64_t next = 0;                  // where the last read ended
    bool synchronous_tried = false;
    std::once_flag overlapped_tried;    // of a read_only file

    ~FileHandles() {
        if (synchronous != INVALID_HANDLE_VALUE) CloseHandle(synchronous);
        if (overlapped != INVALID_HANDLE_VALUE) CloseHandle(overlapped);
    }
};

FileHandles& handles(File file) { return *static_cast<FileHandles*>(file); }

// A second handle of the same file, whatever its name is by now, if any.
HANDLE reopen(HANDLE handle, DWORD flags) { return ReOpenFile(handle, GENERIC_READ, kShareAll, flags); }

// The handle for one call, as long as this object lives.
class Use {
public:
    explicit Use(File file, bool reading = false) {
        FileHandles& f = handles(file);
        if (f.read_ahead && (reading || f.read_only)) {
            turn_ = std::unique_lock<std::mutex>(f.turn, std::try_to_lock);
            if (turn_ && f.synchronous != INVALID_HANDLE_VALUE) {
                handle = f.synchronous;
                return;
            }
            if (turn_) turn_.unlock();
        }
        if (f.read_only)
            std::call_once(f.overlapped_tried, [&f] { f.overlapped = reopen(f.synchronous, FILE_FLAG_OVERLAPPED); });
        handle = f.overlapped;
        if (f.read_only && handle == INVALID_HANDLE_VALUE) {  // one call after the other, then
            turn_.lock();
            handle = f.synchronous;
        }
    }
    HANDLE handle = INVALID_HANDLE_VALUE;

private:
    std::unique_lock<std::mutex> turn_;
};

// GetFileInformationByName (Windows 11 24H2) answers from the file's name.
// The older calls open and close the file for it, which costs several times
// as much. The declarations are in newer SDKs only.
struct StatBasicInformation {  // FILE_STAT_BASIC_INFORMATION
    LARGE_INTEGER file_id, created, accessed, modified, changed, allocated, size;
    ULONG attributes, reparse_tag, links, device_type, device_characteristics, reserved;
    LARGE_INTEGER volume;
    BYTE file_id_128[16];
};
static_assert(sizeof(StatBasicInformation) == 104);

enum class ByName { Found, Missing, AskOtherwise };

// AskOtherwise: Windows does not have the call, the file system does not
// support it (exFAT, some network drives), the path is a link, or an error the
// older calls may report differently.
ByName query_by_name(const std::wstring& path, StatBasicInformation& info) {
    using Query = BOOL(WINAPI*)(PCWSTR, int, PVOID, ULONG);
    static const Query query =
        reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "GetFileInformationByName"));
    constexpr int kStatBasicByName = 3;  // FileStatBasicByNameInfo
    if (!query) return ByName::AskOtherwise;
    if (query(path.c_str(), kStatBasicByName, &info, sizeof info))
        return info.attributes & FILE_ATTRIBUTE_REPARSE_POINT ? ByName::AskOtherwise : ByName::Found;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ByName::Missing : ByName::AskOtherwise;
}

FILETIME filetime(LARGE_INTEGER t) { return {t.LowPart, static_cast<DWORD>(t.HighPart)}; }

// Whether unix_ns holds this time: 1678 to 2261.
bool fits_ns(const FILETIME& ft) {
    const uint64_t t = join(ft.dwHighDateTime, ft.dwLowDateTime);
    return t > 116444736000000000ull - 92000000000000000ull && t < 116444736000000000ull + 92000000000000000ull;
}

}  // namespace

int64_t last_errno() { return errno_from_win32(GetLastError()); }

void set_file_read_ahead(bool on) { g_read_ahead = on; }

int64_t file_open(const std::wstring& path, const OpenHow& how, File& out) {
    out = kNoFile;
    DWORD desired = FILE_READ_ATTRIBUTES | SYNCHRONIZE;
    if (how.read) desired |= GENERIC_READ;
    if (how.write) desired |= GENERIC_WRITE;
    DWORD disposition = OPEN_EXISTING;
    if (how.create) disposition = how.exclusive ? CREATE_NEW : OPEN_ALWAYS;
    else if (how.truncate && how.write) disposition = TRUNCATE_EXISTING;
    const bool read_ahead = g_read_ahead && how.read && !how.directory, read_only = read_ahead && !how.write;
    const DWORD kind = how.directory ? FILE_FLAG_BACKUP_SEMANTICS : read_only ? 0 : FILE_FLAG_OVERLAPPED;
    HANDLE handle = CreateFileW(path.c_str(), desired, kShareAll, nullptr, disposition, FILE_ATTRIBUTE_NORMAL | kind, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return last_errno();
    auto* file = new FileHandles;
    (read_only ? file->synchronous : file->overlapped) = handle;
    file->read_ahead = read_ahead;
    file->read_only = read_only;
    out = file;
    if (how.create && how.truncate && how.write) file_resize(out, 0);
    return 0;
}

void file_close(File file) { delete &handles(file); }

void* file_handle(File file) {
    const FileHandles& f = handles(file);
    return f.read_only ? f.synchronous : f.overlapped;
}

int64_t file_read(File file, void* buffer, uint64_t bytes, uint64_t offset) {
    FileHandles& f = handles(file);
    if (f.read_ahead && !f.read_only) {
        std::unique_lock<std::mutex> turn(f.turn, std::try_to_lock);
        if (turn && !f.synchronous_tried && offset && offset == f.next) {
            f.synchronous = reopen(f.overlapped, 0);
            f.synchronous_tried = true;
        }
        if (turn) f.next = offset + bytes;
    }
    return transfer(Use(file, true).handle, false, buffer, bytes, offset);
}

int64_t file_write(File file, const void* buffer, uint64_t bytes, uint64_t offset) {
    return transfer(Use(file).handle, true, const_cast<void*>(buffer), bytes, offset);
}

int64_t file_size(File file) {
    LARGE_INTEGER size{};
    GetFileSizeEx(Use(file).handle, &size);
    return size.QuadPart;
}

int64_t file_resize(File file, uint64_t bytes) {
    FILE_END_OF_FILE_INFO info{};
    info.EndOfFile.QuadPart = static_cast<LONGLONG>(bytes);
    return SetFileInformationByHandle(Use(file).handle, FileEndOfFileInfo, &info, sizeof info) ? 0 : last_errno();
}

void file_sync(File file) { FlushFileBuffers(Use(file).handle); }

int64_t file_info(File file, FileInfo& out) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(Use(file).handle, &info)) return last_errno();
    out = {(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, join(info.nFileSizeHigh, info.nFileSizeLow), info.nNumberOfLinks,
           unix_ns(info.ftLastWriteTime), unix_ns(info.ftLastAccessTime), unix_ns(info.ftCreationTime)};
    return 0;
}

bool file_id(File file, FileId& out) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(Use(file).handle, &info)) return false;
    out = {info.dwVolumeSerialNumber, join(info.nFileIndexHigh, info.nFileIndexLow)};
    return true;
}

int64_t file_temporary(File& out, std::wstring& path) {
    wchar_t name[MAX_PATH];
    GetTempFileNameW(temporary_directory().c_str(), L"amf", 0, name);
    out = kNoFile;
    HANDLE handle = CreateFileW(name, GENERIC_READ | GENERIC_WRITE | DELETE, kShareAll, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return -ENOMEM_;
    auto* file = new FileHandles;  // in memory anyway: never read ahead
    file->overlapped = handle;
    out = file;
    path = name;
    return 0;
}

int64_t file_until_exit(const std::wstring& path, File& out) {
    out = kNoFile;
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, kShareAll, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return last_errno();
    auto* file = new FileHandles;
    file->overlapped = handle;
    out = file;
    return 0;
}

int64_t path_info(const std::wstring& path, FileInfo& out) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return last_errno();
    const bool directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out = {directory, join(data.nFileSizeHigh, data.nFileSizeLow), directory ? 2u : 1u, unix_ns(data.ftLastWriteTime),
           unix_ns(data.ftLastAccessTime), unix_ns(data.ftCreationTime)};
    return 0;
}

bool path_exists(const std::wstring& path, bool* directory) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return false;
    if (directory) *directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return true;
}

int64_t quick_path_info(const std::wstring& path, FileInfo& out, bool* certain) {
    if (certain) *certain = false;
    StatBasicInformation info;
    const ByName found = query_by_name(path, info);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (found == ByName::Found) {
        data = {info.attributes, filetime(info.created), filetime(info.accessed), filetime(info.modified),
                static_cast<DWORD>(info.size.HighPart), info.size.LowPart};
    } else if (found == ByName::Missing || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        const int64_t error = found == ByName::Missing ? -ENOENT_ : last_errno();
        // Java can use paths that are too long here.
        if (certain) *certain = error == -ENOENT_ && path.size() < MAX_PATH;
        return error;
    }
    const bool directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out = {directory, join(data.nFileSizeHigh, data.nFileSizeLow), directory ? 2u : 1u, unix_ns(data.ftLastWriteTime),
           unix_ns(data.ftLastAccessTime), unix_ns(data.ftCreationTime)};
    if (certain) *certain = !(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && fits_ns(data.ftLastWriteTime);
    return 0;
}

bool quick_path_exists(const std::wstring& path, bool* directory) {
    StatBasicInformation info;
    switch (query_by_name(path, info)) {
        case ByName::Missing: return false;
        case ByName::AskOtherwise: return path_exists(path, directory);
        case ByName::Found: break;
    }
    if (directory) *directory = (info.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return true;
}

int64_t remove_file(const std::wstring& path) {
    // POSIX semantics: the name goes away now, open handles keep working.
    HANDLE h = CreateFileW(path.c_str(), DELETE, kShareAll, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return last_errno();
    FILE_DISPOSITION_INFO_EX info{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                                  FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE};
    BOOL ok = SetFileInformationByHandle(h, FileDispositionInfoEx, &info, sizeof info);
    if (!ok) {
        FILE_DISPOSITION_INFO legacy{TRUE};
        ok = SetFileInformationByHandle(h, FileDispositionInfo, &legacy, sizeof legacy);
    }
    const DWORD error = GetLastError();
    CloseHandle(h);
    return ok ? 0 : errno_from_win32(error);
}

int64_t remove_empty_directory(const std::wstring& path) { return RemoveDirectoryW(path.c_str()) ? 0 : last_errno(); }

int64_t rename_path(const std::wstring& from, const std::wstring& to, bool replace) {
    HANDLE h = CreateFileW(from.c_str(), DELETE | SYNCHRONIZE, kShareAll, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return last_errno();
    std::vector<uint8_t> buffer(sizeof(FILE_RENAME_INFO) + to.size() * sizeof(wchar_t) + 16);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    info->Flags = FILE_RENAME_FLAG_POSIX_SEMANTICS | (replace ? FILE_RENAME_FLAG_REPLACE_IF_EXISTS : 0);
    info->RootDirectory = nullptr;
    info->FileNameLength = static_cast<DWORD>(to.size() * sizeof(wchar_t));
    std::memcpy(info->FileName, to.data(), info->FileNameLength);
    const BOOL ok = SetFileInformationByHandle(h, FileRenameInfoEx, info, static_cast<DWORD>(buffer.size()));
    const DWORD error = GetLastError();
    CloseHandle(h);
    if (ok || MoveFileExW(from.c_str(), to.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0)) return 0;
    return errno_from_win32(error);
}

int64_t make_directory(const std::wstring& path) { return CreateDirectoryW(path.c_str(), nullptr) ? 0 : last_errno(); }

// The rename is by the handle that wrote the file, which nothing else can open
// meanwhile (a virus scanner would).
bool write_file_atomically(const std::wstring& temp, const std::wstring& target, const void* data, size_t size) {
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (size_t done = 0; ok && done < size;) {
        DWORD written = 0;
        ok = WriteFile(h, static_cast<const char*>(data) + done, static_cast<DWORD>(std::min<size_t>(size - done, 64u << 20)),
                       &written, nullptr) && written;
        done += written;
    }
    ok = ok && FlushFileBuffers(h);
    if (ok) {
        const size_t name_bytes = target.size() * sizeof(wchar_t);
        std::vector<char> buffer(sizeof(FILE_RENAME_INFO) + name_bytes);
        auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        info->ReplaceIfExists = TRUE;
        info->FileNameLength = static_cast<DWORD>(name_bytes);
        std::memcpy(info->FileName, target.data(), name_bytes);
        ok = SetFileInformationByHandle(h, FileRenameInfo, info, static_cast<DWORD>(buffer.size())) != 0;
    }
    CloseHandle(h);
    if (!ok) DeleteFileW(temp.c_str());
    return ok;
}

bool read_file(const std::wstring& path, uint64_t limit, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && static_cast<uint64_t>(size.QuadPart) <= limit;
    if (ok) {
        out.resize(static_cast<size_t>(size.QuadPart));
        size_t done = 0;
        while (ok && done < out.size()) {
            DWORD got = 0;
            ok = ReadFile(h, out.data() + done, static_cast<DWORD>(std::min<size_t>(out.size() - done, 64u << 20)), &got, nullptr) && got;
            done += got;
        }
    }
    CloseHandle(h);
    return ok;
}

void make_directories(const std::wstring& path) {
    // CreateDirectory on each component; existing ones are fine.
    for (size_t at = path.find(L'\\', 3);; at = path.find(L'\\', at + 1)) {
        CreateDirectoryW(path.substr(0, at).c_str(), nullptr);
        if (at == std::wstring::npos) break;
    }
}

void list_directory(const std::wstring& path, const std::function<void(const std::wstring&, bool)>& each) {
    WIN32_FIND_DATAW found{};
    const std::wstring pattern = path + (path.back() == L'\\' ? L"*" : L"\\*");
    HANDLE search = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = found.cFileName;
        if (name != L"." && name != L"..") each(name, (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    } while (FindNextFileW(search, &found));
    FindClose(search);
}

DiskSpace disk_space() {
    ULARGE_INTEGER available{}, total{}, free{};
    GetDiskFreeSpaceExW(nullptr, &available, &total, &free);
    return {total.QuadPart, free.QuadPart, available.QuadPart};
}

std::wstring full_path(const std::wstring& path) {
    wchar_t full[MAX_PATH * 4];
    const DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(full)), full, nullptr);
    return n && n < std::size(full) ? std::wstring(full, n) : path;
}

std::wstring temporary_directory() {
    wchar_t dir[MAX_PATH + 1]{};
    GetTempPathW(MAX_PATH + 1, dir);
    return dir;
}

std::FILE* open_stdio(const std::wstring& path, const char* mode) {
    return _wfopen(path.c_str(), std::wstring(mode, mode + std::strlen(mode)).c_str());
}

}  // namespace axrb::os
