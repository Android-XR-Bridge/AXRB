package android.database.sqlite;

import android.content.ContentValues;
import android.database.Cursor;
import android.database.CursorWindow;
import android.database.DatabaseErrorHandler;
import android.database.DatabaseUtils;
import android.database.DefaultDatabaseErrorHandler;
import android.database.SQLException;
import android.os.CancellationSignal;
import android.text.TextUtils;
import android.util.Log;
import android.util.Pair;
import com.axrb.runtime.SQLiteHost;
import java.io.File;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.locks.ReentrantLock;
import java.util.function.BinaryOperator;
import java.util.function.UnaryOperator;

/**
 * An SQLite database.
 *
 * One connection serves every thread. mLock is held while a statement runs and
 * from the beginning of a transaction to its end, so other threads wait for a
 * transaction as they do on Android without write-ahead logging.
 */
public final class SQLiteDatabase extends SQLiteClosable {
    private static final String TAG = "SQLiteDatabase";
    private static final String MEMORY = ":memory:";

    public static final int CONFLICT_NONE = 0;
    public static final int CONFLICT_ROLLBACK = 1;
    public static final int CONFLICT_ABORT = 2;
    public static final int CONFLICT_FAIL = 3;
    public static final int CONFLICT_IGNORE = 4;
    public static final int CONFLICT_REPLACE = 5;
    private static final String[] CONFLICT_VALUES = {"", " OR ROLLBACK ", " OR ABORT ", " OR FAIL ", " OR IGNORE ", " OR REPLACE "};

    public static final int SQLITE_MAX_LIKE_PATTERN_LENGTH = 50000;
    public static final int OPEN_READWRITE = 0x00000000;
    public static final int OPEN_READONLY = 0x00000001;
    public static final int NO_LOCALIZED_COLLATORS = 0x00000010;
    public static final int CREATE_IF_NECESSARY = 0x10000000;
    public static final int ENABLE_WRITE_AHEAD_LOGGING = 0x20000000;
    public static final int MAX_SQL_CACHE_SIZE = 100;

    public static final String JOURNAL_MODE_WAL = "WAL";
    public static final String JOURNAL_MODE_PERSIST = "PERSIST";
    public static final String JOURNAL_MODE_TRUNCATE = "TRUNCATE";
    public static final String JOURNAL_MODE_MEMORY = "MEMORY";
    public static final String JOURNAL_MODE_DELETE = "DELETE";
    public static final String JOURNAL_MODE_OFF = "OFF";
    public static final String SYNC_MODE_EXTRA = "EXTRA";
    public static final String SYNC_MODE_FULL = "FULL";
    public static final String SYNC_MODE_NORMAL = "NORMAL";
    public static final String SYNC_MODE_OFF = "OFF";

    // What execute() returns.
    static final int RESULT_NONE = 0;
    static final int RESULT_CHANGES = 1;
    static final int RESULT_INSERTED = 2;
    static final int RESULT_LONG = 3;
    static final int RESULT_STRING = 4;
    static final int RESULT_BLOB = 5;

    /** Makes the cursors of a database's queries. */
    public interface CursorFactory {
        Cursor newCursor(SQLiteDatabase db, SQLiteCursorDriver masterQuery, String editTable, SQLiteQuery query);
    }

    private static final class Transaction {
        final SQLiteTransactionListener listener;
        boolean successful;
        boolean childFailed;

        Transaction(SQLiteTransactionListener listener) {
            this.listener = listener;
        }
    }

    private final ReentrantLock mLock = new ReentrantLock();
    private final String mPath;
    private final CursorFactory mFactory;
    private final DatabaseErrorHandler mErrorHandler;
    private final int mFlags;
    private final ArrayDeque<Transaction> mTransactions = new ArrayDeque<>();
    private long mHandle;
    private boolean mWal;
    // open() itself deals with a corrupt file until then.
    private boolean mConnected;
    private int mCacheSize = 25;
    // Compiled statements by their text, the least recently used first.
    private final LinkedHashMap<String, Long> mStatements = new LinkedHashMap<>(16, 0.75f, true);

    private SQLiteDatabase(String path, OpenParams params) {
        mPath = path;
        mFactory = params.mCursorFactory;
        mErrorHandler = params.mErrorHandler != null ? params.mErrorHandler : new DefaultDatabaseErrorHandler();
        mFlags = params.mOpenFlags;
    }

    // --- opening and closing ------------------------------------------------------

    public static SQLiteDatabase openDatabase(String path, CursorFactory factory, int flags) {
        return openDatabase(path, factory, flags, null);
    }

    public static SQLiteDatabase openDatabase(String path, CursorFactory factory, int flags, DatabaseErrorHandler errorHandler) {
        return open(path, new OpenParams.Builder().setCursorFactory(factory).setOpenFlags(flags).setErrorHandler(errorHandler).build());
    }

