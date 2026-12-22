package android.database;

import android.content.ContentValues;
import android.content.Context;
import android.database.sqlite.SQLiteDatabase;
import android.database.sqlite.SQLiteProgram;
import android.database.sqlite.SQLiteStatement;
import android.os.ParcelFileDescriptor;
import android.text.TextUtils;
import java.io.PrintStream;
import java.text.CollationKey;
import java.text.Collator;
import java.util.Locale;

/** Helpers for databases and cursors. */
public class DatabaseUtils {
    public static final int STATEMENT_SELECT = 1;
    public static final int STATEMENT_UPDATE = 2;
    public static final int STATEMENT_ATTACH = 3;
    public static final int STATEMENT_BEGIN = 4;
    public static final int STATEMENT_COMMIT = 5;
    public static final int STATEMENT_ABORT = 6;
    public static final int STATEMENT_PRAGMA = 7;
    public static final int STATEMENT_DDL = 8;
    public static final int STATEMENT_UNPREPARED = 9;
    public static final int STATEMENT_OTHER = 99;

    /** The kind of a statement by its first word, behind blanks and comments. */
    public static int getSqlStatementType(String sql) {
        int at = 0;
        final int end = sql.length();
        while (at < end) {
            if (Character.isWhitespace(sql.charAt(at)) || sql.charAt(at) == ';') {
                at++;
            } else if (sql.startsWith("--", at)) {
                at = sql.indexOf('\n', at);
                if (at < 0) return STATEMENT_OTHER;
            } else if (sql.startsWith("/*", at)) {
                at = sql.indexOf("*/", at + 2);
                if (at < 0) return STATEMENT_OTHER;
                at += 2;
            } else {
                break;
            }
        }
        if (end - at < 3) return STATEMENT_OTHER;
        switch (sql.substring(at, at + 3).toUpperCase(Locale.ROOT)) {
            case "SEL": return STATEMENT_SELECT;
            case "INS":
            case "UPD":
            case "REP":
            case "DEL": return STATEMENT_UPDATE;
            case "ATT": return STATEMENT_ATTACH;
            case "COM":
            case "END": return STATEMENT_COMMIT;
            case "ROL":
                // Back to a savepoint: the transaction goes on.
                return sql.toUpperCase(Locale.ROOT).contains(" TO ") ? STATEMENT_OTHER : STATEMENT_ABORT;
            case "BEG": return STATEMENT_BEGIN;
            case "PRA": return STATEMENT_PRAGMA;
            case "CRE":
            case "DRO":
            case "ALT": return STATEMENT_DDL;
            case "ANA":
            case "DET": return STATEMENT_UNPREPARED;
            default: return STATEMENT_OTHER;
        }
    }

    public static void bindObjectToProgram(SQLiteProgram prog, int index, Object value) {
        if (value == null) {
            prog.bindNull(index);
        } else if (value instanceof Double || value instanceof Float) {
            prog.bindDouble(index, ((Number) value).doubleValue());
        } else if (value instanceof Number) {
            prog.bindLong(index, ((Number) value).longValue());
        } else if (value instanceof Boolean) {
            prog.bindLong(index, (Boolean) value ? 1 : 0);
        } else if (value instanceof byte[]) {
            prog.bindBlob(index, (byte[]) value);
        } else {
            prog.bindString(index, value.toString());
        }
    }

    public static void appendEscapedSQLString(StringBuilder sb, String sqlString) {
        sb.append('\'').append(sqlString.replace("'", "''")).append('\'');
    }

    public static String sqlEscapeString(String value) {
        final StringBuilder escaped = new StringBuilder();
        appendEscapedSQLString(escaped, value);
        return escaped.toString();
    }

    public static final void appendValueToSql(StringBuilder sql, Object value) {
        if (value == null) {
            sql.append("NULL");
        } else if (value instanceof Boolean) {
            sql.append((Boolean) value ? '1' : '0');
        } else {
            appendEscapedSQLString(sql, value.toString());
        }
    }

