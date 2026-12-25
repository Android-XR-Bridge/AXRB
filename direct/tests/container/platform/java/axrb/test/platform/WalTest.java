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
import android.os.CancellationSignal;
import android.os.OperationCanceledException;
import android.util.Log;
import java.io.File;
import java.util.Arrays;
import java.util.Random;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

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
        // Written by SAVEPOINT, which is no transaction of beginTransaction().
        db.execSQL("SAVEPOINT s");
        db.execSQL("UPDATE n SET x = -1");
        same(number(db, "SELECT x FROM n"), -1L);
        db.execSQL("ROLLBACK TO s");
        db.execSQL("RELEASE s");
        same(number(db, "SELECT x FROM n"), 299L);
        fails(SQLiteDoneException.class, () -> number(db, "SELECT x FROM n WHERE x = 7"));
        db.close();
    }

    /** What only the writing connection has, or every connection has to be told. */
    void connections() throws Exception {
        final SQLiteDatabase db = open("connections.db");
        db.execSQL("CREATE TEMP TABLE own (y)");
        db.execSQL("INSERT INTO own VALUES (5), (6)");
        same(number(db, "SELECT changes()"), 2L);
        same(number(db, "SELECT last_insert_rowid()"), 2L);
        same(number(db, "SELECT sum(y) FROM own"), 11L);
        db.execSQL("CREATE TEMP VIEW both AS SELECT x, y FROM n, own");
        same(number(db, "SELECT count(*) FROM both"), 2L);
        same(number(db, "SELECT count(*) FROM sqlite_temp_master"), 2L);
        same(elsewhere(() -> number(db, "SELECT count(*) FROM both")), 2L);

        fails(SQLiteException.class, () -> number(db, "SELECT twice(x) FROM n"));
        db.setCustomScalarFunction("twice", s -> s + s);
        same(DatabaseUtils.stringForQuery(db, "SELECT twice('ab')", null), "abab");
        db.setCustomScalarFunction("twice", s -> s + "," + s);
        db.setCustomScalarFunction("read", s -> "" + number(db, "SELECT x + ? FROM n", s));
        db.setCustomScalarFunction("write", s -> {
            db.execSQL("UPDATE n SET x = x + " + s);
            return "" + number(db, "SELECT x FROM n");
        });
        db.beginTransactionNonExclusive();
        same(elsewhere(() -> DatabaseUtils.stringForQuery(db, "SELECT twice('ab')", null)), "ab,ab");
        same(elsewhere(() -> DatabaseUtils.stringForQuery(db, "SELECT read('3')", null)), "3");
        same(elsewhere(() -> DatabaseUtils.stringForQuery(db, "SELECT 'b' < 'A' COLLATE UNICODE", null)), "0");
        same(elsewhere(() -> DatabaseUtils.stringForQuery(db, "SELECT 'b' < 'A' COLLATE LOCALIZED", null)), "0");
        db.endTransaction();
        same(DatabaseUtils.stringForQuery(db, "SELECT write('4') FROM n", null), "4");
        db.execSQL("UPDATE n SET x = 0");

        same(number(db, "SELECT 'a' LIKE 'A'"), 1L);
        db.execSQL("PRAGMA case_sensitive_like = 1");
        same(number(db, "SELECT 'a' LIKE 'A'"), 0L);
        db.execPerConnectionSQL("PRAGMA case_sensitive_like = 0", null);
        same(elsewhere(() -> number(db, "SELECT 'b' LIKE 'B'")), 1L);

        db.execSQL("CREATE TABLE child (parent REFERENCES n (x))");
        db.execSQL("CREATE UNIQUE INDEX n_x ON n (x)");
        db.setForeignKeyConstraintsEnabled(true);
        fails(SQLiteConstraintException.class, () -> db.execSQL("INSERT INTO child VALUES (77)"));
        same(number(db, "SELECT foreign_keys FROM pragma_foreign_keys"), 1L);

        db.setMaxSqlCacheSize(1);
        for (int i = 0; i < 10; i++) same(number(db, "SELECT x + " + i + " FROM n"), (long) i);

        // A connection that cannot be set up is done without.
        db.execPerConnectionSQL("CREATE TABLE once (x)", null);
        same(elsewhere(() -> number(db, "SELECT x FROM n")), 0L);
        same(number(db, "SELECT count(*) FROM once"), 0L);
        db.close();
    }

    /** The names of a changed table's columns, asked for before the first row. */
    void schema() throws Exception {
        final SQLiteDatabase db = open("schema.db");
        final String all = "SELECT * FROM n";
        try (Cursor c = db.rawQuery(all, null)) {
            same(Arrays.toString(c.getColumnNames()), "[x]");
        }
        elsewhere(() -> number(db, all));
        db.execSQL("ALTER TABLE n ADD COLUMN y DEFAULT 1");
        try (Cursor c = db.rawQuery(all, null)) {
            same(c.getColumnIndex("y"), 1);
            same(c.moveToFirst() && c.getInt(1) == 1, true);
        }
        db.beginTransaction();
        db.execSQL("ALTER TABLE n ADD COLUMN z DEFAULT 2");
        same(elsewhere(() -> {
            try (Cursor c = db.rawQuery(all, null)) {
                return c.getColumnIndex("z");
            }
        }), -1);
        db.setTransactionSuccessful();
        db.endTransaction();
        try (Cursor c = db.rawQuery(all, null)) {
            same(c.getColumnIndex("z"), 2);
        }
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
        for (int i = 0; i < 500; i++) {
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

        final SQLiteDatabase again = open("modes.db");
        same(number(again, "SELECT count(*) FROM n"), 1L);
        again.execSQL("ATTACH DATABASE '" + mContext.getDatabasePath("second.db").getPath() + "' AS second");
        again.execSQL("CREATE TABLE IF NOT EXISTS second.s (x)");
        same(elsewhere(() -> number(again, "SELECT count(*) FROM s")), 0L);
        same(again.isWriteAheadLoggingEnabled(), true);
        same(again.isDatabaseIntegrityOk(), true);
        again.close();

        // Every other connection would find the file locked.
        final SQLiteDatabase exclusive = open("modes.db");
        same(DatabaseUtils.stringForQuery(exclusive, "PRAGMA locking_mode = EXCLUSIVE", null), "exclusive");
        exclusive.execSQL("UPDATE n SET x = 1");
        same(elsewhere(() -> number(exclusive, "SELECT x FROM n")), 1L);
        exclusive.close();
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
                            db.setCustomScalarFunction("same", s -> s);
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