    public static SQLiteDatabase openDatabase(File path, OpenParams openParams) {
        return open(path.getPath(), openParams);
    }

    public static SQLiteDatabase openOrCreateDatabase(File file, CursorFactory factory) {
        return openOrCreateDatabase(file.getPath(), factory);
    }

    public static SQLiteDatabase openOrCreateDatabase(String path, CursorFactory factory) {
        return openDatabase(path, factory, CREATE_IF_NECESSARY, null);
    }

    public static SQLiteDatabase openOrCreateDatabase(String path, CursorFactory factory, DatabaseErrorHandler errorHandler) {
        return openDatabase(path, factory, CREATE_IF_NECESSARY, errorHandler);
    }

    public static SQLiteDatabase create(CursorFactory factory) {
        return openDatabase(MEMORY, factory, CREATE_IF_NECESSARY);
    }

    public static SQLiteDatabase createInMemory(OpenParams openParams) {
        return open(MEMORY, openParams.toBuilder().addOpenFlags(CREATE_IF_NECESSARY).build());
    }

    private static SQLiteDatabase open(String path, OpenParams params) {
        if (path == null) throw new IllegalArgumentException("path cannot be null");
        final SQLiteDatabase db = new SQLiteDatabase(path.isEmpty() ? MEMORY : path, params);
        try {
            db.connect(params);
        } catch (SQLiteDatabaseCorruptException e) {
            db.disconnect();
            db.mErrorHandler.onCorruption(db);
            db.connect(params);
        } catch (SQLiteException e) {
            db.disconnect();
            Log.e(TAG, "Failed to open database '" + path + "'.", e);
            throw e;
        }
        db.mConnected = true;
        return db;
    }

    private void connect(OpenParams params) {
        mHandle = SQLiteHost.open(mPath, !isReadOnly(), (mFlags & CREATE_IF_NECESSARY) != 0);
        // Reads the file, so a file that is no database is noticed here.
        execute("PRAGMA schema_version", null, RESULT_LONG);
        if (isReadOnly()) return;
        if ((mFlags & ENABLE_WRITE_AHEAD_LOGGING) != 0) {
            enableWriteAheadLogging();
        } else if (params.mJournalMode != null) {
            setJournalMode(params.mJournalMode);
        } else if (!isInMemory()) {
            setJournalMode(JOURNAL_MODE_TRUNCATE);
        }
        if (params.mSynchronousMode != null) execute("PRAGMA synchronous=" + params.mSynchronousMode, null, RESULT_NONE);
        if ((mFlags & NO_LOCALIZED_COLLATORS) == 0) {
            execute("CREATE TABLE IF NOT EXISTS android_metadata (locale TEXT)", null, RESULT_NONE);
            if (DatabaseUtils.longForQuery(this, "SELECT count(*) FROM android_metadata", null) == 0) setLocale(Locale.getDefault());
        }
    }

    private String setJournalMode(String mode) {
        final String now = (String) execute("PRAGMA journal_mode=" + mode, null, RESULT_STRING);
        mWal = "wal".equalsIgnoreCase(now);
        return now;
    }

    private void disconnect() {
        mLock.lock();
        try {
            if (mHandle == 0) return;
            for (long statement : mStatements.values()) SQLiteHost.finalizeStatement(statement);
            mStatements.clear();
            mTransactions.clear();
            SQLiteHost.close(mHandle);
            mHandle = 0;
        } finally {
            mLock.unlock();
        }
    }

    @Override
    protected void onAllReferencesReleased() {
        disconnect();
    }

    /** Closed with the last program and cursor that still uses it, like Android's. */
    @Override
    public void close() {
        if (mHandle != 0) super.close();
    }

    @Override
    protected void finalize() throws Throwable {
        try {
            disconnect();
        } finally {
            super.finalize();
        }
    }

    public boolean isOpen() {
        return mHandle != 0;
    }

    public boolean isReadOnly() {
        return (mFlags & OPEN_READONLY) != 0;
    }

    private boolean isInMemory() {
        return mPath.equals(MEMORY);
    }

    public final String getPath() {
        return mPath;
    }

    public static boolean deleteDatabase(File file) {
        if (file == null) throw new IllegalArgumentException("file must not be null");
        boolean deleted = file.delete();
        for (String suffix : new String[] {"-journal", "-shm", "-wal"}) deleted |= new File(file.getPath() + suffix).delete();
        return deleted;
    }

    public static int releaseMemory() {
        return 0;
    }

    // --- running statements -------------------------------------------------------

    private interface Work<T> {
        T run(long statement);
    }

