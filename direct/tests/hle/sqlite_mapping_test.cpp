// Scattered reads of databases from a mapping (src/hle/sqlite_mapping.cpp), with
// the system's SQLite on real files: that a file is mapped while such a query
// runs and not after it, and that a disk error stays an error code. Under it is
// a file layer that counts and, when told to, fails as a disk does.
#include "hle/sqlite_mapping.h"

#include <windows.h>

#include <psapi.h>

#include <cstdio>
#include <string>

using namespace axrb::hle;

namespace {

int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            ++failures; \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
            std::fflush(stdout); \
        } \
    } while (0)

sqlite3_vfs* g_system = nullptr;
sqlite3_vfs g_disk;    // the system's, counting and failing
sqlite3_vfs g_mapped;  // what is tested, on top of g_disk
const sqlite3_io_methods* g_system_methods = nullptr;
sqlite3_io_methods g_disk_methods;

int g_reads = 0;             // that came to the disk
sqlite3_int64 g_broken = 0;  // where the unreadable part of the files begins; 0: nowhere

int SQLITE_APICALL disk_read(sqlite3_file* file, void* to, int bytes, sqlite3_int64 at) {
    ++g_reads;
    return g_broken && at >= g_broken ? SQLITE_IOERR_READ : g_system_methods->xRead(file, to, bytes, at);
}

int SQLITE_APICALL disk_open(sqlite3_vfs* vfs, const char* name, sqlite3_file* file, int flags, int* out) {
    const int code = g_system->xOpen(vfs, name, file, flags, out);
    if (code == SQLITE_OK && (flags & SQLITE_OPEN_MAIN_DB)) {
        g_system_methods = file->pMethods;
        g_disk_methods = *g_system_methods;
        g_disk_methods.xRead = &disk_read;
        file->pMethods = &g_disk_methods;
    }
    return code;
}

// The mapping of the file with this name in this process, if there is one.
MEMORY_BASIC_INFORMATION mapping_of(const std::string& path) {
    const std::string name = path.substr(path.rfind('\\'));
    MEMORY_BASIC_INFORMATION info{};
    for (char* at = nullptr; VirtualQuery(at, &info, sizeof info); at = static_cast<char*>(info.BaseAddress) + info.RegionSize) {
        char mapped[MAX_PATH] = "";
        if (info.Type != MEM_MAPPED || !GetMappedFileNameA(GetCurrentProcess(), info.BaseAddress, mapped, MAX_PATH)) continue;
        if (std::string(mapped).ends_with(name)) return info;
    }
    return {};
}
bool is_mapped(const std::string& path) { return mapping_of(path).BaseAddress != nullptr; }

// What reading from a mapping raises when the disk does not deliver, for memory
// that may not be read.
MEMORY_BASIC_INFORMATION g_unreadable{};
int g_errors = 0;
LONG CALLBACK fail_like_a_disk(EXCEPTION_POINTERS* info) {
    EXCEPTION_RECORD* r = info->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->ExceptionInformation[1] - reinterpret_cast<ULONG_PTR>(g_unreadable.BaseAddress) < g_unreadable.RegionSize) {
        r->ExceptionCode = static_cast<DWORD>(EXCEPTION_IN_PAGE_ERROR);
        ++g_errors;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int first_column(void* out, int, char** values, char**) {
    if (out) *static_cast<std::string*>(out) = values[0] ? values[0] : "NULL";
    return 0;
}

// The first column of the last row, or "error" and SQLite's code.
std::string run(sqlite3* db, const char* sql) {
    std::string out;
    const int code = sqlite3_exec(db, sql, &first_column, &out, nullptr);
    return code == SQLITE_OK ? out : "error " + std::to_string(sqlite3_extended_errcode(db));
}

sqlite3* open(const std::string& path) {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, "mapped") == SQLITE_OK);
    return db;
}

