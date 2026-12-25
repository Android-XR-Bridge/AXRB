#include <windows.h>

#include "sqlite_mapping.h"

#include <cstring>

namespace axrb::hle {

namespace {

// Mapping a file and touching its pages anew is not worth it for less.
constexpr int kJumpsBefore = 64;

sqlite3_vfs* g_host = nullptr;

// An open database: behind the host's part of its sqlite3_file. SQLite calls
// the methods of one file under the lock of its connection.
struct Database {
    const sqlite3_io_methods* host;
    sqlite3_io_methods methods;
    sqlite3_int64 next;  // where the last read ended
    int jumps;           // reads of this transaction that began elsewhere
    const char* view;
    sqlite3_int64 size;  // of the view; 0: there is none
};

int database_offset() { return (g_host->szOsFile + 7) & ~7; }
Database& database(sqlite3_file* file) { return *reinterpret_cast<Database*>(reinterpret_cast<char*>(file) + database_offset()); }

void map(sqlite3_file* file, Database& d) {
    HANDLE handle = nullptr;
    LARGE_INTEGER size;
    if (d.host->xFileControl(file, SQLITE_FCNTL_WIN32_GET_HANDLE, &handle) != SQLITE_OK || !GetFileSizeEx(handle, &size)) return;
    // What is written over a network need not appear in a mapping.
    FILE_REMOTE_PROTOCOL_INFO remote;
    if (GetFileInformationByHandleEx(handle, FileRemoteProtocolInfo, &remote, sizeof remote)) return;
    const HANDLE section = CreateFileMappingW(handle, nullptr, PAGE_READONLY, size.HighPart, size.LowPart, nullptr);
    if (!section) return;
    d.view = static_cast<const char*>(MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0));
    if (d.view) d.size = size.QuadPart;
    CloseHandle(section);
}

void end_transaction(Database& d) {
    if (d.view) UnmapViewOfFile(d.view);
    d.view = nullptr;
    d.size = 0;
    d.jumps = 0;
}

// False when the disk does not deliver.
bool copy(void* to, const char* from, int bytes) {
    __try {
        std::memcpy(to, from, static_cast<size_t>(bytes));
        return true;
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

int SQLITE_APICALL read(sqlite3_file* file, void* to, int bytes, sqlite3_int64 at) {
    Database& d = database(file);
    // Windows reads ahead for one read after the other.
    if (at != d.next) {
        if (d.jumps < kJumpsBefore && ++d.jumps == kJumpsBefore) map(file, d);
        if (at + bytes <= d.size && copy(to, d.view + at, bytes)) {
            d.next = at + bytes;
            return SQLITE_OK;
        }
    }
    d.next = at + bytes;
    return d.host->xRead(file, to, bytes, at);  // and says what is wrong with the disk
}

// SQLite takes it for done when the file stays as it is because it is mapped.
int SQLITE_APICALL truncate(sqlite3_file* file, sqlite3_int64 size) {
    end_transaction(database(file));
    return database(file).host->xTruncate(file, size);
}

int SQLITE_APICALL unlock(sqlite3_file* file, int level) {
    if (level == SQLITE_LOCK_NONE) end_transaction(database(file));
    return database(file).host->xUnlock(file, level);
}

// With a write-ahead log the file itself stays locked, and a transaction ends
// with the lock of its place in the log.
int SQLITE_APICALL shm_lock(sqlite3_file* file, int offset, int count, int flags) {
    if (flags == (SQLITE_SHM_UNLOCK | SQLITE_SHM_SHARED)) end_transaction(database(file));
    return database(file).host->xShmLock(file, offset, count, flags);
}

int SQLITE_APICALL close(sqlite3_file* file) {
    end_transaction(database(file));
    return database(file).host->xClose(file);
}

int SQLITE_APICALL open(sqlite3_vfs* vfs, const char* name, sqlite3_file* file, int flags, int* out_flags) {
    const int code = g_host->xOpen(vfs, name, file, flags, out_flags);
    if (code != SQLITE_OK || !(flags & SQLITE_OPEN_MAIN_DB)) return code;
    Database& d = database(file);
    d = {file->pMethods, *file->pMethods};
    d.methods.xClose = &close;
    d.methods.xRead = &read;
    d.methods.xTruncate = &truncate;
    d.methods.xUnlock = &unlock;
    if (d.methods.iVersion >= 2) d.methods.xShmLock = &shm_lock;
    file->pMethods = &d.methods;
    return code;
}

}  // namespace

void map_scattered_reads(sqlite3_vfs& vfs, sqlite3_vfs& host) {
    g_host = &host;
    vfs.szOsFile = database_offset() + static_cast<int>(sizeof(Database));
    vfs.xOpen = &open;
}

}  // namespace axrb::hle