    private void lockOpen() {
        mLock.lock();
        if (mHandle == 0) {
            mLock.unlock();
            throw new IllegalStateException("attempt to re-open an already-closed object: " + this);
        }
    }

    private <T> T withStatement(String sql, Object[] args, CancellationSignal cancellation, Work<T> work) {
        lockOpen();
        boolean corrupt = false;
        try {
            if (cancellation != null) {
                cancellation.throwIfCanceled();
                cancellation.setOnCancelListener(() -> SQLiteHost.interrupt(mHandle));
            }
            // Taken out while it runs: an app's SQL function may use the database.
            Long statement = mStatements.remove(sql);
            if (statement == null) statement = SQLiteHost.prepare(mHandle, sql);
            boolean keep = false;
            try {
                for (int i = 0; args != null && i < args.length; i++) bind(statement, i + 1, args[i]);
                final T result = work.run(statement);
                keep = statement != 0;
                return result;
            } finally {
                if (statement != 0) {
                    SQLiteHost.reset(statement);
                    final Long other = keep ? mStatements.put(sql, statement) : statement;
                    if (other != null) SQLiteHost.finalizeStatement(other);
                    trimStatements();
                }
            }
        } catch (SQLiteDatabaseCorruptException e) {
            corrupt = true;
            throw e;
        } finally {
            if (cancellation != null) cancellation.setOnCancelListener(null);
            mLock.unlock();
            if (corrupt && mConnected) mErrorHandler.onCorruption(this);
        }
    }

    private void trimStatements() {
        final Iterator<Long> oldest = mStatements.values().iterator();
        while (mStatements.size() > mCacheSize) {
            SQLiteHost.finalizeStatement(oldest.next());
            oldest.remove();
        }
    }

    private void bind(long statement, int index, Object value) {
        if (value == null) return;  // Unbound parameters are NULL.
        if (value instanceof byte[]) {
            SQLiteHost.bindBlob(mHandle, statement, index, (byte[]) value);
        } else if (value instanceof Double || value instanceof Float) {
            SQLiteHost.bindDouble(mHandle, statement, index, ((Number) value).doubleValue());
        } else if (value instanceof Number) {
            SQLiteHost.bindLong(mHandle, statement, index, ((Number) value).longValue());
        } else if (value instanceof Boolean) {
            SQLiteHost.bindLong(mHandle, statement, index, (Boolean) value ? 1 : 0);
        } else {
            SQLiteHost.bindString(mHandle, statement, index, value.toString());
        }
    }

    int parameterCount(String sql, CancellationSignal cancellation) {
        // Android does not compile these ahead: they go through its transactions.
        switch (DatabaseUtils.getSqlStatementType(sql)) {
            case DatabaseUtils.STATEMENT_BEGIN:
            case DatabaseUtils.STATEMENT_COMMIT:
            case DatabaseUtils.STATEMENT_ABORT:
                return 0;
            default:
                return withStatement(sql, null, cancellation, SQLiteHost::parameters);
        }
    }

    String[] columnNames(String sql, CancellationSignal cancellation) {
        return withStatement(sql, null, cancellation, SQLiteHost::columnNames);
    }

    /** Reads all rows into `window`; the names of the columns. */
    String[] query(String sql, Object[] args, CursorWindow window, CancellationSignal cancellation) {
        return withStatement(sql, args, cancellation, statement -> {
            window.clear();
            boolean more = statement != 0 && SQLiteHost.step(mHandle, statement);
            // After the first step, which compiles anew if the tables changed.
            final String[] names = SQLiteHost.columnNames(statement);
            window.setNumColumns(names.length);
            for (int row = 0; more; row++, more = SQLiteHost.step(mHandle, statement)) {
                window.allocRow();
                for (int column = 0; column < names.length; column++) {
                    switch (SQLiteHost.columnType(statement, column)) {
                        case Cursor.FIELD_TYPE_INTEGER: window.putLong(SQLiteHost.columnLong(statement, column), row, column); break;
                        case Cursor.FIELD_TYPE_FLOAT: window.putDouble(SQLiteHost.columnDouble(statement, column), row, column); break;
                        case Cursor.FIELD_TYPE_STRING: window.putString(SQLiteHost.columnString(statement, column), row, column); break;
                        case Cursor.FIELD_TYPE_BLOB: window.putBlob(SQLiteHost.columnBlob(statement, column), row, column); break;
                        default: break;
                    }
                }
            }
            return names;
        });
    }