    public static String concatenateWhere(String a, String b) {
        if (TextUtils.isEmpty(a)) return b;
        if (TextUtils.isEmpty(b)) return a;
        return "(" + a + ") AND (" + b + ")";
    }

    public static String[] appendSelectionArgs(String[] originalValues, String[] newValues) {
        if (originalValues == null || originalValues.length == 0) return newValues;
        final String[] result = java.util.Arrays.copyOf(originalValues, originalValues.length + newValues.length);
        System.arraycopy(newValues, 0, result, originalValues.length, newValues.length);
        return result;
    }

    private static CollationKey collationKey(String name) {
        final Collator collator = Collator.getInstance();
        collator.setStrength(Collator.PRIMARY);
        return collator.getCollationKey(name);
    }

    public static String getCollationKey(String name) {
        return new String(collationKey(name).toByteArray(), java.nio.charset.StandardCharsets.ISO_8859_1);
    }

    public static String getHexCollationKey(String name) {
        final StringBuilder hex = new StringBuilder();
        for (byte b : collationKey(name).toByteArray()) hex.append(String.format(Locale.ROOT, "%02X", b));
        return hex.toString();
    }

    // --- one value ----------------------------------------------------------------

    public static long longForQuery(SQLiteDatabase db, String query, String[] selectionArgs) {
        try (SQLiteStatement statement = db.compileStatement(query)) {
            return longForQuery(statement, selectionArgs);
        }
    }

    public static long longForQuery(SQLiteStatement prog, String[] selectionArgs) {
        prog.bindAllArgsAsStrings(selectionArgs);
        return prog.simpleQueryForLong();
    }

    public static String stringForQuery(SQLiteDatabase db, String query, String[] selectionArgs) {
        try (SQLiteStatement statement = db.compileStatement(query)) {
            return stringForQuery(statement, selectionArgs);
        }
    }

    public static String stringForQuery(SQLiteStatement prog, String[] selectionArgs) {
        prog.bindAllArgsAsStrings(selectionArgs);
        return prog.simpleQueryForString();
    }

    public static ParcelFileDescriptor blobFileDescriptorForQuery(SQLiteDatabase db, String query, String[] selectionArgs) {
        try (SQLiteStatement statement = db.compileStatement(query)) {
            return blobFileDescriptorForQuery(statement, selectionArgs);
        }
    }

    public static ParcelFileDescriptor blobFileDescriptorForQuery(SQLiteStatement prog, String[] selectionArgs) {
        prog.bindAllArgsAsStrings(selectionArgs);
        return prog.simpleQueryForBlobFileDescriptor();
    }

    public static long queryNumEntries(SQLiteDatabase db, String table) {
        return queryNumEntries(db, table, null, null);
    }

    public static long queryNumEntries(SQLiteDatabase db, String table, String selection) {
        return queryNumEntries(db, table, selection, null);
    }

    public static long queryNumEntries(SQLiteDatabase db, String table, String selection, String[] selectionArgs) {
        return longForQuery(db, "select count(*) from " + table + (TextUtils.isEmpty(selection) ? "" : " where " + selection), selectionArgs);
    }

    public static void createDbFromSqlStatements(Context context, String dbName, int dbVersion, String sqlStatements) {
        try (SQLiteDatabase db = context.openOrCreateDatabase(dbName, 0, null)) {
            for (String statement : TextUtils.split(sqlStatements, ";\n")) {
                if (!TextUtils.isEmpty(statement)) db.execSQL(statement);
            }
            db.setVersion(dbVersion);
        }
    }

    // --- cursors ------------------------------------------------------------------

    static void fillWindow(Cursor cursor, int position, CursorWindow window) {
        if (position < 0 || position >= cursor.getCount()) return;
        final int oldPosition = cursor.getPosition();
        final int columns = cursor.getColumnCount();
        window.clear();
        window.setStartPosition(position);
        window.setNumColumns(columns);
        for (int row = position; cursor.moveToPosition(row); row++) {
            window.allocRow();
            for (int i = 0; i < columns; i++) {
                switch (cursor.getType(i)) {
                    case Cursor.FIELD_TYPE_NULL: window.putNull(row, i); break;
                    case Cursor.FIELD_TYPE_INTEGER: window.putLong(cursor.getLong(i), row, i); break;
                    case Cursor.FIELD_TYPE_FLOAT: window.putDouble(cursor.getDouble(i), row, i); break;
                    case Cursor.FIELD_TYPE_BLOB: window.putBlob(cursor.getBlob(i), row, i); break;
                    default: window.putString(cursor.getString(i), row, i); break;
                }
            }
        }
        cursor.moveToPosition(oldPosition);
    }

