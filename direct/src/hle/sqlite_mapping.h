#pragma once
// Reads of a database that jump around its file, from a mapping of it.
//
// SQLite reads a page that is not in its cache (2 MB) with a ReadFile of 4 KB.
// A query that finds the rows of a large table through an index does that for
// nearly every row, and most of its time goes there. Copying the page out of a
// mapping takes a fraction of it.
//
// SQLite can use a mapping itself (PRAGMA mmap_size), but keeps it for as long
// as the database is open, and on Windows nobody can shorten a mapped file:
// with a second connection a VACUUM leaves the file as large as it was, and a
// backup cannot be written over it. An error of the disk would be an exception
// in the middle of SQLite instead of an error code. So this maps the file only
// when a transaction has jumped often enough, unmaps it when the transaction
// ends, and gives SQLite copies.
//
// Windows only: elsewhere a mapped file can be shortened, and a read past its
// new end is an exception too.

#include <winsqlite/winsqlite3.h>

namespace axrb::hle {

// Makes `vfs`, a copy of `host`, read databases this way. Once per process.
void map_scattered_reads(sqlite3_vfs& vfs, sqlite3_vfs& host);

}  // namespace axrb::hle