    /** Runs a statement for one of RESULT_*. */
    Object execute(String sql, Object[] args, int result) {
        // Written out transactions nest with those of beginTransaction().
        final int type = DatabaseUtils.getSqlStatementType(sql);
        if (type == DatabaseUtils.STATEMENT_BEGIN || type == DatabaseUtils.STATEMENT_COMMIT || type == DatabaseUtils.STATEMENT_ABORT) {
            if (type == DatabaseUtils.STATEMENT_BEGIN) {
                beginTransaction();
            } else {
                if (type == DatabaseUtils.STATEMENT_COMMIT) setTransactionSuccessful();
                endTransaction();
            }
            return result == RESULT_STRING || result == RESULT_BLOB ? null : (Object) 0L;
        }
        return withStatement(sql, args, null, statement -> {
            final long before = result == RESULT_CHANGES || result == RESULT_INSERTED ? SQLiteHost.totalChanges(mHandle) : 0;
            final boolean row = statement != 0 && SQLiteHost.step(mHandle, statement);
            if (result >= RESULT_LONG) {
                if (!row) throw new SQLiteDoneException();
                if (result == RESULT_LONG) return SQLiteHost.columnLong(statement, 0);
                final boolean empty = SQLiteHost.columnType(statement, 0) == Cursor.FIELD_TYPE_NULL;
                if (empty) return null;
                return result == RESULT_STRING ? SQLiteHost.columnString(statement, 0) : SQLiteHost.columnBlob(statement, 0);
            }
            boolean more = row;
            while (more) more = SQLiteHost.step(mHandle, statement);
            if (result == RESULT_NONE) return null;
            final boolean changed = SQLiteHost.totalChanges(mHandle) != before;
            if (result == RESULT_INSERTED) return changed ? SQLiteHost.lastInsert(mHandle) : -1L;
            return changed ? SQLiteHost.changes(mHandle) : 0L;
        });
    }

    public void execSQL(String sql) throws SQLException {
        execSQL(sql, null);
    }

    public void execSQL(String sql, Object[] bindArgs) throws SQLException {
        execute(sql.trim(), bindArgs, RESULT_NONE);
        if (DatabaseUtils.getSqlStatementType(sql) == DatabaseUtils.STATEMENT_PRAGMA && sql.toLowerCase(Locale.ROOT).contains("journal_mode")) {
            mWal = "wal".equalsIgnoreCase(DatabaseUtils.stringForQuery(this, "PRAGMA journal_mode", null));
        }
    }

    /** There is one connection, so once is enough. */
    public void execPerConnectionSQL(String sql, Object[] bindArgs) throws SQLException {
        execute(sql.trim(), bindArgs, RESULT_NONE);
    }

    public void validateSql(String sql, CancellationSignal cancellationSignal) {
        withStatement(sql, null, cancellationSignal, statement -> null);
    }

    public SQLiteStatement compileStatement(String sql) throws SQLException {
        return new SQLiteStatement(this, sql, null);
    }

    // --- transactions -------------------------------------------------------------

    private void begin(String sql, SQLiteTransactionListener listener) {
        lockOpen();
        boolean begun = false;
        try {
            if (mTransactions.isEmpty()) withStatement(sql, null, null, statement -> SQLiteHost.step(mHandle, statement));
            final Transaction transaction = new Transaction(listener);
            mTransactions.push(transaction);
            if (listener != null) {
                try {
                    listener.onBegin();
                } catch (RuntimeException e) {
                    mTransactions.pop();
                    if (mTransactions.isEmpty()) finish(false);
                    throw e;
                }
            }
            begun = true;
        } finally {
            if (!begun) mLock.unlock();
        }
    }

    private void finish(boolean commit) {
        // SQLite itself rolls back after some errors.
        if (SQLiteHost.autocommit(mHandle)) return;
        withStatement(commit ? "COMMIT" : "ROLLBACK", null, null, statement -> SQLiteHost.step(mHandle, statement));
    }

    public void beginTransaction() {
        begin("BEGIN EXCLUSIVE", null);
    }

    public void beginTransactionNonExclusive() {
        begin("BEGIN IMMEDIATE", null);
    }

    public void beginTransactionReadOnly() {
        begin("BEGIN DEFERRED", null);
    }

    public void beginTransactionWithListener(SQLiteTransactionListener transactionListener) {
        begin("BEGIN EXCLUSIVE", transactionListener);
    }

    public void beginTransactionWithListenerNonExclusive(SQLiteTransactionListener transactionListener) {
        begin("BEGIN IMMEDIATE", transactionListener);
    }

    public void beginTransactionWithListenerReadOnly(SQLiteTransactionListener transactionListener) {
        begin("BEGIN DEFERRED", transactionListener);
    }

    private Transaction current() {
        if (!inTransaction()) {
            throw new IllegalStateException("Cannot perform this operation because there is no current transaction.");
        }
        return mTransactions.peek();
    }

    public void setTransactionSuccessful() {
        final Transaction transaction = current();
        if (transaction.successful) {
            throw new IllegalStateException("Cannot perform this operation because the transaction has already been marked successful.  "
                    + "The only thing you can do now is call endTransaction().");
        }
        transaction.successful = true;
    }

