package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.database.Cursor;
import android.database.DatabaseUtils;
import android.database.sqlite.SQLiteConstraintException;
import android.database.sqlite.SQLiteDatabase;
import android.database.sqlite.SQLiteDoneException;
import android.database.sqlite.SQLiteException;
import android.database.sqlite.SQLiteFullException;
import android.os.CancellationSignal;
import android.os.OperationCanceledException;
import android.util.Log;
import java.io.File;
import java.lang.reflect.Field;
import java.util.Arrays;
import java.util.Random;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Consumer;

/** A database with write-ahead logging: threads read on connections of their own while another one writes. */
final class WalTest {
    // Runs for minutes.
    private static final String ENDLESS =
            "SELECT count(*) FROM (WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c LIMIT 2000000000) SELECT x FROM c)";

    private final Context mContext;

    WalTest(Context context) {
        mContext = context;
    }

    private interface Task<T> {
        T run() throws Exception;
    }

    /** What `task` returns on a thread of its own, which has to finish while this one keeps its transaction. */
    private static <T> T elsewhere(Task<T> task) throws Exception {
        final FutureTask<T> result = new FutureTask<>(task::run);
        new Thread(result).start();
        try {
            return result.get(10, TimeUnit.SECONDS);
        } catch (ExecutionException e) {
            throw e.getCause() instanceof Exception ? (Exception) e.getCause() : e;
        }
    }

    private static long number(SQLiteDatabase db, String sql, String... args) {
        return DatabaseUtils.longForQuery(db, sql, args);
    }

