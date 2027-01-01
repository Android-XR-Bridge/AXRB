package com.axrb.runtime;

import java.util.function.Function;

/** The SQLite library behind android.database.sqlite (src/hle/sqlite_natives.cpp). Handles are native pointers. */
public final class SQLiteHost {
    private SQLiteHost() {}

    public static native long open(String path, boolean writable, boolean create);

    public static native void close(long db);

    /** The first statement of `sql`, 0 when it holds none. */
    public static native long prepare(long db, String sql);

    public static native void finalizeStatement(long statement);

    /** Whether there is a row to read. */
    public static native boolean step(long db, long statement);

    /** Back to the start, with nothing bound. */
    public static native void reset(long statement);

    public static native int parameters(long statement);

    public static native boolean readOnly(long statement);

    public static native void bindLong(long db, long statement, int index, long value);

    public static native void bindDouble(long db, long statement, int index, double value);

    public static native void bindString(long db, long statement, int index, String value);

    public static native void bindBlob(long db, long statement, int index, byte[] value);

    public static native String[] columnNames(long statement);

    /** One of Cursor.FIELD_TYPE_*. */
    public static native int columnType(long statement, int column);

    public static native long columnLong(long statement, int column);

    public static native double columnDouble(long statement, int column);

    public static native String columnString(long statement, int column);

    public static native byte[] columnBlob(long statement, int column);

    public static native long changes(long db);

    public static native long totalChanges(long db);

    public static native long lastInsert(long db);

    public static native boolean autocommit(long db);

    public static native void interrupt(long db);

    public static native void scalarFunction(long db, String name, Function<String, String> function);
}