    public void endTransaction() {
        final Transaction transaction = current();
        try {
            boolean commit = transaction.successful && !transaction.childFailed;
            RuntimeException failure = null;
            if (transaction.listener != null) {
                try {
                    if (commit) {
                        transaction.listener.onCommit();
                    } else {
                        transaction.listener.onRollback();
                    }
                } catch (RuntimeException e) {
                    failure = e;
                    commit = false;
                }
            }
            mTransactions.pop();
            if (!mTransactions.isEmpty()) {
                if (!commit) mTransactions.peek().childFailed = true;
            } else {
                try {
                    finish(commit);
                } catch (RuntimeException e) {
                    if (commit) finish(false);
                    throw e;
                }
            }
            if (failure != null) throw failure;
        } finally {
            mLock.unlock();
        }
    }

    public boolean inTransaction() {
        return mLock.isHeldByCurrentThread() && !mTransactions.isEmpty();
    }

    public boolean isDbLockedByCurrentThread() {
        return mLock.isHeldByCurrentThread();
    }

    @Deprecated
    public boolean isDbLockedByOtherThreads() {
        return false;
    }

    @Deprecated
    public boolean yieldIfContended() {
        return yieldTransaction(-1, false);
    }

    public boolean yieldIfContendedSafely() {
        return yieldTransaction(-1, true);
    }

    public boolean yieldIfContendedSafely(long sleepAfterYieldDelay) {
        return yieldTransaction(sleepAfterYieldDelay, true);
    }