    public static void cursorRowToContentValues(Cursor cursor, ContentValues values) {
        final String[] columns = cursor.getColumnNames();
        for (int i = 0; i < columns.length; i++) {
            if (cursor.getType(i) == Cursor.FIELD_TYPE_BLOB) {
                values.put(columns[i], cursor.getBlob(i));
            } else {
                values.put(columns[i], cursor.getString(i));
            }
        }
    }

    public static void cursorStringToContentValues(Cursor cursor, String field, ContentValues values) {
        cursorStringToContentValues(cursor, field, values, field);
    }

    public static void cursorStringToContentValues(Cursor cursor, String field, ContentValues values, String key) {
        values.put(key, cursor.getString(cursor.getColumnIndexOrThrow(field)));
    }

    public static void cursorIntToContentValues(Cursor cursor, String field, ContentValues values) {
        cursorIntToContentValues(cursor, field, values, field);
    }

    public static void cursorIntToContentValues(Cursor cursor, String field, ContentValues values, String key) {
        final int column = cursor.getColumnIndexOrThrow(field);
        values.put(key, cursor.isNull(column) ? null : (Integer) cursor.getInt(column));
    }

    public static void cursorLongToContentValues(Cursor cursor, String field, ContentValues values) {
        cursorLongToContentValues(cursor, field, values, field);
    }

    public static void cursorLongToContentValues(Cursor cursor, String field, ContentValues values, String key) {
        final int column = cursor.getColumnIndexOrThrow(field);
        values.put(key, cursor.isNull(column) ? null : (Long) cursor.getLong(column));
    }

    public static void cursorDoubleToCursorValues(Cursor cursor, String field, ContentValues values) {
        cursorDoubleToContentValues(cursor, field, values, field);
    }

    public static void cursorDoubleToContentValues(Cursor cursor, String field, ContentValues values, String key) {
        final int column = cursor.getColumnIndexOrThrow(field);
        values.put(key, cursor.isNull(column) ? null : (Double) cursor.getDouble(column));
    }

    private static int present(Cursor cursor, String column) {
        final int index = cursor.getColumnIndex(column);
        return index != -1 && !cursor.isNull(index) ? index : -1;
    }

    public static void cursorStringToContentValuesIfPresent(Cursor cursor, ContentValues values, String column) {
        final int index = present(cursor, column);
        if (index != -1) values.put(column, cursor.getString(index));
    }

    public static void cursorLongToContentValuesIfPresent(Cursor cursor, ContentValues values, String column) {
        final int index = present(cursor, column);
        if (index != -1) values.put(column, cursor.getLong(index));
    }

    public static void cursorShortToContentValuesIfPresent(Cursor cursor, ContentValues values, String column) {
        final int index = present(cursor, column);
        if (index != -1) values.put(column, cursor.getShort(index));
    }

    public static void cursorIntToContentValuesIfPresent(Cursor cursor, ContentValues values, String column) {
        final int index = present(cursor, column);
        if (index != -1) values.put(column, cursor.getInt(index));
    }

    public static void cursorFloatToContentValuesIfPresent(Cursor cursor, ContentValues values, String column) {
        final int index = present(cursor, column);
        if (index != -1) values.put(column, cursor.getFloat(index));
    }

    public static void cursorDoubleToContentValuesIfPresent(Cursor cursor, ContentValues values, String column) {
        final int index = present(cursor, column);
        if (index != -1) values.put(column, cursor.getDouble(index));
    }

    public static void dumpCursor(Cursor cursor) {
        dumpCursor(cursor, System.out);
    }

