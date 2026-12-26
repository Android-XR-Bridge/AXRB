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
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedDeque;
import java.util.concurrent.Semaphore;
import java.util.concurrent.locks.ReentrantLock;
import java.util.function.BinaryOperator;
import java.util.function.BooleanSupplier;
import java.util.function.UnaryOperator;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * An SQLite database.
 *
 * One connection, the main one, serves every thread. mLock is held while a
 * statement runs on it and from the beginning of a transaction to its end, so
 * other threads wait for a transaction as they do on Android without
 * write-ahead logging.
 *
 * With write-ahead logging a thread outside a transaction reads on one of a few
 * more connections, the readers, and waits for no writer. It sees what was
 * committed when its statement began. There are no readers until two threads
 * want the database at the same time, and none any more (useMainOnly()) once a
 * reader fails or the app does something that belongs to one connection. App
 * code never runs on a reader. Lock order: mLock, then mReaders.
 * AXRB_DIRECT_SQLITE_READERS=0: one connection for everything, as it was once.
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

    /** A connection and its compiled statements by their text, the least recently used first. */
    private static final class Connection {
        final long handle;
        final LinkedHashMap<String, Long> statements = new LinkedHashMap<>(16, 0.75f, true);
        int generation;  // A reader's: the mGeneration it is up to date with.

        Connection(long handle) {
            this.handle = handle;
        }

        void trim(int size) {
            final Iterator<Long> oldest = statements.values().iterator();
            while (statements.size() > size) {
                SQLiteHost.finalizeStatement(oldest.next());
                oldest.remove();
            }
        }

        void close() {
            trim(0);
            SQLiteHost.close(handle);
        }
    }

    /**
     * The order in which threads get a fair lock. Whoever comes may pass those who wait for the first millisecond: switching threads
     * after every short statement takes longer than the statements. Then nobody passes, or a thread that writes without a pause would
     * keep the others out.
     */
    private static final class Turns {
        private volatile long mSince;

        void take(BooleanSupplier othersWait, BooleanSupplier tryNow, Runnable queue) {
            if ((!othersWait.getAsBoolean() || System.nanoTime() - mSince < 1_000_000) && tryNow.getAsBoolean()) return;
            if (!othersWait.getAsBoolean()) mSince = System.nanoTime();
            queue.run();
            mSince = System.nanoTime();
        }
    }

    // With the main connection Android's usual pool of four.
    private static final int READERS = 3;
    private static final boolean ONE_CONNECTION = "0".equals(System.getenv("AXRB_DIRECT_SQLITE_READERS"));
    // How much the log grows before a checkpoint waits for the reads, 4 times where SQLite does one that does not.
    private static final long LOG_STEP = 16 << 20;
    // What a connection knows only of itself. As in every such check here, a match too many costs time, never a wrong answer.
    private static final Pattern OWN = Pattern.compile("\\b(?:changes|total_changes|last_insert_rowid|optimize|fts3_tokenizer)\\b"
            + "|\\bsqlite_(?:temp_|stmt)|\\bpragma_", Pattern.CASE_INSENSITIVE);
    // Without this in its text a statement makes no first temporary table. Asking SQLite each time would make a temporary database,
    // with which it refuses a checkpoint right after the change to write-ahead logging.
    private static final Pattern TEMPORARY = Pattern.compile("\\btemp(?:orary)?\\b", Pattern.CASE_INSENSITIVE);
    // What fails while another connection is open, or (a checkpoint) is not done completely while one reads.
    private static final Pattern ALONE = Pattern.compile("journal_mode|locking_mode|wal_checkpoint", Pattern.CASE_INSENSITIVE);
    private static final Pattern PRAGMA = Pattern.compile("PRAGMA\\s+(?:\\w+\\s*\\.\\s*)?(\\w+)\\s*([=(]?)", Pattern.CASE_INSENSITIVE);
    // PRAGMAs that change how long reads take, which the readers get too.
    private static final Set<String> FOR_SPEED = Set.of("busy_timeout", "cache_size", "mmap_size", "temp_store");
    // PRAGMAs that change nothing for reads, or the file for everybody.
    private static final Set<String> NOT_FOR_READS = Set.of("analysis_limit", "application_id", "auto_vacuum", "defer_foreign_keys", "encoding",
            "foreign_key_check", "foreign_key_list", "foreign_keys", "ignore_check_constraints", "incremental_vacuum", "index_info",
            "index_list", "index_xinfo", "integrity_check", "journal_mode", "journal_size_limit", "max_page_count", "optimize", "page_size",
            "quick_check", "read_uncommitted", "recursive_triggers", "secure_delete", "synchronous", "table_info", "table_list",
            "table_xinfo", "user_version", "wal_autocheckpoint", "wal_checkpoint");

    private final ReentrantLock mLock = new ReentrantLock(!ONE_CONNECTION);
    private final Turns mLockTurns = new Turns();
    private final String mPath;
    private final CursorFactory mFactory;
    private final DatabaseErrorHandler mErrorHandler;
    private final int mFlags;
    private final ArrayDeque<Transaction> mTransactions = new ArrayDeque<>();
    private volatile Connection mMain;  // null: closed
    private volatile boolean mWal;
    // open() itself deals with a corrupt file until then.
    private volatile boolean mConnected;
    private volatile int mCacheSize = 25;

    // One permit per reader that is in use; idle ones wait in mIdle, the last used first.
    private final Semaphore mReaders = new Semaphore(READERS, true);
    private final Turns mReaderTurns = new Turns();
    private final ConcurrentLinkedDeque<Connection> mIdle = new ConcurrentLinkedDeque<>();
    private volatile boolean mContended;  // Two threads have wanted the main connection at once.
    private volatile boolean mMainOnly = ONE_CONNECTION;
    // Counts what a reader has to learn before its next statement. One older than mReopen is replaced instead.
    private volatile int mGeneration;
    private volatile int mReopen;
    private final Map<String, String> mSpeed = new ConcurrentHashMap<>();  // PRAGMAs by their name.
    private final Set<String> mTemporary = ConcurrentHashMap.newKeySet();  // Every temporary table and view there ever was.
    // By the transaction that is not committed yet.
    private boolean mTablesChanged;
    private boolean mStatisticsChanged;
    private long mLogChecked;
    private long mLogLimit = LOG_STEP;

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
        mMain = new Connection(SQLiteHost.open(mPath, !isReadOnly(), (mFlags & CREATE_IF_NECESSARY) != 0));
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
            final Connection main = mMain;
            if (main == null) return;
            mTransactions.clear();
            pauseReaders();
            closeIdle();
            mMain = null;
            mReaders.release(READERS);
            main.close();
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
        if (mMain != null) super.close();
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
        return mMain != null;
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
        T run(long db, long statement);
    }

    private void lockOpen() {
        if (mLock.isHeldByCurrentThread()) {
            mLock.lock();  // No turn of its own: at the end of a transaction those who wait would not be due yet.
        } else {
            if (!mContended && mLock.isLocked()) mContended = true;
            mLockTurns.take(mLock::hasQueuedThreads, mLock::tryLock, mLock::lock);
        }
        if (mMain == null) {
            mLock.unlock();
            throw new IllegalStateException("attempt to re-open an already-closed object: " + this);
        }
    }

    private <T> T withStatement(String sql, Object[] args, CancellationSignal cancellation, Work<T> work) {
        final int type = DatabaseUtils.getSqlStatementType(sql);
        if (type != DatabaseUtils.STATEMENT_SELECT) return onMain(type, sql, args, cancellation, work);
        if (!mContended) {
            if (mLock.tryLock()) {
                try {
                    return onMain(type, sql, args, cancellation, work);
                } finally {
                    mLock.unlock();
                }
            }
            mContended = true;
        }
        final int generation = mGeneration;
        final Connection reader = takeReader();
        if (reader == null) return onMain(type, sql, args, cancellation, work);
        SQLiteException failure = null;
        try {
            if (reader.statements.containsKey(sql) || !isForMain(sql)) return run(reader, sql, args, cancellation, work);
        } catch (SQLiteDoneException e) {
            throw e;  // It ran and has no row.
        } catch (SQLiteException e) {
            failure = e;
        } finally {
            giveBack(reader);
        }
        final T result = onMain(type, sql, args, cancellation, work);
        // It is not the statement that is wrong, then, unless it had to wait for the tables of another thread's transaction.
        if (failure != null && generation == mGeneration) useMainOnly(failure.toString());
        return result;
    }

    private <T> T onMain(int type, String sql, Object[] args, CancellationSignal cancellation, Work<T> work) {
        lockOpen();
        boolean corrupt = false;
        final boolean alone = type == DatabaseUtils.STATEMENT_PRAGMA && ALONE.matcher(sql).find();
        if (alone) pauseReaders();
        try {
            if (alone && !sql.toLowerCase(Locale.ROOT).contains("wal_checkpoint")) closeIdle();
            final T result = run(mMain, sql, args, cancellation, work);
            tellReaders(type, sql);
            return result;
        } catch (SQLiteDatabaseCorruptException e) {
            corrupt = true;
            throw e;
        } finally {
            if (alone) readAgain();
            mLock.unlock();
            if (corrupt && mConnected) mErrorHandler.onCorruption(this);
        }
    }

    private <T> T run(Connection connection, String sql, Object[] args, CancellationSignal cancellation, Work<T> work) {
        final long db = connection.handle;
        // SQLite forgets an interrupt when a statement starts and no other one runs. So one does before anybody can cancel.
        final long other = cancellation == null ? 0 : SQLiteHost.prepare(db, "SELECT 1");
        try {
            if (cancellation != null) {
                SQLiteHost.step(db, other);
                cancellation.throwIfCanceled();
                cancellation.setOnCancelListener(() -> SQLiteHost.interrupt(db));
            }
            // Taken out while it runs: an app's SQL function may use the database.
            Long statement = connection.statements.remove(sql);
            if (statement == null) statement = SQLiteHost.prepare(db, sql);
            boolean keep = false;
            try {
                for (int i = 0; args != null && i < args.length; i++) bind(db, statement, i + 1, args[i]);
                final T result = work.run(db, statement);
                keep = statement != 0;
                return result;
            } finally {
                if (statement != 0) {
                    SQLiteHost.reset(statement);
                    final Long unused = keep ? connection.statements.put(sql, statement) : statement;
                    if (unused != null) SQLiteHost.finalizeStatement(unused);
                    connection.trim(mCacheSize);
                }
            }
        } finally {
            if (cancellation != null) {
                cancellation.setOnCancelListener(null);
                SQLiteHost.finalizeStatement(other);
            }
        }
    }

    // --- readers ------------------------------------------------------------------

    private boolean readersServe() {
        return mWal && mConnected && !mMainOnly && mMain != null && !mLock.isHeldByCurrentThread();
    }

    /** From now on as without write-ahead logging. For good, so that a problem shows once and not now and then. */
    private void useMainOnly(String why) {
        if (mMainOnly) return;
        mMainOnly = true;
        if (mWal) Log.w(TAG, "One connection for all threads that use " + mPath + ": " + why);
        closeIdle();
    }

    private boolean isForMain(String sql) {
        if (OWN.matcher(sql).find()) return true;
        if (mTemporary.isEmpty()) return false;
        final String lower = sql.toLowerCase(Locale.ROOT);
        for (String name : mTemporary) if (lower.contains(name)) return true;
        return false;
    }

    /** A reader for this thread, for giveBack(). Null if the main connection has to do it. */
    private Connection takeReader() {
        if (!readersServe()) return null;
        mReaderTurns.take(mReaders::hasQueuedThreads, mReaders::tryAcquire, mReaders::acquireUninterruptibly);
        Connection reader = null;
        try {
            // Again: whoever paused the readers has let this thread go on.
            if (readersServe()) reader = idleOrNewReader();
        } catch (SQLiteException e) {
            useMainOnly(e.toString());
        } finally {
            if (reader == null) mReaders.release();
        }
        return reader;
    }

    private Connection idleOrNewReader() {
        Connection reader = mIdle.pollFirst();
        if (reader != null && reader.generation < mReopen) {
            reader.close();
            reader = null;
        }
        if (reader == null) reader = new Connection(SQLiteHost.open(mPath, true, false));
        if (reader.generation == mGeneration) return reader;
        boolean ready = false;
        try {
            reader.generation = mGeneration;  // First: what changes from here on is for the next time.
            for (String pragma : mSpeed.values()) run(reader, pragma, null, null, SQLiteHost::step);
            // SQLite notices changed tables when a statement steps. Its columns may be asked for before that.
            reader.trim(0);
            run(reader, "SELECT 1 FROM sqlite_master LIMIT 1", null, null, SQLiteHost::step);
            ready = true;
            return reader;
        } finally {
            if (!ready) reader.close();
        }
    }

    private void giveBack(Connection reader) {
        mIdle.addFirst(reader);
        if (mMainOnly) closeIdle();
        mReaders.release();
    }

    /** Waits for what is being read and keeps new reads out until all of mReaders is released. */
    private void pauseReaders() {
        mReaderTurns.take(mReaders::hasQueuedThreads, () -> mReaders.tryAcquire(READERS), () -> mReaders.acquireUninterruptibly(READERS));
    }

    private void closeIdle() {
        for (Connection idle; (idle = mIdle.pollFirst()) != null; ) idle.close();
    }

    private void readAgain() {
        try {
            if (mWal) {
                mWal = "wal".equalsIgnoreCase(run(mMain, "PRAGMA journal_mode", null, null,
                        (db, statement) -> SQLiteHost.step(db, statement) ? SQLiteHost.columnString(statement, 0) : null));
            }
        } finally {
            mReaders.release(READERS);
        }
    }

    /** After a statement of the main connection. */
    private void tellReaders(int type, String sql) {
        switch (type) {
            case DatabaseUtils.STATEMENT_DDL:
                mTablesChanged = true;
                if (!mTemporary.isEmpty() || TEMPORARY.matcher(sql).find()) {
                    run(mMain, "SELECT name FROM sqlite_temp_master WHERE type IN ('table', 'view')", null, null, this::findTemporary);
                }
                break;
            case DatabaseUtils.STATEMENT_UNPREPARED:
                mStatisticsChanged = true;
                break;
            case DatabaseUtils.STATEMENT_ATTACH:
                useMainOnly("it has another file attached");
                break;
            case DatabaseUtils.STATEMENT_PRAGMA:
                final Matcher pragma = PRAGMA.matcher(sql);
                final String name = pragma.lookingAt() ? pragma.group(1).toLowerCase(Locale.ROOT) : "";
                if (name.equals("optimize")) mStatisticsChanged = true;
                if (!name.isEmpty() && (pragma.group(2).isEmpty() || NOT_FOR_READS.contains(name))) break;
                if (FOR_SPEED.contains(name)) {
                    mSpeed.put(name, sql);
                    mGeneration++;
                } else {
                    useMainOnly("it has a setting of its own, " + sql);
                }
                break;
            case DatabaseUtils.STATEMENT_BEGIN:
                break;
            default:
                if (!mTransactions.isEmpty() || type != DatabaseUtils.STATEMENT_OTHER) break;
                if (!SQLiteHost.autocommit(mMain.handle)) useMainOnly("a transaction without beginTransaction(), " + sql);
                break;
        }
        // As on Android: compiled statements name the columns of the old table until they step. Also after a rollback.
        if (mTablesChanged && type != DatabaseUtils.STATEMENT_SELECT && type != DatabaseUtils.STATEMENT_UPDATE) mMain.trim(0);
        if ((mTablesChanged || mStatisticsChanged) && SQLiteHost.autocommit(mMain.handle)) {
            // No schema change, so an open connection would keep to the old statistics.
            if (mStatisticsChanged) mReopen = mGeneration + 1;
            mGeneration++;
            mTablesChanged = mStatisticsChanged = false;
        }
        if (mContended && mWal && !mMainOnly) limitLog();
    }

    private Object findTemporary(long db, long statement) {
        while (SQLiteHost.step(db, statement)) {
            final String name = SQLiteHost.columnString(statement, 0);
            if (!name.matches("\\w+")) useMainOnly("the name of the temporary table " + name);
            if (mTemporary.add(name.toLowerCase(Locale.ROOT))) mGeneration++;  // Compiled statements do not ask isForMain().
        }
        return null;
    }

    /** SQLite begins the log anew when all of it is in the file and nobody reads. If reads overlap that never happens by itself. */
    private void limitLog() {
        final long now = System.nanoTime();
        if (now - mLogChecked < 100_000_000 || !SQLiteHost.autocommit(mMain.handle)) return;
        mLogChecked = now;
        final long length = new File(mPath + "-wal").length();
        if (length < LOG_STEP) mLogLimit = LOG_STEP;
        if (length < mLogLimit) return;
        mLogLimit = length + LOG_STEP;
        try {
            // If all of the log is in the file, the next write begins it anew and cuts it. Until there is one, nothing has to wait,
            // or an app that only reads after a large import would, again and again. Else the reads that are running have to end, as
            // every write waited for them once. It waits for no other program: with one that reads, the log grows on.
            final String checkpoint = "PRAGMA wal_checkpoint(PASSIVE)";
            onMain(DatabaseUtils.STATEMENT_PRAGMA, "PRAGMA journal_size_limit = " + LOG_STEP / 4, null, null, SQLiteHost::step);
            if (run(mMain, checkpoint, null, null, SQLiteDatabase::isComplete)
                    || onMain(DatabaseUtils.STATEMENT_PRAGMA, checkpoint, null, null, SQLiteDatabase::isComplete)) {
                // Not only once the log is seen short: with much to write it is long again by then.
                mLogLimit = LOG_STEP;
            }
        } catch (SQLiteException e) {
            Log.w(TAG, "The log of " + mPath + " stays at " + length + " bytes", e);
        }
    }

    /** Runs a checkpoint. Its row: whether it was refused, the length of the log and how much of that is in the file. */
    private static boolean isComplete(long db, long statement) {
        return SQLiteHost.step(db, statement) && SQLiteHost.columnLong(statement, 0) == 0
                && SQLiteHost.columnLong(statement, 1) == SQLiteHost.columnLong(statement, 2);
    }

    private static void bind(long db, long statement, int index, Object value) {
        if (value == null) return;  // Unbound parameters are NULL.
        if (value instanceof byte[]) {
            SQLiteHost.bindBlob(db, statement, index, (byte[]) value);
        } else if (value instanceof Double || value instanceof Float) {
            SQLiteHost.bindDouble(db, statement, index, ((Number) value).doubleValue());
        } else if (value instanceof Number) {
            SQLiteHost.bindLong(db, statement, index, ((Number) value).longValue());
        } else if (value instanceof Boolean) {
            SQLiteHost.bindLong(db, statement, index, (Boolean) value ? 1 : 0);
        } else {
            SQLiteHost.bindString(db, statement, index, value.toString());
        }
    }

    /** Written out transactions nest with those of beginTransaction(). Android does not compile them ahead. */
    private static boolean isTransaction(String sql) {
        final int type = DatabaseUtils.getSqlStatementType(sql);
        return type == DatabaseUtils.STATEMENT_BEGIN || type == DatabaseUtils.STATEMENT_COMMIT || type == DatabaseUtils.STATEMENT_ABORT;
    }

    int parameterCount(String sql, CancellationSignal cancellation) {
        return isTransaction(sql) ? 0 : withStatement(sql, null, cancellation, (db, statement) -> SQLiteHost.parameters(statement));
    }

    String[] columnNames(String sql, CancellationSignal cancellation) {
        return withStatement(sql, null, cancellation, (db, statement) -> SQLiteHost.columnNames(statement));
    }

    /** Reads all rows into `window`; the names of the columns. */
    String[] query(String sql, Object[] args, CursorWindow window, CancellationSignal cancellation) {
        if (isTransaction(sql)) {
            execute(sql, null, RESULT_NONE);
            window.clear();
            return new String[0];
        }
        return withStatement(sql, args, cancellation, (db, statement) -> {
            window.clear();
            boolean more = statement != 0 && SQLiteHost.step(db, statement);
            // After the first step, which compiles anew if the tables changed.
            final String[] names = SQLiteHost.columnNames(statement);
            window.setNumColumns(names.length);
            for (int row = 0; more; row++, more = SQLiteHost.step(db, statement)) {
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
        if (isTransaction(sql)) {
            final int type = DatabaseUtils.getSqlStatementType(sql);
            if (type == DatabaseUtils.STATEMENT_BEGIN) {
                beginTransaction();
            } else {
                if (type == DatabaseUtils.STATEMENT_COMMIT) setTransactionSuccessful();
                endTransaction();
            }
            return result == RESULT_STRING || result == RESULT_BLOB ? null : (Object) 0L;
        }
        return withStatement(sql, args, null, (db, statement) -> {
            final long before = result == RESULT_CHANGES || result == RESULT_INSERTED ? SQLiteHost.totalChanges(db) : 0;
            final boolean row = statement != 0 && SQLiteHost.step(db, statement);
            if (result >= RESULT_LONG) {
                if (!row) throw new SQLiteDoneException();
                if (result == RESULT_LONG) return SQLiteHost.columnLong(statement, 0);
                final boolean empty = SQLiteHost.columnType(statement, 0) == Cursor.FIELD_TYPE_NULL;
                if (empty) return null;
                return result == RESULT_STRING ? SQLiteHost.columnString(statement, 0) : SQLiteHost.columnBlob(statement, 0);
            }
            boolean more = row;
            while (more) more = SQLiteHost.step(db, statement);
            if (result == RESULT_NONE) return null;
            final boolean changed = SQLiteHost.totalChanges(db) != before;
            if (result == RESULT_INSERTED) return changed ? SQLiteHost.lastInsert(db) : -1L;
            return changed ? SQLiteHost.changes(db) : 0L;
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

    public void execPerConnectionSQL(String sql, Object[] bindArgs) throws SQLException {
        execute(sql.trim(), bindArgs, RESULT_NONE);
        useMainOnly("execPerConnectionSQL()");
    }

    public void validateSql(String sql, CancellationSignal cancellationSignal) {
        withStatement(sql, null, cancellationSignal, (db, statement) -> null);
    }

    public SQLiteStatement compileStatement(String sql) throws SQLException {
        return new SQLiteStatement(this, sql, null);
    }

    // --- transactions -------------------------------------------------------------

    private void begin(String sql, SQLiteTransactionListener listener) {
        lockOpen();
        boolean begun = false;
        try {
            if (mTransactions.isEmpty()) withStatement(sql, null, null, (db, statement) -> SQLiteHost.step(db, statement));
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
        if (SQLiteHost.autocommit(mMain.handle)) return;
        withStatement(commit ? "COMMIT" : "ROLLBACK", null, null, (db, statement) -> SQLiteHost.step(db, statement));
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
            return question.applyAsLong(mMain.handle);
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
            mMain.trim(cacheSize);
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
            SQLiteHost.scalarFunction(mMain.handle, functionName, scalarFunction);
            // Android calls it on every connection, on several threads at once. It may not expect that here.
            useMainOnly("the app's SQL function " + functionName);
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