    private boolean yieldTransaction(long delay, boolean throwIfUnsafe) {
        final Transaction transaction = current();
        if (mTransactions.size() > 1 || transaction.childFailed) {
            if (!throwIfUnsafe) return false;
            throw new IllegalStateException("Cannot yield in a nested transaction");
        }
        if (throwIfUnsafe && transaction.successful) throw new IllegalStateException("the transaction is already marked successful");
        if (!mLock.hasQueuedThreads()) return false;
        transaction.successful = true;
        endTransaction();
        if (delay > 0) {
            try {
                Thread.sleep(delay);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        } else {
            Thread.yield();
        }
        begin("BEGIN EXCLUSIVE", transaction.listener);
        return true;
    }

    // --- queries ------------------------------------------------------------------

    private static final class Driver implements SQLiteCursorDriver {
        private final SQLiteDatabase mDatabase;
        private final String mEditTable;
        private final String mSql;
        private final CancellationSignal mCancellation;
        private SQLiteQuery mQuery;

        Driver(SQLiteDatabase db, String sql, String editTable, CancellationSignal cancellation) {
            mDatabase = db;
            mEditTable = editTable;
            mSql = sql;
            mCancellation = cancellation;
        }

        @Override
        public Cursor query(CursorFactory factory, String[] selectionArgs) {
            final SQLiteQuery query = new SQLiteQuery(mDatabase, mSql, mCancellation);
            query.bindAllArgsAsStrings(selectionArgs);
            mQuery = query;
            return factory == null ? new SQLiteCursor(this, mEditTable, query) : factory.newCursor(mDatabase, this, mEditTable, query);
        }

        @Override
        public void cursorClosed() {}

        @Override
        public void setBindArguments(String[] bindArgs) {
            mQuery.bindAllArgsAsStrings(bindArgs);
        }

        @Override
        public void cursorDeactivated() {}

        @Override
        public void cursorRequeried(Cursor cursor) {}

        @Override
        public String toString() {
            return "SQLiteDirectCursorDriver: " + mSql;
        }
    }

    public Cursor query(boolean distinct, String table, String[] columns, String selection, String[] selectionArgs, String groupBy,
            String having, String orderBy, String limit) {
        return queryWithFactory(null, distinct, table, columns, selection, selectionArgs, groupBy, having, orderBy, limit, null);
    }

    public Cursor query(boolean distinct, String table, String[] columns, String selection, String[] selectionArgs, String groupBy,
            String having, String orderBy, String limit, CancellationSignal cancellationSignal) {
        return queryWithFactory(null, distinct, table, columns, selection, selectionArgs, groupBy, having, orderBy, limit, cancellationSignal);
    }

    public Cursor query(String table, String[] columns, String selection, String[] selectionArgs, String groupBy, String having,
            String orderBy) {
        return query(false, table, columns, selection, selectionArgs, groupBy, having, orderBy, null);
    }

    public Cursor query(String table, String[] columns, String selection, String[] selectionArgs, String groupBy, String having,
            String orderBy, String limit) {
        return query(false, table, columns, selection, selectionArgs, groupBy, having, orderBy, limit);
    }

    public Cursor queryWithFactory(CursorFactory cursorFactory, boolean distinct, String table, String[] columns, String selection,
            String[] selectionArgs, String groupBy, String having, String orderBy, String limit) {
        return queryWithFactory(cursorFactory, distinct, table, columns, selection, selectionArgs, groupBy, having, orderBy, limit, null);
    }

    public Cursor queryWithFactory(CursorFactory cursorFactory, boolean distinct, String table, String[] columns, String selection,
            String[] selectionArgs, String groupBy, String having, String orderBy, String limit, CancellationSignal cancellationSignal) {
        final String sql = SQLiteQueryBuilder.buildQueryString(distinct, table, columns, selection, groupBy, having, orderBy, limit);
        return rawQueryWithFactory(cursorFactory, sql, selectionArgs, findEditTable(table), cancellationSignal);
    }

    public Cursor rawQuery(String sql, String[] selectionArgs) {
        return rawQueryWithFactory(null, sql, selectionArgs, null, null);
    }

    public Cursor rawQuery(String sql, String[] selectionArgs, CancellationSignal cancellationSignal) {
        return rawQueryWithFactory(null, sql, selectionArgs, null, cancellationSignal);
    }

    public Cursor rawQueryWithFactory(CursorFactory cursorFactory, String sql, String[] selectionArgs, String editTable) {
        return rawQueryWithFactory(cursorFactory, sql, selectionArgs, editTable, null);
    }

    public Cursor rawQueryWithFactory(CursorFactory cursorFactory, String sql, String[] selectionArgs, String editTable,
            CancellationSignal cancellationSignal) {
        return new Driver(this, sql, editTable, cancellationSignal).query(cursorFactory != null ? cursorFactory : mFactory, selectionArgs);
    }

    public static String findEditTable(String tables) {
        if (TextUtils.isEmpty(tables)) throw new IllegalStateException("Invalid tables");
        final int space = tables.indexOf(' ');
        final int comma = tables.indexOf(',');
        if (space > 0 && (space < comma || comma < 0)) return tables.substring(0, space);
        if (comma > 0) return tables.substring(0, comma);
        return tables;
    }

    // --- changing rows ------------------------------------------------------------

    public long insert(String table, String nullColumnHack, ContentValues values) {
        try {
            return insertWithOnConflict(table, nullColumnHack, values, CONFLICT_NONE);
        } catch (SQLException e) {
            Log.e(TAG, "Error inserting " + values, e);
            return -1;
        }
    }

    public long insertOrThrow(String table, String nullColumnHack, ContentValues values) throws SQLException {
        return insertWithOnConflict(table, nullColumnHack, values, CONFLICT_NONE);
    }

    public long replace(String table, String nullColumnHack, ContentValues initialValues) {
        try {
            return insertWithOnConflict(table, nullColumnHack, initialValues, CONFLICT_REPLACE);
        } catch (SQLException e) {
            Log.e(TAG, "Error inserting " + initialValues, e);
            return -1;
        }
    }

    public long replaceOrThrow(String table, String nullColumnHack, ContentValues initialValues) throws SQLException {
        return insertWithOnConflict(table, nullColumnHack, initialValues, CONFLICT_REPLACE);
    }

    public long insertWithOnConflict(String table, String nullColumnHack, ContentValues initialValues, int conflictAlgorithm) {
        final StringBuilder sql = new StringBuilder("INSERT").append(CONFLICT_VALUES[conflictAlgorithm]).append(" INTO ").append(table).append('(');
        final ArrayList<Object> args = new ArrayList<>();
        if (initialValues != null && !initialValues.isEmpty()) {
            final StringBuilder marks = new StringBuilder();
            for (String column : initialValues.keySet()) {
                sql.append(args.isEmpty() ? "" : ",").append(column);
                marks.append(args.isEmpty() ? "?" : ",?");
                args.add(initialValues.get(column));
            }
            sql.append(") VALUES (").append(marks);
        } else {
            sql.append(nullColumnHack).append(") VALUES (NULL");
        }
        return (Long) execute(sql.append(')').toString(), args.toArray(), RESULT_INSERTED);
    }

    public int delete(String table, String whereClause, String[] whereArgs) {
        return ((Long) execute("DELETE FROM " + table + (TextUtils.isEmpty(whereClause) ? "" : " WHERE " + whereClause), whereArgs,
                RESULT_CHANGES)).intValue();
    }

    public int update(String table, ContentValues values, String whereClause, String[] whereArgs) {
        return updateWithOnConflict(table, values, whereClause, whereArgs, CONFLICT_NONE);
    }

    public int updateWithOnConflict(String table, ContentValues values, String whereClause, String[] whereArgs, int conflictAlgorithm) {
        if (values == null || values.isEmpty()) throw new IllegalArgumentException("Empty values");
        final StringBuilder sql = new StringBuilder("UPDATE ").append(CONFLICT_VALUES[conflictAlgorithm]).append(table).append(" SET ");
        final ArrayList<Object> args = new ArrayList<>();
        for (String column : values.keySet()) {
            sql.append(args.isEmpty() ? "" : ",").append(column).append("=?");
            args.add(values.get(column));
        }
        if (whereArgs != null) java.util.Collections.addAll(args, whereArgs);
        if (!TextUtils.isEmpty(whereClause)) sql.append(" WHERE ").append(whereClause);
        return ((Long) execute(sql.toString(), args.toArray(), RESULT_CHANGES)).intValue();
    }

    private long ask(java.util.function.LongUnaryOperator question) {
        lockOpen();
        try {
            return question.applyAsLong(mHandle);
        } finally {
            mLock.unlock();
        }
    }

    public long getLastInsertRowId() {
        return ask(SQLiteHost::lastInsert);
    }

    public long getLastChangedRowCount() {
        return ask(SQLiteHost::changes);
    }

    public long getTotalChangedRowCount() {
        return ask(SQLiteHost::totalChanges);
    }

    // --- settings -----------------------------------------------------------------

    public int getVersion() {
        return (int) DatabaseUtils.longForQuery(this, "PRAGMA user_version;", null);
    }

    public void setVersion(int version) {
        execSQL("PRAGMA user_version = " + version);
    }

    public boolean needUpgrade(int newVersion) {
        return newVersion > getVersion();
    }

    public long getPageSize() {
        return DatabaseUtils.longForQuery(this, "PRAGMA page_size;", null);
    }

    public void setPageSize(long numBytes) {
        execSQL("PRAGMA page_size = " + numBytes);
    }

    public long getMaximumSize() {
        return DatabaseUtils.longForQuery(this, "PRAGMA max_page_count;", null) * getPageSize();
    }

    public long setMaximumSize(long numBytes) {
        final long pageSize = getPageSize();
        final long pages = (numBytes + pageSize - 1) / pageSize;
        return DatabaseUtils.longForQuery(this, "PRAGMA max_page_count = " + pages, null) * pageSize;
    }

    public void setForeignKeyConstraintsEnabled(boolean enable) {
        execSQL("PRAGMA foreign_keys=" + (enable ? "ON" : "OFF"));
    }

    public void setLocale(Locale locale) {
        if (locale == null) throw new IllegalArgumentException("locale must not be null.");
        if (isReadOnly()) return;
        beginTransaction();
        try {
            execSQL("CREATE TABLE IF NOT EXISTS android_metadata (locale TEXT)");
            execSQL("DELETE FROM android_metadata");
            execSQL("INSERT INTO android_metadata (locale) VALUES (?)", new Object[] {locale.toString()});
            setTransactionSuccessful();
        } finally {
            endTransaction();
        }
    }

    public void setMaxSqlCacheSize(int cacheSize) {
        if (cacheSize > MAX_SQL_CACHE_SIZE || cacheSize < 0) {
            throw new IllegalStateException("expected value between 0 and " + MAX_SQL_CACHE_SIZE);
        }
        lockOpen();
        try {
            mCacheSize = cacheSize;
            trimStatements();
        } finally {
            mLock.unlock();
        }
    }

    @Deprecated
    public void setLockingEnabled(boolean lockingEnabled) {}

    @Deprecated
    public Map<String, String> getSyncedTables() {
        return new java.util.HashMap<>();
    }

    @Deprecated
    public void markTableSyncable(String table, String deletedTable) {}

    @Deprecated
    public void markTableSyncable(String table, String foreignKey, String updateTable) {}

    public boolean enableWriteAheadLogging() {
        if (mWal) return true;
        if (isReadOnly() || isInMemory()) return false;
        if (inTransaction()) throw new IllegalStateException("Write Ahead Logging (WAL) mode cannot be enabled or disabled while there are "
                + "transactions in progress.  Finish all transactions and release all active database connections first.");
        setJournalMode(JOURNAL_MODE_WAL);
        return mWal;
    }

    public void disableWriteAheadLogging() {
        if (mWal) setJournalMode(JOURNAL_MODE_TRUNCATE);
    }

    public boolean isWriteAheadLoggingEnabled() {
        return mWal;
    }

    public List<Pair<String, String>> getAttachedDbs() {
        if (!isOpen()) return null;
        final ArrayList<Pair<String, String>> attached = new ArrayList<>();
        try (Cursor c = rawQuery("pragma database_list;", null)) {
            while (c.moveToNext()) {
                final String name = c.getString(1);
                attached.add(new Pair<>(name, name.equals("main") ? mPath : c.getString(2)));
            }
        }
        return attached;
    }

    public boolean isDatabaseIntegrityOk() {
        for (Pair<String, String> db : getAttachedDbs()) {
            final String result = DatabaseUtils.stringForQuery(this, "PRAGMA " + db.first + ".integrity_check(1);", null);
            if (!"ok".equalsIgnoreCase(result)) {
                Log.e(TAG, "PRAGMA integrity_check on " + db.second + " returned: " + result);
                return false;
            }
        }
        return true;
    }

    public void setCustomScalarFunction(String functionName, UnaryOperator<String> scalarFunction) throws SQLiteException {
        lockOpen();
        try {
            SQLiteHost.scalarFunction(mHandle, functionName, scalarFunction);
        } finally {
            mLock.unlock();
        }
    }

    public void setCustomAggregateFunction(String functionName, BinaryOperator<String> aggregateFunction) throws SQLiteException {
        throw new SQLiteException("aggregate functions are not supported by AXRB");
    }

    @Override
    public String toString() {
        return "SQLiteDatabase: " + mPath;
    }

    /** How to open a database. */
    public static final class OpenParams {
        private final int mOpenFlags;
        private final CursorFactory mCursorFactory;
        private final DatabaseErrorHandler mErrorHandler;
        private final int mLookasideSlotSize;
        private final int mLookasideSlotCount;
        private final long mIdleConnectionTimeout;
        private final String mJournalMode;
        private final String mSynchronousMode;

        private OpenParams(Builder b) {
            mOpenFlags = b.mOpenFlags;
            mCursorFactory = b.mCursorFactory;
            mErrorHandler = b.mErrorHandler;
            mLookasideSlotSize = b.mLookasideSlotSize;
            mLookasideSlotCount = b.mLookasideSlotCount;
            mIdleConnectionTimeout = b.mIdleConnectionTimeout;
            mJournalMode = b.mJournalMode;
            mSynchronousMode = b.mSynchronousMode;
        }

        public int getLookasideSlotSize() {
            return mLookasideSlotSize;
        }

        public int getLookasideSlotCount() {
            return mLookasideSlotCount;
        }

        public int getOpenFlags() {
            return mOpenFlags;
        }

        public CursorFactory getCursorFactory() {
            return mCursorFactory;
        }

        public DatabaseErrorHandler getErrorHandler() {
            return mErrorHandler;
        }

        public long getIdleConnectionTimeout() {
            return mIdleConnectionTimeout;
        }

        public String getJournalMode() {
            return mJournalMode;
        }

        public String getSynchronousMode() {
            return mSynchronousMode;
        }

        Builder toBuilder() {
            return new Builder(this);
        }

        public static final class Builder {
            private int mOpenFlags;
            private CursorFactory mCursorFactory;
            private DatabaseErrorHandler mErrorHandler;
            private int mLookasideSlotSize = -1;
            private int mLookasideSlotCount = -1;
            private long mIdleConnectionTimeout = -1;
            private String mJournalMode;
            private String mSynchronousMode;

            public Builder() {}

            public Builder(OpenParams params) {
                mOpenFlags = params.mOpenFlags;
                mCursorFactory = params.mCursorFactory;
                mErrorHandler = params.mErrorHandler;
                mLookasideSlotSize = params.mLookasideSlotSize;
                mLookasideSlotCount = params.mLookasideSlotCount;
                mIdleConnectionTimeout = params.mIdleConnectionTimeout;
                mJournalMode = params.mJournalMode;
                mSynchronousMode = params.mSynchronousMode;
            }

            public Builder setLookasideConfig(int slotSize, int slotCount) {
                mLookasideSlotSize = slotSize;
                mLookasideSlotCount = slotCount;
                return this;
            }

            public Builder setOpenFlags(int openFlags) {
                mOpenFlags = openFlags;
                return this;
            }

            public Builder addOpenFlags(int openFlags) {
                mOpenFlags |= openFlags;
                return this;
            }

            public Builder removeOpenFlags(int openFlags) {
                mOpenFlags &= ~openFlags;
                return this;
            }

            public Builder setCursorFactory(CursorFactory cursorFactory) {
                mCursorFactory = cursorFactory;
                return this;
            }

            public Builder setErrorHandler(DatabaseErrorHandler errorHandler) {
                mErrorHandler = errorHandler;
                return this;
            }

            @Deprecated
            public Builder setIdleConnectionTimeout(long idleConnectionTimeoutMs) {
                mIdleConnectionTimeout = idleConnectionTimeoutMs;
                return this;
            }

            public Builder setJournalMode(String journalMode) {
                mJournalMode = journalMode;
                return this;
            }

            public Builder setSynchronousMode(String syncMode) {
                mSynchronousMode = syncMode;
                return this;
            }

            public OpenParams build() {
                return new OpenParams(this);
            }
        }
    }
}