    private static void pause(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException e) {
            throw new AssertionError(e);
        }
    }

    /** With one table n (x) that holds 0. Another thread has read during a transaction, so there are more connections. */
    private SQLiteDatabase open(String name) throws Exception {
        mContext.deleteDatabase(name);
        final SQLiteDatabase db = mContext.openOrCreateDatabase(name, Context.MODE_ENABLE_WRITE_AHEAD_LOGGING, null);
        same(db.isWriteAheadLoggingEnabled(), true);
        db.execSQL("CREATE TABLE n (x)");
        db.execSQL("INSERT INTO n VALUES (0)");
        db.beginTransaction();
        same(elsewhere(() -> number(db, "SELECT x FROM n")), 0L);
        db.endTransaction();
        return db;
    }

    void readDuringTransaction() throws Exception {
        final SQLiteDatabase db = open("wal.db");
        for (Runnable begin : new Runnable[] {db::beginTransaction, db::beginTransactionNonExclusive}) {
            db.execSQL("UPDATE n SET x = 0");
            begin.run();
            db.execSQL("UPDATE n SET x = 1");
            same(number(db, "SELECT x FROM n"), 1L);
            // Would wait forever for the transaction, which waits for it.
            same(elsewhere(() -> number(db, "SELECT x FROM n")), 0L);
            final Cursor kept = elsewhere(() -> {
                final Cursor c = db.query("n", null, "x < ?", new String[] {"5"}, null, null, null);
                same(c.getCount(), 1);
                return c;
            });
            db.setTransactionSuccessful();
            db.endTransaction();
            same(number(db, "SELECT x FROM n"), 1L);
            same(elsewhere(() -> number(db, "SELECT x FROM n")), 1L);
            same(kept.moveToFirst() && kept.getInt(0) == 0, true);
            same(kept.requery() && kept.moveToFirst() && kept.getInt(0) == 1, true);
            kept.close();
        }
        for (int i = 2; i < 300; i++) {
            db.execSQL("UPDATE n SET x = " + i);
            same(number(db, "SELECT x FROM n"), (long) i);
        }
        fails(SQLiteDoneException.class, () -> number(db, "SELECT x FROM n WHERE x = 7"));

        // A transaction that yields lets the thread go first that waits for it.
        db.beginTransaction();
        same(db.yieldIfContendedSafely(), false);
        final Thread writer = new Thread(() -> db.execSQL("UPDATE n SET x = 500"));
        writer.start();
        while (writer.getState() != Thread.State.WAITING) pause(1);
        pause(5);
        same(db.yieldIfContendedSafely(), true);
        same(number(db, "SELECT x FROM n"), 500L);
        db.endTransaction();
        writer.join();

        // Nor does one that writes without a pause keep the others out, where reads have to wait.
        db.disableWriteAheadLogging();
        final AtomicInteger transactions = new AtomicInteger();
        final int[] waited = new int[21];
        final Thread reader = new Thread(() -> {
            for (int i = 0; i < waited.length; i++) {
                pause(1);
                final int before = transactions.get();
                number(db, "SELECT x FROM n");
                waited[i] = transactions.get() - before;
            }
        });
        reader.start();
        for (; reader.isAlive() && transactions.get() < 3000; transactions.incrementAndGet()) {
            db.beginTransaction();
            pause(2);
            db.endTransaction();
        }
        reader.join();
        Arrays.sort(waited);
        if (waited[10] > 3) throw new AssertionError("reads waited for " + Arrays.toString(waited) + " transactions");
        db.close();
    }

    /** That `task` waits for the transaction of this thread, which ends here. What it returns then. */
    private static <T> T afterwards(SQLiteDatabase db, Task<T> task) throws Exception {
        final FutureTask<T> result = new FutureTask<>(task::run);
        final Thread thread = new Thread(result);
        thread.start();
        pause(50);
        same(result.isDone(), false);
        db.setTransactionSuccessful();
        db.endTransaction();
        thread.join();
        return result.get();
    }

    /** What belongs to the connection that writes is asked there, and other reads go on without waiting. */
    void own() throws Exception {
        final SQLiteDatabase db = open("own_connection.db");
        db.execSQL("CREATE TABLE y (y)");
        db.execSQL("CREATE TEMP TABLE Y (y)");
        db.execSQL("INSERT INTO y VALUES (5), (6)");
        same(number(db, "SELECT changes()"), 2L);
        same(number(db, "SELECT last_insert_rowid()"), 2L);
        same(number(db, "SELECT sum(y) FROM y"), 11L);
        db.execSQL("CREATE TEMP VIEW both AS SELECT x, y FROM n, temp.y");
        same(number(db, "SELECT count(*) FROM both"), 2L);
        same(number(db, "SELECT count(*) FROM sqlite_temp_master"), 2L);
        for (String sql : new String[] {"PRAGMA cache_size = -100", "PRAGMA foreign_keys = ON", "PRAGMA user_version = 3", "ANALYZE", "PRAGMA optimize",
                "CREATE UNIQUE INDEX n_x ON n (x)", "CREATE TABLE child (parent REFERENCES n (x))", "PRAGMA wal_checkpoint"}) {
            db.execSQL(sql);
            db.beginTransaction();
            db.execSQL("UPDATE n SET x = 9");
            same(elsewhere(() -> number(db, "SELECT x FROM n")), 0L);
            for (String own : new String[] {"UNICODE", "LOCALIZED"}) same(elsewhere(() -> number(db, "SELECT 'b' < 'A' COLLATE " + own)), 0L);
            db.endTransaction();
        }
        db.beginTransaction();
        same(afterwards(db, () -> number(db, "SELECT sum(\"y\") FROM Y")), 11L);
        db.beginTransaction();
        same(afterwards(db, () -> number(db, "SELECT count(*) FROM both")), 2L);
        fails(SQLiteConstraintException.class, () -> db.execSQL("INSERT INTO child VALUES (77)"));
        same(number(db, "SELECT foreign_keys FROM pragma_foreign_keys"), 1L);
        db.setMaxSqlCacheSize(1);
        for (int i = 0; i < 10; i++) same(number(db, "SELECT x + " + i + " FROM n"), (long) i);
        db.close();
    }

    /** What makes one connection serve every thread: each of them gets the same answers and waits for transactions. */
    void oneConnection() throws Exception {
        final String second = mContext.getDatabasePath("second.db").getPath();
        final Object[][] cases = {
                {"SELECT twice(x + 1) FROM n", "11", (Consumer<SQLiteDatabase>) db -> {
                    db.setCustomScalarFunction("twice", s -> "wrong");
                    db.setCustomScalarFunction("twice", s -> s + number(db, "SELECT x + ? FROM n", s));
                }},
                {"SELECT 'a' LIKE 'A'", "0", (Consumer<SQLiteDatabase>) db -> db.execSQL("PRAGMA case_sensitive_like = 1")},
                {"SELECT x FROM n", "0", (Consumer<SQLiteDatabase>) db -> db.execPerConnectionSQL("SELECT ?", new Object[] {1})},
                {"SELECT count(*) FROM s", "0", (Consumer<SQLiteDatabase>) db -> {
                    db.execSQL("ATTACH DATABASE '" + second + "' AS second");
                    db.execSQL("CREATE TABLE IF NOT EXISTS second.s (x)");
                }},
                {"SELECT x FROM n", "7", (Consumer<SQLiteDatabase>) db -> {
                    db.execSQL("SAVEPOINT s");
                    db.execSQL("UPDATE n SET x = 7");
                    same(number(db, "SELECT x FROM n"), 7L);
                    db.execSQL("RELEASE s");
                }},
                {"SELECT count(*) FROM \"odd \"\"name\"", "1", (Consumer<SQLiteDatabase>) db -> {
                    db.execSQL("CREATE TABLE \"odd \"\"name\" (x)");
                    db.execSQL("CREATE TEMP TABLE \"odd \"\"name\" (x)");
                    db.execSQL("INSERT INTO \"odd \"\"name\" VALUES (1)");
                }},
                {"SELECT x FROM n", "0", (Consumer<SQLiteDatabase>) db ->
                        same(DatabaseUtils.stringForQuery(db, "PRAGMA locking_mode = EXCLUSIVE", null), "exclusive")},
        };
        for (int i = 0; i < cases.length; i++) {
            final SQLiteDatabase db = open("one" + i + ".db");
            final String sql = (String) cases[i][0];
            final Object want = cases[i][1];
            @SuppressWarnings("unchecked") final Consumer<SQLiteDatabase> setup = (Consumer<SQLiteDatabase>) cases[i][2];
            setup.accept(db);
            same(DatabaseUtils.stringForQuery(db, sql, null), want);
            same(elsewhere(() -> DatabaseUtils.stringForQuery(db, sql, null)), want);
            db.beginTransactionNonExclusive();
            same(afterwards(db, () -> DatabaseUtils.stringForQuery(db, sql, null)), want);
            same(db.isWriteAheadLoggingEnabled(), true);
            db.close();
        }
        // A function of the app may write.
        final SQLiteDatabase db = open("one" + cases.length + ".db");
        db.setCustomScalarFunction("write", s -> {
            db.execSQL("UPDATE n SET x = x + " + s);
            return "" + number(db, "SELECT x FROM n");
        });
        same(elsewhere(() -> DatabaseUtils.stringForQuery(db, "SELECT write('4') FROM n", null)), "4");
        // So does whoever writes the transaction out.
        try (Cursor c = db.rawQuery("BEGIN", null)) {
            same(c.getCount(), 0);
        }
        same(db.inTransaction(), true);
        db.execSQL("UPDATE n SET x = 5");
        db.execSQL("ROLLBACK");
        same(number(db, "SELECT x FROM n"), 4L);
        db.close();
    }

    /** ANALYZE changes in which order a query without ORDER BY finds its rows, on every connection. */
    void statistics() throws Exception {
        final SQLiteDatabase db = open("statistics.db");
        db.execSQL("CREATE TABLE t (a, b)");
        db.execSQL("CREATE INDEX t_a ON t (a)");
        db.execSQL("CREATE INDEX t_b ON t (b)");
        db.execSQL("INSERT INTO t WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c LIMIT 5000) SELECT x % 2, -x FROM c");
        db.execSQL("ANALYZE");
        db.execSQL("UPDATE t SET a = _rowid_ / 2");
        final Task<String> order = () -> DatabaseUtils.stringForQuery(db, "SELECT group_concat(r) FROM (SELECT _rowid_ AS r FROM t WHERE a = 1 AND b BETWEEN -9 AND 0)", null);
        for (String want : new String[] {"3,2", "2,3"}) {
            db.beginTransaction();
            same(order.run(), want);
            for (int i = 0; i < 3; i++) same(elsewhere(order), want);
            db.endTransaction();
            db.execSQL("ANALYZE");
        }
        db.close();
    }

    private static String columns(SQLiteDatabase db, String sql) {
        try (Cursor c = db.rawQuery(sql, null)) {
            return Arrays.toString(c.getColumnNames());
        }
    }

    /** The names of a changed table's columns, asked for before the first row. */
    void schema() throws Exception {
        final SQLiteDatabase db = open("schema.db");
        final String all = "SELECT * FROM n";
        same(columns(db, all), "[x]");
        elsewhere(() -> number(db, all));
        db.execSQL("ALTER TABLE n ADD COLUMN y DEFAULT 1");
        try (Cursor c = db.rawQuery(all, null)) {
            same(c.getColumnIndex("y"), 1);
            same(c.moveToFirst() && c.getInt(1) == 1, true);
        }
        db.beginTransaction();
        db.execSQL("ALTER TABLE n ADD COLUMN z DEFAULT 2");
        same(elsewhere(() -> columns(db, all)), "[x, y]");
        db.setTransactionSuccessful();
        db.endTransaction();
        same(columns(db, all), "[x, y, z]");
        // The connection that writes forgets what it undoes, too.
        db.beginTransaction();
        db.execSQL("SAVEPOINT s");
        for (int i = 0; i < 2; i++) {
            db.execSQL("ALTER TABLE n ADD COLUMN w");
            same(columns(db, all), "[x, y, z, w]");
            if (i > 0) db.endTransaction(); else db.execSQL("ROLLBACK TO s");
            if (i > 0) db.beginTransaction();
            same(columns(db, all), "[x, y, z]");
        }
        db.endTransaction();
        db.execSQL("DROP TABLE n");
        fails(SQLiteException.class, () -> number(db, all));
        db.close();
    }

    void cancel() throws Exception {
        final SQLiteDatabase db = open("cancel.db");
        for (int i = 0; i < 3; i++) {
            final CancellationSignal signal = new CancellationSignal();
            final Thread later = new Thread(() -> {
                pause(100);
                signal.cancel();
            });
            later.start();
            final long start = System.nanoTime();
            fails(OperationCanceledException.class, () -> db.rawQuery(ENDLESS, null, signal).getCount());
            same(System.nanoTime() - start < 5_000_000_000L, true);
            same(number(db, "SELECT x FROM n"), 0L);
            later.join();
        }
        // Whoever cancels at the end of a query hits no other one: the query waits for its listener.
        final CancellationSignal slow = new CancellationSignal();
        final CountDownLatch called = new CountDownLatch(1);
        final AtomicBoolean returned = new AtomicBoolean();
        slow.setOnCancelListener(() -> {
            called.countDown();
            pause(100);
            returned.set(true);
        });
        new Thread(slow::cancel).start();
        called.await();
        slow.setOnCancelListener(null);
        same(returned.get(), true);
        for (final long end = System.nanoTime() + 2_000_000_000L; System.nanoTime() < end; ) {
            final CancellationSignal signal = new CancellationSignal();
            final Thread now = new Thread(signal::cancel);
            now.start();
            try (Cursor c = db.rawQuery("SELECT x FROM n", null, signal)) {
                c.getCount();
            } catch (OperationCanceledException e) {
                // In time.
            }
            same(number(db, "SELECT x FROM n"), 0L);
            now.join();
        }
        // Nor is a cancel lost that comes just before the query starts. This one is compiled for milliseconds and then runs for seconds.
        final SQLiteDatabase slowly = mContext.openOrCreateDatabase("slowly.db", 0, null);
        slowly.setMaxSqlCacheSize(0);
        final String seconds = ENDLESS.replace("2000000000", "50000000") + "WHERE'" + "a".repeat(2 << 20) + "'<>''";
        slowly.validateSql(seconds, null);
        final long before = System.nanoTime();
        slowly.validateSql(seconds, null);
        final long compiling = System.nanoTime() - before;
        final Random random = new Random(1);
        for (final long end = System.nanoTime() + 2_000_000_000L; System.nanoTime() < end; ) {
            final CancellationSignal signal = new CancellationSignal();
            final long at = System.nanoTime() + (long) (compiling * 4 * random.nextDouble());
            final Thread now = new Thread(() -> {
                while (System.nanoTime() < at) Thread.onSpinWait();
                signal.cancel();
            });
            now.start();
            fails(OperationCanceledException.class, () -> slowly.rawQuery(seconds, null, signal).getCount());
            now.join();
        }
        slowly.close();
        // An interrupted thread reads as any other and stays interrupted.
        Thread.currentThread().interrupt();
        same(number(db, "SELECT x FROM n"), 0L);
        same(Thread.interrupted(), true);
        db.close();
    }

    /** The journal, attached files and close() while threads read. */
    void modes() throws Exception {
        final File file = mContext.getDatabasePath("modes.db");
        final SQLiteDatabase db = open("modes.db");
        final AtomicInteger reads = new AtomicInteger();
        final AtomicInteger wrong = new AtomicInteger();
        final CountDownLatch closed = new CountDownLatch(5);  // More than there are readers.
        for (int t = 0; t < 5; t++) {
            new Thread(() -> {
                try {
                    while (true) {
                        try (Cursor c = db.rawQuery("SELECT count(*), sum(x) FROM n", null)) {
                            if (!c.moveToFirst() || c.getInt(0) != 1) wrong.incrementAndGet();
                        }
                        reads.incrementAndGet();
                    }
                } catch (IllegalStateException e) {
                    closed.countDown();
                } catch (RuntimeException e) {
                    Log.e("Test", "reading", e);
                }
            }).start();
        }
        for (int i = 0; i < 20; i++) {
            db.disableWriteAheadLogging();
            same(DatabaseUtils.stringForQuery(db, "PRAGMA journal_mode", null), "truncate");
            same(db.isWriteAheadLoggingEnabled() || new File(file + "-wal").exists(), false);
            db.execSQL("UPDATE n SET x = x + 1");
            same(db.enableWriteAheadLogging(), true);
            db.execSQL("UPDATE n SET x = x + 1");
            same(number(db, "SELECT x FROM n"), 3L * i + 2);
            if (i % 2 == 0) {
                db.execSQL("PRAGMA journal_mode = DELETE");
            } else {
                same(DatabaseUtils.stringForQuery(db, "PRAGMA journal_mode = DELETE", null), "delete");
            }
            same(db.isWriteAheadLoggingEnabled(), false);
            db.execSQL("UPDATE n SET x = x + 1");
            same(db.enableWriteAheadLogging(), true);
            // Everything is in the file itself then, for whoever copies it.
            try (Cursor c = db.rawQuery("PRAGMA wal_checkpoint(TRUNCATE)", null)) {
                same(c.moveToFirst() && c.getInt(0) == 0, true);
            }
        }
        final int before = reads.get();
        while (reads.get() < before + 100) Thread.sleep(1);
        db.close();
        same(closed.await(10, TimeUnit.SECONDS), true);
        same(wrong.get(), 0);
        for (String suffix : new String[] {"-wal", "-shm"}) same(new File(file + suffix).exists(), false);
        same(mContext.deleteDatabase("modes.db") && !file.exists(), true);
    }

    private static int count(SQLiteDatabase db, String sql) {
        try (Cursor c = db.rawQuery(sql, null)) {
            return c.getCount();
        }
    }

    /** The log does not grow without end if there is always somebody who reads. */
    void log() throws Exception {
        final SQLiteDatabase db = open("log.db");
        db.execSQL("PRAGMA synchronous = OFF");
        db.execSQL("CREATE TABLE big (_id INTEGER PRIMARY KEY, data BLOB)");
        final AtomicBoolean stop = new AtomicBoolean();
        final Thread[] threads = new Thread[2];
        final AtomicInteger reads = new AtomicInteger();
        for (int t = 0; t < threads.length; t++) {
            (threads[t] = new Thread(() -> {
                while (!stop.get()) {
                    number(db, "SELECT count(*) FROM (WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c LIMIT 100000) SELECT x FROM c), n");
                    reads.incrementAndGet();
                }
            })).start();
        }
        final File log = new File(db.getPath() + "-wal");
        final byte[] data = new byte[1 << 20];
        long longest = 0;
        for (int i = 0; i < 100; i++) {
            db.execSQL("REPLACE INTO big VALUES (?, ?)", new Object[] {i % 5, data});
            longest = Math.max(longest, log.length());
            pause(5);
        }
        // Each of these alone makes the log long, so it is never seen short although it begins anew each time.
        long longestOfLarge = 0;
        for (int i = 0; i < 8; i++) {
            db.execSQL("REPLACE INTO big WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c LIMIT 18) SELECT x, randomblob(1 << 20) FROM c");
            longestOfLarge = Math.max(longestOfLarge, log.length());
            pause(110);
        }
        stop.set(true);
        for (Thread t : threads) t.join();
        same(reads.get() > 10, true);
        if (Math.max(longest, longestOfLarge) > 48 << 20) throw new AssertionError("the log had " + longest + " bytes, with large writes " + longestOfLarge);
        db.close();
    }

    /** With a full file, one that cannot be opened again and one that may only be read. */
    void failures() throws Exception {
        final SQLiteDatabase db = open("full.db");
        db.setMaximumSize(100 << 10);
        db.beginTransaction();
        db.execSQL("UPDATE n SET x = 1");
        fails(SQLiteFullException.class, () -> db.execSQL("INSERT INTO n VALUES (zeroblob(200000))"));
        same(elsewhere(() -> number(db, "SELECT sum(x) FROM n")), 0L);
        db.endTransaction();
        same(number(db, "SELECT count(*) FROM n"), 1L);
        db.close();

        // A reader opens this instead. It has no table n, or there is no such file.
        final SQLiteDatabase empty = open("empty.db");
        empty.execSQL("DROP TABLE n");
        final Field path = SQLiteDatabase.class.getDeclaredField("mPath");
        path.setAccessible(true);
        for (String other : new String[] {empty.getPath(), empty.getPath() + "/none"}) {
            final SQLiteDatabase failing = open("failing" + other.length() % 2 + ".db");
            final String own = failing.getPath();
            failing.execSQL("PRAGMA journal_mode = WAL");  // Closes the readers there are.
            path.set(failing, other);
            for (int i = 1; i < 4; i++) {
                failing.beginTransaction();
                failing.execSQL("UPDATE n SET x = " + i);
                same(afterwards(failing, () -> number(failing, "SELECT x FROM n")), (long) i);
                fails(SQLiteException.class, () -> number(failing, "SELECT x FROM nothing"));
            }
            path.set(failing, own);
            failing.close();
            final SQLiteDatabase reading = SQLiteDatabase.openDatabase(own, null,
                    SQLiteDatabase.OPEN_READONLY | SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING);
            for (int i = 0; i < 3; i++) same(elsewhere(() -> number(reading, "SELECT x FROM n")), 3L);
            fails(SQLiteException.class, () -> reading.execSQL("UPDATE n SET x = 0"));
            reading.close();
        }
        empty.close();
    }

    /** Transfers between accounts, whose sum every reader finds unchanged. */
    void stress() throws Exception {
        final SQLiteDatabase db = open("stress.db");
        db.execSQL("CREATE TABLE account (_id INTEGER PRIMARY KEY, amount INTEGER, note TEXT)");
        for (int i = 0; i < 100; i++) db.execSQL("INSERT INTO account VALUES (?, 1000, 'a')", new Object[] {i});
        final AtomicBoolean stop = new AtomicBoolean();
        final AtomicInteger transfers = new AtomicInteger();
        final AtomicInteger reads = new AtomicInteger();
        final Thread[] threads = new Thread[8];
        final Throwable[] failures = new Throwable[threads.length];
        for (int t = 0; t < threads.length; t++) {
            final int me = t;
            threads[t] = new Thread(() -> {
                final Random random = new Random(me);
                try {
                    for (int i = 0; !stop.get(); i++) {
                        if (me < 3) {
                            final int from = random.nextInt(100), to = random.nextInt(100);
                            db.beginTransactionNonExclusive();
                            try {
                                db.execSQL("UPDATE account SET amount = amount - 5, note = ? WHERE _id = ?", new Object[] {"n" + i, from});
                                same(number(db, "SELECT count(*) FROM account WHERE note = ?", "n" + i) > 0, true);
                                db.execSQL("UPDATE account SET amount = amount + 5 WHERE _id = ?", new Object[] {to});
                                db.execSQL("UPDATE n SET x = x + 1");
                                if (i % 10 != 0) {
                                    db.setTransactionSuccessful();
                                    transfers.incrementAndGet();
                                }
                            } finally {
                                db.endTransaction();
                            }
                        } else if (me == 3 && i % 50 == 0) {
                            db.execSQL("CREATE INDEX IF NOT EXISTS account_note ON account (note)");
                            db.execSQL("DROP INDEX account_note");
                        } else {
                            same(number(db, "SELECT sum(amount) FROM account"), 100000L);
                            try (Cursor c = db.query("account", null, "_id >= ?", new String[] {"" + random.nextInt(50)}, null, null, "_id", "20")) {
                                same(c.getCount(), 20);
                                same(c.getColumnCount(), 3);
                            }
                            reads.incrementAndGet();
                        }
                    }
                } catch (Throwable e) {
                    failures[me] = e;
                }
            });
            threads[t].start();
        }
        Thread.sleep(3000);
        stop.set(true);
        for (Thread t : threads) t.join();
        for (Throwable e : failures) if (e != null) throw new AssertionError("a thread failed: " + e, e);
        same(transfers.get() > 0 && reads.get() > 0, true);
        same(number(db, "SELECT x FROM n"), (long) transfers.get());
        same(number(db, "SELECT sum(amount) FROM account"), 100000L);
        same(db.isDatabaseIntegrityOk(), true);
        db.close();
    }
}
