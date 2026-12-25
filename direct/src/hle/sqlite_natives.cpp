// com.axrb.runtime.SQLiteHost: the database behind android.database.sqlite,
// the SQLite library that is part of the system (winsqlite3.dll on Windows).
//
// Java serialises the calls of one database (SQLiteDatabase's lock), so a
// statement is never used by two threads. A failed call throws the exception
// Android's reference lists for SQLite's result code.

#include "jni_util.h"

#include "../log.h"
#include "../vfs.h"
#include "../files.h"

#include "../platform/host_fs.h"
#include "../platform/os.h"

#ifdef _WIN32
#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include "sqlite_mapping.h"
#define AXRB_SQLITE_CALL SQLITE_APICALL
#else
#include <sqlite3.h>
#define AXRB_SQLITE_CALL
#endif

#include <cstring>

#include <mutex>

namespace axrb::hle {

namespace {

#define AXRB_SQLITE_FUNCTIONS(X)                                                                                       \
    X(open_v2) X(close_v2) X(errmsg) X(errcode) X(extended_errcode) X(errstr) X(prepare16_v2) X(finalize) X(step)      \
    X(reset) X(clear_bindings) X(bind_null) X(bind_int64) X(bind_double) X(bind_text16) X(bind_blob)                   \
    X(bind_parameter_count) X(column_count) X(column_name16) X(column_type) X(column_int64) X(column_double)           \
    X(column_text16) X(column_blob) X(column_bytes) X(column_bytes16) X(changes) X(total_changes)                      \
    X(last_insert_rowid) X(stmt_readonly) X(busy_timeout) X(interrupt) X(create_collation16) X(vfs_find)               \
    X(vfs_register) X(initialize) X(libversion) X(create_function_v2) X(user_data) X(value_text16) X(value_bytes16)    \
    X(result_text16) X(result_null) X(result_error) X(get_autocommit)

#ifdef __APPLE__
constexpr wchar_t kSqliteLibrary[] = L"/usr/lib/libsqlite3.dylib";
#elif !defined(_WIN32)
constexpr wchar_t kSqliteLibrary[] = L"libsqlite3.so.0";
#endif

struct Library {
#define X(name) decltype(&sqlite3_##name) name = nullptr;
    AXRB_SQLITE_FUNCTIONS(X)
#undef X
    bool ok = false;
};

// Everything SQLite opens by name (a database, one attached to it) goes
// through its file layer's xFullPathname first: that is where an Android path
// becomes the host's path of the same file.
sqlite3_vfs g_vfs;
int(AXRB_SQLITE_CALL* g_full_pathname)(sqlite3_vfs*, const char*, int, char*) = nullptr;

int AXRB_SQLITE_CALL full_pathname(sqlite3_vfs* self, const char* name, int size, char* out) {
    if (name[0] != '/' || Vfs::is_host_path(name)) return g_full_pathname(self, name, size, out);
    Resolved found;
    if (vfs().resolve(Vfs::normalize("/", name), true, found) < 0 || found.kind != Resolved::Host) return SQLITE_CANTOPEN;
    const std::string host = narrow(os::fs_path(found.host).wstring());
    if (size <= 0 || host.size() >= static_cast<size_t>(size)) return SQLITE_CANTOPEN;
    std::memcpy(out, host.c_str(), host.size() + 1);
    return SQLITE_OK;
}

const Library& sqlite() {
    static const Library library = [] {
        Library l;
#ifdef _WIN32
        void* const module = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
        void* const module = os::library_open(kSqliteLibrary);
#endif
        if (!module) {
            LOGE("sqlite", "the system's SQLite library is missing, apps cannot open databases");
            return l;
        }
        l.ok = true;
#define X(fn)                                                                                      \
    l.fn = reinterpret_cast<decltype(l.fn)>(os::library_symbol(module, "sqlite3_" #fn));           \
    if (!l.fn) {                                                                                   \
        LOGE("sqlite", "the system's SQLite library has no sqlite3_" #fn);                         \
        l.ok = false;                                                                              \
    }
        AXRB_SQLITE_FUNCTIONS(X)
#undef X
        if (!l.ok || l.initialize() != SQLITE_OK) {
            l.ok = false;
            return l;
        }
        if (sqlite3_vfs* host = l.vfs_find(nullptr)) {
            g_vfs = *host;
            g_vfs.pNext = nullptr;
            g_vfs.zName = "axrb";
            g_full_pathname = host->xFullPathname;
            g_vfs.xFullPathname = &full_pathname;
#ifdef _WIN32
            map_scattered_reads(g_vfs, *host);
#endif
            l.ok = l.vfs_register(&g_vfs, 0) == SQLITE_OK;
        }
        return l;
    }();
    return library;
}

const char* exception_for(int code) {
    switch (code & 0xff) {
        case SQLITE_IOERR: return "android/database/sqlite/SQLiteDiskIOException";
        case SQLITE_CORRUPT:
        case SQLITE_NOTADB: return "android/database/sqlite/SQLiteDatabaseCorruptException";
        case SQLITE_CONSTRAINT: return "android/database/sqlite/SQLiteConstraintException";
        case SQLITE_ABORT: return "android/database/sqlite/SQLiteAbortException";
        case SQLITE_DONE: return "android/database/sqlite/SQLiteDoneException";
        case SQLITE_FULL: return "android/database/sqlite/SQLiteFullException";
        case SQLITE_MISUSE: return "android/database/sqlite/SQLiteMisuseException";
        case SQLITE_PERM: return "android/database/sqlite/SQLiteAccessPermException";
        case SQLITE_BUSY: return "android/database/sqlite/SQLiteDatabaseLockedException";
        case SQLITE_LOCKED: return "android/database/sqlite/SQLiteTableLockedException";
        case SQLITE_READONLY: return "android/database/sqlite/SQLiteReadOnlyDatabaseException";
        case SQLITE_CANTOPEN: return "android/database/sqlite/SQLiteCantOpenDatabaseException";
        case SQLITE_TOOBIG: return "android/database/sqlite/SQLiteBlobTooBigException";
        case SQLITE_RANGE: return "android/database/sqlite/SQLiteBindOrColumnIndexOutOfRangeException";
        case SQLITE_NOMEM: return "android/database/sqlite/SQLiteOutOfMemoryException";
        case SQLITE_MISMATCH: return "android/database/sqlite/SQLiteDatatypeMismatchException";
        case SQLITE_INTERRUPT: return "android/os/OperationCanceledException";
        default: return "android/database/sqlite/SQLiteException";
    }
}

void throw_code(JNIEnv* env, int code, std::string message) {
    if (env->ExceptionCheck()) return;
    message += " (code " + std::to_string(code) + ")";
    const jclass cls = env->FindClass(exception_for(code));
    if (!cls) return;
    // Through a String, as the message may hold any character of the SQL.
    const jstring text = java_string(env, widen(message));
    const jmethodID make = env->GetMethodID(cls, "<init>", "(Ljava/lang/String;)V");
    if (!make) return;
    if (const auto e = static_cast<jthrowable>(env->NewObject(cls, make, text))) env->Throw(e);
}

void throw_last(JNIEnv* env, sqlite3* db) { throw_code(env, sqlite().extended_errcode(db), sqlite().errmsg(db)); }

sqlite3* database(jlong handle) { return reinterpret_cast<sqlite3*>(handle); }
sqlite3_stmt* statement(jlong handle) { return reinterpret_cast<sqlite3_stmt*>(handle); }

int AXRB_SQLITE_CALL collate(void*, int a_bytes, const void* a, int b_bytes, const void* b) {
    return os::compare_text(static_cast<const char16_t*>(a), static_cast<size_t>(a_bytes / 2), static_cast<const char16_t*>(b),
                            static_cast<size_t>(b_bytes / 2));
}

jlong JNICALL open(JNIEnv* env, jclass, jstring path, jboolean writable, jboolean create) {
    if (!sqlite().ok) {
        throw_code(env, SQLITE_CANTOPEN, "no SQLite library");
        return 0;
    }
    const int flags = (writable ? SQLITE_OPEN_READWRITE : SQLITE_OPEN_READONLY) | (writable && create ? SQLITE_OPEN_CREATE : 0) |
                      SQLITE_OPEN_FULLMUTEX;
    sqlite3* db = nullptr;
    const std::string name = utf8(env, path);
    const int code = sqlite().open_v2(name.c_str(), &db, flags, "axrb");
    if (code != SQLITE_OK) {
        throw_code(env, code, std::string(db ? sqlite().errmsg(db) : sqlite().errstr(code)) + ": could not open database " + name);
        if (db) sqlite().close_v2(db);
        return 0;
    }
    sqlite().busy_timeout(db, 2500);
    // Android's own two collations.
    sqlite().create_collation16(db, u"LOCALIZED", SQLITE_UTF16LE, nullptr, &collate);
    sqlite().create_collation16(db, u"UNICODE", SQLITE_UTF16LE, nullptr, &collate);
    return reinterpret_cast<jlong>(db);
}

void JNICALL close(JNIEnv*, jclass, jlong db) { sqlite().close_v2(database(db)); }

jlong JNICALL prepare(JNIEnv* env, jclass, jlong db, jstring sql) {
    const jsize length = env->GetStringLength(sql);
    const jchar* text = env->GetStringChars(sql, nullptr);
    sqlite3_stmt* made = nullptr;
    const int code = sqlite().prepare16_v2(database(db), text, length * 2, &made, nullptr);
    env->ReleaseStringChars(sql, text);
    if (code != SQLITE_OK) {
        throw_code(env, sqlite().extended_errcode(database(db)),
                   std::string(sqlite().errmsg(database(db))) + ", while compiling: " + utf8(env, sql));
    }
    return reinterpret_cast<jlong>(made);
}

void JNICALL finalize(JNIEnv*, jclass, jlong st) { sqlite().finalize(statement(st)); }

// Whether there is a row to read.
jboolean JNICALL step(JNIEnv* env, jclass, jlong db, jlong st) {
    const int code = sqlite().step(statement(st));
    if (code == SQLITE_ROW) return JNI_TRUE;
    if (code != SQLITE_DONE) throw_last(env, database(db));
    return JNI_FALSE;
}

void JNICALL reset(JNIEnv*, jclass, jlong st) {
    sqlite().reset(statement(st));
    sqlite().clear_bindings(statement(st));
}

jint JNICALL parameters(JNIEnv*, jclass, jlong st) { return st ? sqlite().bind_parameter_count(statement(st)) : 0; }
jboolean JNICALL read_only(JNIEnv*, jclass, jlong st) { return st && sqlite().stmt_readonly(statement(st)) ? JNI_TRUE : JNI_FALSE; }

void check_bind(JNIEnv* env, jlong db, int code) {
    if (code != SQLITE_OK) throw_last(env, database(db));
}
void JNICALL bind_long(JNIEnv* env, jclass, jlong db, jlong st, jint index, jlong value) {
    check_bind(env, db, sqlite().bind_int64(statement(st), index, value));
}
void JNICALL bind_double(JNIEnv* env, jclass, jlong db, jlong st, jint index, jdouble value) {
    check_bind(env, db, sqlite().bind_double(statement(st), index, value));
}
void JNICALL bind_string(JNIEnv* env, jclass, jlong db, jlong st, jint index, jstring value) {
    const jsize length = env->GetStringLength(value);
    const jchar* text = env->GetStringChars(value, nullptr);
    check_bind(env, db, sqlite().bind_text16(statement(st), index, text, length * 2, SQLITE_TRANSIENT));
    env->ReleaseStringChars(value, text);
}
void JNICALL bind_blob(JNIEnv* env, jclass, jlong db, jlong st, jint index, jbyteArray value) {
    const jsize length = env->GetArrayLength(value);
    jbyte* bytes = env->GetByteArrayElements(value, nullptr);
    check_bind(env, db, sqlite().bind_blob(statement(st), index, length ? static_cast<const void*>(bytes) : "", length, SQLITE_TRANSIENT));
    env->ReleaseByteArrayElements(value, bytes, JNI_ABORT);
}

jobjectArray JNICALL column_names(JNIEnv* env, jclass, jlong st) {
    const int count = st ? sqlite().column_count(statement(st)) : 0;
    const jobjectArray names = env->NewObjectArray(count, env->FindClass("java/lang/String"), nullptr);
    for (int i = 0; names && i < count; ++i) {
        const auto* name = static_cast<const char16_t*>(sqlite().column_name16(statement(st), i));
        const std::u16string_view units = name ? name : u"";
        const jstring text = env->NewString(reinterpret_cast<const jchar*>(units.data()), static_cast<jsize>(units.size()));
        env->SetObjectArrayElement(names, i, text);
        env->DeleteLocalRef(text);
    }
    return names;
}

// Android's Cursor.FIELD_TYPE_*.
jint JNICALL column_type(JNIEnv*, jclass, jlong st, jint column) {
    switch (sqlite().column_type(statement(st), column)) {
        case SQLITE_INTEGER: return 1;
        case SQLITE_FLOAT: return 2;
        case SQLITE_TEXT: return 3;
        case SQLITE_BLOB: return 4;
        default: return 0;
    }
}
jlong JNICALL column_long(JNIEnv*, jclass, jlong st, jint column) { return sqlite().column_int64(statement(st), column); }
jdouble JNICALL column_double(JNIEnv*, jclass, jlong st, jint column) { return sqlite().column_double(statement(st), column); }
jstring JNICALL column_string(JNIEnv* env, jclass, jlong st, jint column) {
    const auto* text = static_cast<const jchar*>(sqlite().column_text16(statement(st), column));
    return text ? env->NewString(text, sqlite().column_bytes16(statement(st), column) / 2) : nullptr;
}
jbyteArray JNICALL column_blob(JNIEnv* env, jclass, jlong st, jint column) {
    const auto* bytes = static_cast<const jbyte*>(sqlite().column_blob(statement(st), column));
    const int length = sqlite().column_bytes(statement(st), column);
    const jbyteArray out = env->NewByteArray(length);
    if (out && length) env->SetByteArrayRegion(out, 0, length, bytes);
    return out;
}

jlong JNICALL changes(JNIEnv*, jclass, jlong db) { return sqlite().changes(database(db)); }
jlong JNICALL total_changes(JNIEnv*, jclass, jlong db) { return sqlite().total_changes(database(db)); }
jlong JNICALL last_insert(JNIEnv*, jclass, jlong db) { return sqlite().last_insert_rowid(database(db)); }
jboolean JNICALL autocommit(JNIEnv*, jclass, jlong db) { return sqlite().get_autocommit(database(db)) ? JNI_TRUE : JNI_FALSE; }
void JNICALL interrupt(JNIEnv*, jclass, jlong db) { sqlite().interrupt(database(db)); }

// A function of the app's (setCustomScalarFunction): a UnaryOperator<String>.
JavaVM* g_vm = nullptr;
JNIEnv* this_env() {
    JNIEnv* env = nullptr;
    g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    return env;
}
void AXRB_SQLITE_CALL call_scalar(sqlite3_context* context, int count, sqlite3_value** values) {
    JNIEnv* env = this_env();
    if (!env || count != 1) return sqlite().result_error(context, "expected one argument", -1);
    const auto* text = static_cast<const jchar*>(sqlite().value_text16(values[0]));
    const jstring in = text ? env->NewString(text, sqlite().value_bytes16(values[0]) / 2) : nullptr;
    const jclass cls = env->FindClass("java/util/function/Function");
    const auto out = static_cast<jstring>(env->CallObjectMethod(static_cast<jobject>(sqlite().user_data(context)),
                                                                env->GetMethodID(cls, "apply", "(Ljava/lang/Object;)Ljava/lang/Object;"), in));
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
        sqlite().result_error(context, "the app's function threw", -1);
    } else if (!out) {
        sqlite().result_null(context);
    } else {
        const jchar* chars = env->GetStringChars(out, nullptr);
        sqlite().result_text16(context, chars, env->GetStringLength(out) * 2, SQLITE_TRANSIENT);
        env->ReleaseStringChars(out, chars);
    }
    env->DeleteLocalRef(in);
    env->DeleteLocalRef(out);
    env->DeleteLocalRef(cls);
}
void AXRB_SQLITE_CALL free_function(void* function) {
    if (JNIEnv* env = this_env()) env->DeleteGlobalRef(static_cast<jobject>(function));
}
void JNICALL scalar_function(JNIEnv* env, jclass, jlong db, jstring name, jobject function) {
    env->GetJavaVM(&g_vm);
    check_bind(env, db, sqlite().create_function_v2(database(db), utf8(env, name).c_str(), 1, SQLITE_UTF16LE, env->NewGlobalRef(function),
                                                    &call_scalar, nullptr, nullptr, &free_function));
}

}  // namespace

bool register_sqlite_natives(JNIEnv* env) {
    const char* host = "com/axrb/runtime/SQLiteHost";
    const Native natives[] = {
        {host, "open", "(Ljava/lang/String;ZZ)J", (void*)&open},
        {host, "close", "(J)V", (void*)&close},
        {host, "prepare", "(JLjava/lang/String;)J", (void*)&prepare},
        {host, "finalizeStatement", "(J)V", (void*)&finalize},
        {host, "step", "(JJ)Z", (void*)&step},
        {host, "reset", "(J)V", (void*)&reset},
        {host, "parameters", "(J)I", (void*)&parameters},
        {host, "readOnly", "(J)Z", (void*)&read_only},
        {host, "bindLong", "(JJIJ)V", (void*)&bind_long},
        {host, "bindDouble", "(JJID)V", (void*)&bind_double},
        {host, "bindString", "(JJILjava/lang/String;)V", (void*)&bind_string},
        {host, "bindBlob", "(JJI[B)V", (void*)&bind_blob},
        {host, "columnNames", "(J)[Ljava/lang/String;", (void*)&column_names},
        {host, "columnType", "(JI)I", (void*)&column_type},
        {host, "columnLong", "(JI)J", (void*)&column_long},
        {host, "columnDouble", "(JI)D", (void*)&column_double},
        {host, "columnString", "(JI)Ljava/lang/String;", (void*)&column_string},
        {host, "columnBlob", "(JI)[B", (void*)&column_blob},
        {host, "changes", "(J)J", (void*)&changes},
        {host, "totalChanges", "(J)J", (void*)&total_changes},
        {host, "lastInsert", "(J)J", (void*)&last_insert},
        {host, "autocommit", "(J)Z", (void*)&autocommit},
        {host, "interrupt", "(J)V", (void*)&interrupt},
        {host, "scalarFunction", "(JLjava/lang/String;Ljava/util/function/Function;)V", (void*)&scalar_function},
    };
    return register_natives(env, natives, std::size(natives));
}

}  // namespace axrb::hle