long long size_of(const std::string& path) {
    const HANDLE file = CreateFileA(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    CloseHandle(file);
    return size.QuadPart;
}

constexpr char kAll[] = "SELECT count(*) || ' ' || sum(length(body)) FROM (SELECT * FROM m ORDER BY date)";
constexpr char kEveryRow[] = "20000 10000000";

// 20000 rows of 500 bytes, about 12 MB; by date they are far apart.
void make(const std::string& path, const char* journal) {
    sqlite3* db = open(path);
    run(db, "PRAGMA auto_vacuum=INCREMENTAL");
    run(db, (std::string("PRAGMA journal_mode=") + journal).c_str());
    run(db, "PRAGMA synchronous=OFF");
    CHECK(run(db, "CREATE TABLE other (x); CREATE TABLE m (_id INTEGER PRIMARY KEY, date INTEGER, body TEXT);"
                  "WITH RECURSIVE n(x) AS (SELECT 0 UNION ALL SELECT x + 1 FROM n WHERE x < 19999)"
                  "INSERT INTO m SELECT x, x * 7919 % 20000, printf('%0500d', x) FROM n; CREATE INDEX m_date ON m(date)") == "");
    sqlite3_close(db);
}

void mapped_only_while_reading(const std::string& path) {
    sqlite3* db = open(path);
    run(db, "PRAGMA cache_size=20");
    g_reads = 0;
    CHECK(run(db, "SELECT count(*) || ' ' || max(length(body)) FROM (SELECT * FROM m ORDER BY date LIMIT 20)") == "20 500");
    CHECK(g_reads > 10);
    g_reads = 0;
    CHECK(run(db, kAll) == kEveryRow);
    CHECK(g_reads < 1000);  // of 20000 or so
    CHECK(!is_mapped(path));
    g_reads = 0;
    CHECK(run(db, "SELECT count(*) || ' ' || sum(length(body)) FROM m") == kEveryRow);
    CHECK(g_reads > 2000);  // one after the other

    sqlite3_stmt* rows = nullptr;
    CHECK(sqlite3_prepare_v2(db, "SELECT body FROM m ORDER BY date", -1, &rows, nullptr) == SQLITE_OK);
    for (int i = 0; i < 20; ++i) CHECK(sqlite3_step(rows) == SQLITE_ROW);
    CHECK(!is_mapped(path));  // not worth it
    for (int i = 0; i < 5000; ++i) CHECK(sqlite3_step(rows) == SQLITE_ROW);
    CHECK(is_mapped(path));
    sqlite3_finalize(rows);
    CHECK(!is_mapped(path));

    // A transaction keeps it.
    CHECK(run(db, "BEGIN") == "");
    CHECK(run(db, kAll) == kEveryRow);
    CHECK(is_mapped(path));
    CHECK(run(db, "UPDATE m SET body = 'new' WHERE _id % 1000 = 7") == "");
    CHECK(run(db, "SELECT count(*) || ' ' || sum(length(body)) FROM (SELECT * FROM m ORDER BY date)") == "20000 9990060");
    CHECK(run(db, "ROLLBACK") == "");
    CHECK(!is_mapped(path));
    CHECK(run(db, kAll) == kEveryRow);

    // SQLite's own mapping, asked for by the app, goes on as before.
    run(db, "PRAGMA mmap_size=268435456");
    CHECK(run(db, kAll) == kEveryRow);
    CHECK(is_mapped(path));
    run(db, "PRAGMA mmap_size=0");
    CHECK(!is_mapped(path));
    sqlite3_close(db);
}

// Another connection has read much and is still open: the file gets smaller
// all the same, also at the end of a transaction that has read much itself.
void shrinks_and_grows(const std::string& path) {
    sqlite3* writer = open(path);
    sqlite3* reader = open(path);
    for (const char* shrink : {"DELETE FROM m WHERE _id >= 2000; VACUUM", "BEGIN; DELETE FROM m WHERE _id >= 2000; PRAGMA incremental_vacuum; COMMIT"}) {
        CHECK(run(reader, kAll) == kEveryRow);
        const long long before = size_of(path);
        if (std::string(shrink).starts_with("BEGIN")) {
            CHECK(run(writer, "BEGIN") == "" && run(writer, kAll) == kEveryRow && is_mapped(path));
            shrink += sizeof "BEGIN;";
        }
        CHECK(!run(writer, shrink).starts_with("error"));
        run(writer, "PRAGMA wal_checkpoint(TRUNCATE)");
        CHECK(size_of(path) < before / 5);
        CHECK(run(reader, kAll) == "2000 1000000");
        CHECK(run(writer, "WITH RECURSIVE n(x) AS (SELECT 2000 UNION ALL SELECT x + 1 FROM n WHERE x < 19999)"
                          "INSERT INTO m SELECT x, x * 7919 % 20000, printf('%0500d', x) FROM n") == "");
        CHECK(run(reader, kAll) == kEveryRow);
        CHECK(run(reader, "PRAGMA integrity_check") == "ok");
    }
    sqlite3_close(writer);
    CHECK(run(reader, "PRAGMA integrity_check") == "ok");
    sqlite3_close(reader);
}

// With a log that is all in the database, a writer gives up its place in the
// log and takes a new one, while a query of the same connection goes on.
void writes_during_a_query(const std::string& path) {
    sqlite3* db = open(path);
    sqlite3_stmt* rows = nullptr;
    CHECK(sqlite3_prepare_v2(db, "SELECT _id, CAST(body AS INTEGER) FROM m ORDER BY date", -1, &rows, nullptr) == SQLITE_OK);
    int right = 0;
    for (int i = 0; i < 20000 && sqlite3_step(rows) == SQLITE_ROW; ++i) {
        right += sqlite3_column_int64(rows, 0) == sqlite3_column_int64(rows, 1);
        if (i % 1000 == 500) CHECK(run(db, "INSERT INTO other VALUES (zeroblob(9000))") == "");
    }
    CHECK(right == 20000);
    CHECK(sqlite3_step(rows) == SQLITE_DONE);
    sqlite3_finalize(rows);
    CHECK(!is_mapped(path));
    CHECK(run(db, "PRAGMA integrity_check") == "ok");
    sqlite3_close(db);
}

// An error of the disk is SQLite's error code, whether a page is copied from
// the mapping or read, and the connection goes on when the disk does.
void disk_errors(const std::string& path) {
    sqlite3* db = open(path);
    run(db, "PRAGMA cache_size=20");
    for (const bool lasting : {false, true}) {
        sqlite3_stmt* rows = nullptr;
        CHECK(sqlite3_prepare_v2(db, "SELECT _id, CAST(body AS INTEGER) FROM m ORDER BY date", -1, &rows, nullptr) == SQLITE_OK);
        for (int i = 0; i < 1000; ++i) CHECK(sqlite3_step(rows) == SQLITE_ROW);
        g_unreadable = mapping_of(path);
        CHECK(g_unreadable.BaseAddress != nullptr);
        DWORD old;
        CHECK(VirtualProtect(g_unreadable.BaseAddress, g_unreadable.RegionSize, PAGE_NOACCESS, &old));
        g_errors = 0;
        if (lasting) g_broken = 1;
        int right = 1000, code;
        while ((code = sqlite3_step(rows)) == SQLITE_ROW) right += sqlite3_column_int64(rows, 0) == sqlite3_column_int64(rows, 1);
        CHECK(g_errors > 0);
        CHECK(lasting ? sqlite3_extended_errcode(db) == SQLITE_IOERR_READ && right < 20000 : code == SQLITE_DONE && right == 20000);
        sqlite3_finalize(rows);
        g_broken = 0;
        g_unreadable = {};
        CHECK(run(db, kAll) == kEveryRow);
    }
    CHECK(run(db, "PRAGMA integrity_check") == "ok");
    CHECK(!is_mapped(path));
    sqlite3_close(db);
}

}  // namespace

int main() {
    AddVectoredExceptionHandler(1, &fail_like_a_disk);
    sqlite3_initialize();
    g_system = sqlite3_vfs_find(nullptr);
    g_disk = *g_system;
    g_disk.xOpen = &disk_open;
    g_mapped = g_disk;
    g_mapped.pNext = nullptr;
    g_mapped.zName = "mapped";
    map_scattered_reads(g_mapped, g_disk);
    CHECK(sqlite3_vfs_register(&g_mapped, 0) == SQLITE_OK);

    char folder[MAX_PATH];
    GetTempPathA(MAX_PATH, folder);
    for (const char* journal : {"TRUNCATE", "WAL"}) {
        const std::string path = std::string(folder) + "axrb-sqlite-mapping-" + std::to_string(GetCurrentProcessId()) + ".db";
        std::printf("journal_mode %s\n", journal);
        make(path, journal);
        mapped_only_while_reading(path);
        writes_during_a_query(path);
        disk_errors(path);
        shrinks_and_grows(path);
        CHECK(DeleteFileA(path.c_str()));
        for (const char* suffix : {"-wal", "-shm", "-journal"}) DeleteFileA((path + suffix).c_str());
    }
    std::printf(failures ? "%d failed\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