    public static void dumpCursor(Cursor cursor, PrintStream stream) {
        stream.print(dumpCursorToString(cursor));
    }

    public static void dumpCursor(Cursor cursor, StringBuilder sb) {
        sb.append(">>>>> Dumping cursor ").append(cursor).append('\n');
        if (cursor != null) {
            final int start = cursor.getPosition();
            cursor.moveToPosition(-1);
            while (cursor.moveToNext()) dumpCurrentRow(cursor, sb);
            cursor.moveToPosition(start);
        }
        sb.append("<<<<<\n");
    }

    public static String dumpCursorToString(Cursor cursor) {
        final StringBuilder sb = new StringBuilder();
        dumpCursor(cursor, sb);
        return sb.toString();
    }

    public static void dumpCurrentRow(Cursor cursor) {
        dumpCurrentRow(cursor, System.out);
    }

    public static void dumpCurrentRow(Cursor cursor, PrintStream stream) {
        stream.print(dumpCurrentRowToString(cursor));
    }

    public static void dumpCurrentRow(Cursor cursor, StringBuilder sb) {
        final String[] columns = cursor.getColumnNames();
        sb.append(cursor.getPosition()).append(" {\n");
        for (int i = 0; i < columns.length; i++) {
            final String value = cursor.getType(i) == Cursor.FIELD_TYPE_BLOB ? "<unprintable>" : cursor.getString(i);
            sb.append("   ").append(columns[i]).append('=').append(value).append('\n');
        }
        sb.append("}\n");
    }

    public static String dumpCurrentRowToString(Cursor cursor) {
        final StringBuilder sb = new StringBuilder();
        dumpCurrentRow(cursor, sb);
        return sb.toString();
    }

    public static void cursorStringToInsertHelper(Cursor cursor, String field, InsertHelper inserter, int index) {
        inserter.bind(index, cursor.getString(cursor.getColumnIndexOrThrow(field)));
    }

    /** Inserts many rows with one compiled statement. */
    @Deprecated
    public static class InsertHelper {
        private final SQLiteDatabase mDb;
        private final String mTable;
        private final java.util.LinkedHashMap<String, Integer> mColumns = new java.util.LinkedHashMap<>();
        private ContentValues mRow = new ContentValues();
        private final java.util.ArrayList<String> mNames = new java.util.ArrayList<>();
        private boolean mReplace;

        public InsertHelper(SQLiteDatabase db, String tableName) {
            mDb = db;
            mTable = tableName;
            try (Cursor c = db.rawQuery("PRAGMA table_info(" + tableName + ")", null)) {
                while (c.moveToNext()) {
                    mNames.add(c.getString(1));
                    mColumns.put(c.getString(1), mNames.size());
                }
            }
        }

        public int getColumnIndex(String key) {
            final Integer index = mColumns.get(key);
            if (index == null) throw new IllegalArgumentException("column '" + key + "' is invalid");
            return index;
        }

        private String name(int index) {
            return mNames.get(index - 1);
        }

        public void bind(int index, double value) {
            mRow.put(name(index), value);
        }

        public void bind(int index, float value) {
            mRow.put(name(index), value);
        }

        public void bind(int index, long value) {
            mRow.put(name(index), value);
        }

        public void bind(int index, int value) {
            mRow.put(name(index), value);
        }

        public void bind(int index, boolean value) {
            mRow.put(name(index), value);
        }

        public void bindNull(int index) {
            mRow.putNull(name(index));
        }

        public void bind(int index, byte[] value) {
            mRow.put(name(index), value);
        }

        public void bind(int index, String value) {
            mRow.put(name(index), value);
        }

        public long insert(ContentValues values) {
            return mDb.insert(mTable, mNames.get(0), values);
        }

        public long replace(ContentValues values) {
            return mDb.replace(mTable, mNames.get(0), values);
        }

        public void prepareForInsert() {
            mReplace = false;
            mRow = new ContentValues();
        }

        public void prepareForReplace() {
            mReplace = true;
            mRow = new ContentValues();
        }

        public long execute() {
            return mReplace ? replace(mRow) : insert(mRow);
        }

        public void close() {}
    }
}
