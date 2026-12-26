// dir_watch.h on Windows: ReadDirectoryChangesExW for the directory and all
// below it. One handle at the top because a handle on a directory keeps those
// above it from being renamed.
//
// NTFS tells of a new, removed or renamed file when the call returns that did
// it, of written data when the file is closed (or flushed), and nothing of a
// file that is opened, read, or closed unchanged.

#include "dir_watch.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <thread>

namespace axrb::os {

namespace {

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD kWhat = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES |
                        FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;

// Windows 10 1709 and later.
using ReadChanges = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, BOOL, DWORD, LPDWORD, LPOVERLAPPED, LPOVERLAPPED_COMPLETION_ROUTINE,
                                  READ_DIRECTORY_NOTIFY_INFORMATION_CLASS);
ReadChanges read_changes() {
    static const auto function =
        reinterpret_cast<ReadChanges>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ReadDirectoryChangesExW"));
    return function;
}

class WindowsWatch : public DirectoryWatch {
public:
    WindowsWatch(HANDLE directory, std::wstring path)
        : directory_(directory), path_(std::move(path)), buffer_(kBuffer / sizeof(uint64_t)) {
        // Not the name of the last one, which Windows may still be deleting.
        static std::atomic<int> count{0};
        mark_name_ = L"axrb-watch-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++count);
        request_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        marker_ = CreateFileW((path_ + mark_name_).c_str(), FILE_WRITE_ATTRIBUTES | DELETE, kShareAll, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    }
    ~WindowsWatch() override {
        if (asked()) {
            CancelIoEx(directory_, &request_);
            DWORD bytes = 0;
            GetOverlappedResult(directory_, &request_, &bytes, TRUE);
        }
        ending_ = true;
        SetEvent(ask_);
        asker_.join();
        CloseHandle(directory_);
        CloseHandle(marker_);
        for (HANDLE event : {request_.hEvent, woken_, ask_, done_}) CloseHandle(event);
    }

    bool start() {
        if (marker_ == INVALID_HANDLE_VALUE) return false;
        ask();
        return asked();
    }

    bool take(std::vector<DirectoryChange>& changes, bool all) override {
        bool complete = true;
        first_mark_ = mark_ + 1;
        marked_ = !all || !mark();
        const uint64_t end = GetTickCount64() + kLongestWait;
        for (int batches = 0; asked() || (ask(), asked());) {
            DWORD bytes = 0;
            if (GetOverlappedResultEx(directory_, &request_, &bytes, marked_ ? 0 : kMarkWait, FALSE)) {
                asked_ = false;
                if (bytes) read(changes);
                else complete = false;  // more than the buffer holds
                if (marked_) {
                    ask();  // what others go on to do is for the next time
                    return complete;
                }
                // What was there at the mark is one batch, and what came while
                // that waited another.
                if (bytes && ++batches < 2) continue;
            } else {
                const DWORD error = GetLastError();
                if (error == ERROR_IO_INCOMPLETE) return complete;
                if (error == WAIT_TIMEOUT) {
                    if (GetTickCount64() >= end) {
                        ++late_;
                        return complete;
                    }
                } else {
                    asked_ = false;
                    if (error != ERROR_NOTIFY_ENUM_DIR) break;
                    complete = false;
                }
            }
            // NTFS tells of almost every mark; of the next one, then.
            if (!marked_) marked_ = !mark();
        }
        // The directory is gone, and nothing happens in it any more.
        return complete;
    }

    void wait(int milliseconds) override {
        const HANDLE events[] = {woken_, request_.hEvent};
        WaitForMultipleObjects(2, events, FALSE, milliseconds < 0 ? INFINITE : static_cast<DWORD>(milliseconds));
    }
    void wake() override { SetEvent(woken_); }

private:
    static constexpr DWORD kBuffer = 256 * 1024, kMarkWait = 10, kLongestWait = 1000;

    // Windows cancels a request when the thread that made it ends, and with it
    // what happens in that moment. So one thread makes them all.
    void ask() {
        ResetEvent(request_.hEvent);
        asking_ = true;
        SetEvent(ask_);
    }
    // Whether there is a request.
    bool asked() {
        if (asking_) WaitForSingleObject(done_, INFINITE);
        asking_ = false;
        return asked_;
    }
    void answer() {
        while (WaitForSingleObject(ask_, INFINITE) == WAIT_OBJECT_0 && !ending_) {
            asked_ = read_changes()(directory_, buffer_.data(), kBuffer, TRUE, kWhat, nullptr, &request_, nullptr,
                                    ReadDirectoryNotifyExtendedInformation) != FALSE;
            SetEvent(done_);
        }
    }

    // Records come in the order of the changes, but a moment after them. A
    // change of our own shows when all before it are there. (To cancel the
    // request shows it too, and now and then loses what happens meanwhile.)
    bool mark() {
        if (late_ >= 3) return false;  // this file system does not tell
        FILE_BASIC_INFO info{};
        info.LastWriteTime.QuadPart = ++mark_;
        return SetFileInformationByHandle(marker_, FileBasicInfo, &info, sizeof info) != FALSE;
    }

    void read(std::vector<DirectoryChange>& changes) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(buffer_.data());
        for (DWORD next = 1; next; bytes += next) {
            const auto& r = *reinterpret_cast<const FILE_NOTIFY_EXTENDED_INFORMATION*>(bytes);
            next = r.NextEntryOffset;
            std::wstring name(r.FileName, r.FileNameLength / sizeof(wchar_t));
            if (name == mark_name_) {
                marked_ = marked_ || (r.LastModificationTime.QuadPart >= first_mark_ && r.LastModificationTime.QuadPart <= mark_);
                continue;
            }
            DirectoryChange change{DirectoryChange::kModified,
                                   path_ + name,
                                   (r.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                                   false,
                                   false,
                                   static_cast<uint64_t>(r.FileId.QuadPart),
                                   static_cast<uint64_t>(r.LastModificationTime.QuadPart) * 31 + static_cast<uint64_t>(r.FileSize.QuadPart)};
            switch (r.Action) {
                case FILE_ACTION_ADDED:
                    change.kind = DirectoryChange::kAdded;
                    change.moved_here = r.FileSize.QuadPart != 0;  // a new one is empty
                    break;
                case FILE_ACTION_REMOVED: change.kind = DirectoryChange::kRemoved; break;
                case FILE_ACTION_RENAMED_OLD_NAME: change.kind = DirectoryChange::kRenamedFrom; break;
                case FILE_ACTION_RENAMED_NEW_NAME: change.kind = DirectoryChange::kRenamedTo; break;
                default: change.attributes_only = r.LastModificationTime.QuadPart != r.LastChangeTime.QuadPart; break;
            }
            // Of a directory, "modified" says that something in it changed, which has a record of its own.
            if (change.kind != DirectoryChange::kModified || !change.directory) changes.push_back(std::move(change));
        }
    }

    HANDLE directory_;
    std::wstring path_, mark_name_;
    std::vector<uint64_t> buffer_;
    OVERLAPPED request_{};
    bool asked_ = false, asking_ = false, ending_ = false;
    HANDLE woken_ = CreateEventW(nullptr, FALSE, FALSE, nullptr), ask_ = CreateEventW(nullptr, FALSE, FALSE, nullptr),
           done_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE marker_;
    int64_t mark_ = 0x01D0000000000000;  // a time, another for each mark
    int64_t first_mark_ = 0;               // of this take(): it or a later one shows
    bool marked_ = true;
    int late_ = 0;
    std::thread asker_{[this] { answer(); }};  // last: it uses the others
};

}  // namespace

bool DirectoryWatch::supported() { return read_changes() != nullptr; }

std::unique_ptr<DirectoryWatch> DirectoryWatch::open(const std::wstring& directory) {
    std::wstring path = directory;
    if (path.empty() || path.back() != L'\\') path += L'\\';
    const HANDLE handle = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY, kShareAll, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return nullptr;
    auto watch = std::make_unique<WindowsWatch>(handle, std::move(path));
    if (!watch->start()) return nullptr;
    return watch;
}

std::wstring path_key(const std::wstring& path) {
    std::wstring key = path;
    CharUpperBuffW(key.data(), static_cast<DWORD>(key.size()));
    return key;
}

bool file_in_use(const std::wstring& path) {
    // The right to keep a file to ourselves is refused if it is open elsewhere.
    // READ_CONTROL because it takes no part in sharing: whoever opens the file
    // meanwhile, also for himself alone, can do so. (FILE_READ_ATTRIBUTES would
    // not do: with that the right is always granted.)
    const HANDLE file = CreateFileW(path.c_str(), READ_CONTROL, kShareAll, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    REQUEST_OPLOCK_INPUT_BUFFER in{REQUEST_OPLOCK_CURRENT_VERSION, sizeof in,
                                   OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_HANDLE | OPLOCK_LEVEL_CACHE_WRITE, REQUEST_OPLOCK_INPUT_FLAG_REQUEST};
    REQUEST_OPLOCK_OUTPUT_BUFFER out{REQUEST_OPLOCK_CURRENT_VERSION, sizeof out};
    OVERLAPPED request{};
    request.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD bytes = 0;
    const BOOL done = DeviceIoControl(file, FSCTL_REQUEST_OPLOCK, &in, sizeof in, &out, sizeof out, &bytes, &request);
    const DWORD error = done ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);  // ends the request, not before the file is closed
    if (error == ERROR_IO_PENDING) WaitForSingleObject(request.hEvent, INFINITE);
    CloseHandle(request.hEvent);
    return error == ERROR_OPLOCK_NOT_GRANTED;
}

}  // namespace axrb::os
