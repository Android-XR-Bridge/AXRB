package axrb.test.platform;

import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.DatabaseUtils;
import android.database.sqlite.SQLiteDatabase;
import android.database.sqlite.SQLiteStatement;
import android.os.CancellationSignal;
import android.os.OperationCanceledException;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.Random;
import java.util.TreeMap;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/**
 * Random programs of three threads that use one database with write-ahead logging, step by step against a model of what Android
 * promises: a thread sees its own transaction, and otherwise what was committed when its statement began. Writers wait for each
 * other. Reads wait for a transaction only where they need the connection that writes.
 *
 * In half of the programs, the serial ones, nobody reads during another thread's transaction. Their results do not depend on the
 * number of connections: `digest` is the same with one.
 */
final class DatabasePrograms {
    private static final int THREADS = 3;
    private static final int STEPS = 40;
    private static final String ENDLESS =
            "SELECT count(*) FROM (WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c LIMIT 2000000000) SELECT x FROM c)";

    /** What the file holds, or a transaction sees. */
    private static final class State {
        TreeMap<Integer, Integer> rows = new TreeMap<>();
        int columns = 2;
        int inserted;  // Counted by a trigger.
        int temporary = -1;  // Rows of the temporary table with the name of a normal one, -1 without it.
        int version;

        State copy() {
            final State s = new State();
            s.rows = new TreeMap<>(rows);
            s.columns = columns;
            s.inserted = inserted;
            s.temporary = temporary;
            s.version = version;
            return s;
        }

        long sum() {
            long sum = 0;
            for (int v : rows.values()) sum += v;
            return sum;
        }

        String from(int id) {
            return rows.tailMap(id).toString();
        }
    }

    private static final class Transaction {
        boolean successful;
        boolean childFailed;
        State savepoint;
    }

    private static final class OpenCursor {
        Cursor cursor;
        int from;
        String rows;  // Null until it is read for the first time.
    }

    /** A step that waits for the transaction of another thread. */
    private static final class Waiting {
        volatile boolean started;
        int thread;
        String what;
        Future<String> result;
        Callable<String> model;
    }

    static long digest;

    private final Random mRandom;
    private final boolean mSerial;
    private final Context mContext;
    private final String mName;
    private final ExecutorService[] mThreads;
    private final Thread[] mWorkers;
    private final List<String> mLog = new ArrayList<>();
    private final List<OpenCursor> mCursors = new ArrayList<>();
    private SQLiteDatabase mDb;
    private SQLiteDatabase mSecond;  // The same file, opened again.
    private long mDigest;

    // The model.
    private State mCommitted = new State();
    private State mCurrent;
    private final ArrayDeque<Transaction> mTransactions = new ArrayDeque<>();
    private int mOwner = -1;
    private Waiting mWaiting;
    private boolean mWal = true;
    private boolean mOneConnection;  // Something happened that belongs to one connection.
    private boolean mEverTemporary;
    private long mChanges;
    private long mTotalChanges;
    private long mLastId;

    private DatabasePrograms(Context context, String name, long seed, ExecutorService[] threads, Thread[] workers) {
        mContext = context;
        mName = name;
        mRandom = new Random(seed);
        mSerial = seed % 2 == 0;
        mThreads = threads;
        mWorkers = workers;
    }

    /** Runs the programs "from:to", several at a time. With one connection only the serial ones. */
    static void run(Context context, String programs) throws Exception {
        final int from = Integer.parseInt(programs.split(":")[0]);
        final int to = Integer.parseInt(programs.split(":")[1]);
        final boolean overlapping = !"0".equals(System.getenv("AXRB_DIRECT_SQLITE_READERS"));
        final int lanes = 4;
        final Thread[] all = new Thread[lanes];
        final Throwable[] failures = new Throwable[lanes];
        final long[] digests = new long[lanes];
        for (int l = 0; l < lanes; l++) {
            final int lane = l;
            (all[l] = new Thread(() -> {
                final ExecutorService[] threads = new ExecutorService[THREADS];
                final Thread[] workers = new Thread[THREADS];
                for (int t = 0; t < THREADS; t++) {
                    final int me = t;
                    threads[t] = Executors.newSingleThreadExecutor(task -> workers[me] = new Thread(task, "program" + lane + "." + me));
                }
                try {
                    for (int seed = from + lane; seed < to; seed += lanes) {
                        if (!overlapping && seed % 2 != 0) continue;
                        final DatabasePrograms p = new DatabasePrograms(context, "programs" + lane + ".db", seed, threads, workers);
                        try {
                            p.run();
                        } catch (Throwable e) {
                            throw new AssertionError("program " + seed + ": " + e.getMessage() + " after " + p.mLog, e);
                        }
                        if (p.mSerial) digests[lane] = digests[lane] * 31 + p.mDigest;
                    }
                } catch (Throwable e) {
                    failures[lane] = e;
                } finally {
                    for (ExecutorService t : threads) t.shutdown();
                }
            })).start();
        }
        for (Thread t : all) t.join();
        for (Throwable e : failures) if (e != null) throw new AssertionError(e.getMessage(), e);
        digest = 0;
        for (long d : digests) digest = digest * 31 + d;
    }

    // --- running ------------------------------------------------------------------

    private Future<String> start(int thread, Callable<String> real) {
        return mThreads[thread].submit(() -> {
            try {
                return real.call();
            } catch (OperationCanceledException e) {
                return "canceled";
            }
        });
    }

    private void check(int thread, String what, Future<String> result, Callable<String> model) throws Exception {
        String got;
        try {
            got = result.get(20, TimeUnit.SECONDS);
        } catch (TimeoutException e) {
            final StringBuilder at = new StringBuilder();
            for (StackTraceElement s : mWorkers[thread].getStackTrace()) at.append(s.getMethodName()).append(':').append(s.getLineNumber()).append(' ');
            got = "hangs at " + at;
        } catch (ExecutionException e) {
            got = "" + e.getCause();
        }
        final String want = model.call();
        mLog.add(thread + " " + what + " = " + got);
        if (!got.equals(want)) throw new AssertionError("thread " + thread + ", " + what + ": got <" + got + ">, want <" + want + ">");
        mDigest = mDigest * 31 + got.hashCode();
    }

    /** One step. `main`: it needs the connection that writes, and waits for another thread's transaction. */
    private void step(int thread, String what, boolean main, Callable<String> real, Callable<String> model) throws Exception {
        if (main && mOwner >= 0 && mOwner != thread) {
            final Waiting waiting = mWaiting = new Waiting();
            mWaiting.thread = thread;
            mWaiting.what = what;
            mWaiting.model = model;
            mWaiting.result = start(thread, () -> {
                waiting.started = true;
                return real.call();
            });
            mLog.add(thread + " " + what + " waits");
            final long start = System.nanoTime();
            while (!waiting.started || mWorkers[thread].getState() != Thread.State.WAITING) {
                if (mWaiting.result.isDone()) throw new AssertionError("thread " + thread + ", " + what + " did not wait: " + mWaiting.result.get());
                if (System.nanoTime() - start > 20_000_000_000L) throw new AssertionError("thread " + thread + " neither waits nor ends");
                Thread.onSpinWait();
            }
            // It is in the database's queue.
            return;
        }
        check(thread, what, start(thread, real), model);
        letGo();
    }

    /** The step that waited, once no transaction is in its way. */
    private void letGo() throws Exception {
        if (mWaiting == null || mOwner >= 0) return;
        final Waiting w = mWaiting;
        mWaiting = null;
        check(w.thread, w.what, w.result, w.model);
    }

    private State view(int thread) {
        return mOwner == thread ? mCurrent : mCommitted;
    }

    private boolean readsNeedMain() {
        return mOneConnection || !mWal;
    }

    // --- programs -----------------------------------------------------------------

    private void run() throws Exception {
        mContext.deleteDatabase(mName);
        mDb = mContext.openOrCreateDatabase(mName, Context.MODE_ENABLE_WRITE_AHEAD_LOGGING, null);
        mDb.execSQL("PRAGMA synchronous = OFF");
        mDb.execSQL("CREATE TABLE t (_id INTEGER PRIMARY KEY, v INTEGER)");
        mDb.execSQL("CREATE INDEX t_v ON t (v)");
        mDb.execSQL("CREATE TABLE inserted (n INTEGER)");
        mDb.execSQL("INSERT INTO inserted VALUES (0)");
        mDb.execSQL("CREATE TRIGGER t_inserted AFTER INSERT ON t BEGIN UPDATE inserted SET n = n + 1; END");
        mDb.execSQL("CREATE TABLE shadow (x)");
        mDb.execSQL("INSERT INTO shadow VALUES (1), (2), (3)");
        mChanges = 3;
        mLastId = 3;
        mTotalChanges = DatabaseUtils.longForQuery(mDb, "SELECT total_changes()", null);
        for (int i = 0; i < STEPS; i++) {
            int thread = mRandom.nextInt(THREADS);
            if (mWaiting != null && mWaiting.thread == thread) thread = mOwner;
            // Transactions end, so that others get on.
            if (mOwner >= 0 && mRandom.nextInt(4) == 0) thread = mOwner;
            randomStep(thread);
        }
        while (mOwner >= 0) end(mOwner, mRandom.nextBoolean());
        for (OpenCursor c : mCursors) c.cursor.close();
        if (mSecond != null) mSecond.close();
        close();
    }

    private void randomStep(int w) throws Exception {
        final boolean others = mOwner >= 0 && mOwner != w;
        final boolean mayWait = !others || mWaiting == null;
        final int arg = mRandom.nextInt(12);
        switch (mRandom.nextInt(32)) {
            case 0: case 1: case 2: case 3:
                if (mayWait) begin(w, mRandom.nextInt(3));
                break;
            case 4: case 5: case 6: case 7:
                if (mOwner == w) end(w, mRandom.nextInt(4) > 0);
                break;
            case 8: case 9: case 10: case 11: case 12: case 13:
                if (mayWait) write(w, mRandom.nextInt(7), arg, mRandom.nextInt(100));
                break;
            case 14: case 15: case 16: case 17: case 18: case 19:
                final int kind = mRandom.nextInt(7);
                if (others && (mSerial || (readsNeedMain() || kind == 6 && mEverTemporary) && mWaiting != null)) break;
                read(w, kind, arg);
                break;
            case 20: case 21:
                if (mayWait) mainRead(w, mRandom.nextInt(6));
                break;
            case 22:
                if (mayWait) tables(w, mRandom.nextInt(3));
                break;
            case 23:
                if (mayWait) setting(w, mRandom.nextInt(24));
                break;
            case 24:
                savepoint(w);
                break;
            case 25: case 26: case 27:
                if (others && (mSerial || readsNeedMain() && mWaiting != null)) break;
                cursor(w, arg);
                break;
            case 28:
                cancel(w, others);
                break;
            case 29:
                second(w, arg);
                break;
            case 30:
                yield(w);
                break;
            default:
                if (mOwner < 0 && mSecond == null) journal(w);
                break;
        }
    }

    private void begin(int w, int kind) throws Exception {
        step(w, "begin " + kind, true, () -> {
            if (kind == 0) mDb.beginTransaction();
            if (kind == 1) mDb.beginTransactionNonExclusive();
            if (kind == 2) mDb.beginTransactionReadOnly();
            return "" + mDb.inTransaction();
        }, () -> {
            if (mTransactions.isEmpty()) mCurrent = mCommitted.copy();
            mOwner = w;
            mTransactions.push(new Transaction());
            return "true";
        });
    }

    private void end(int w, boolean successful) throws Exception {
        step(w, successful ? "commit" : "roll back", true, () -> {
            if (successful) mDb.setTransactionSuccessful();
            mDb.endTransaction();
            return "" + mDb.inTransaction();
        }, () -> {
            modelEnd(successful);
            return "" + (mOwner == w);
        });
    }

    private void modelEnd(boolean successful) {
        final boolean commit = !mTransactions.pop().childFailed && successful;
        if (!mTransactions.isEmpty()) {
            if (!commit) mTransactions.peek().childFailed = true;
            return;
        }
        if (commit) mCommitted = mCurrent;
        mCurrent = null;
        mOwner = -1;
    }

    private String modelInsert(State s, Integer id, int v, boolean replace) {
        final int row = id != null ? id : s.rows.isEmpty() ? 1 : s.rows.lastKey() + 1;
        if (!replace && s.rows.containsKey(row)) {
            mChanges = 0;
            return "-1";
        }
        s.rows.put(row, v);
        s.inserted++;
        mChanges = 1;
        mTotalChanges += 2;
        mLastId = row;
        return "" + row;
    }

    private void write(int w, int kind, int id, int v) throws Exception {
        final ContentValues values = new ContentValues();
        values.put("v", v);
        if (kind == 1 || kind == 2) values.put("_id", id);
        step(w, "write " + kind + " " + id + " " + v, true, () -> {
            switch (kind) {
                case 0: return "" + mDb.insert("t", null, values);
                case 1: return "" + mDb.replace("t", null, values);
                case 2: return "" + mDb.insertWithOnConflict("t", null, values, SQLiteDatabase.CONFLICT_IGNORE);
                case 3: return "" + mDb.update("t", values, "_id >= ?", new String[] {"" + id});
                case 4: return "" + mDb.delete("t", "_id = ?", new String[] {"" + id});
                case 5:
                    mDb.execSQL("UPDATE t SET v = v + 1");
                    // On the thread that wrote, right after it.
                    return "" + DatabaseUtils.longForQuery(mDb, "SELECT coalesce(sum(v), 0) FROM t", null);
                default:
                    try (SQLiteStatement s = mDb.compileStatement("INSERT INTO t (v) VALUES (?)")) {
                        s.bindLong(1, v);
                        return "" + s.executeInsert();
                    }
            }
        }, () -> {
            final State s = view(w);
            if (kind == 0 || kind == 6) return modelInsert(s, null, v, false);
            if (kind == 1 || kind == 2) return modelInsert(s, id, v, kind == 1);
            long changed = 0;
            if (kind == 3) {
                for (var e : s.rows.tailMap(id).entrySet()) e.setValue(v);
                changed = s.rows.tailMap(id).size();
            } else if (kind == 4) {
                changed = s.rows.remove(id) != null ? 1 : 0;
            } else {
                for (var e : s.rows.entrySet()) e.setValue(e.getValue() + 1);
                changed = s.rows.size();
            }
            mChanges = changed;
            mTotalChanges += changed;
            return "" + (kind == 5 ? s.sum() : changed);
        });
    }

    private static String rows(Cursor c) {
        final TreeMap<Integer, Integer> rows = new TreeMap<>();
        for (boolean more = c.moveToFirst(); more; more = c.moveToNext()) rows.put(c.getInt(0), c.getInt(1));
        return rows.toString();
    }

    private void read(int w, int kind, int id) throws Exception {
        step(w, "read " + kind + " " + id, readsNeedMain() || kind == 6 && mEverTemporary, () -> {
            switch (kind) {
                case 0: return "" + DatabaseUtils.longForQuery(mDb, "SELECT coalesce(sum(v), 0) FROM t", null);
                case 1:
                    try (Cursor c = mDb.query("t", null, "_id >= ?", new String[] {"" + id}, null, null, null)) {
                        return rows(c);
                    }
                case 2:
                    try (Cursor c = mDb.rawQuery("SELECT * FROM t", null)) {
                        return "" + c.getColumnNames().length;  // Before the first row.
                    }
                case 3: return "" + DatabaseUtils.queryNumEntries(mDb, "t", "v > ?", new String[] {"50"});
                case 4: return "" + DatabaseUtils.longForQuery(mDb, "SELECT n FROM inserted", null);
                case 5:
                    try (SQLiteStatement s = mDb.compileStatement("SELECT v FROM t WHERE _id = " + id)) {
                        return "" + s.simpleQueryForLong();
                    } catch (android.database.sqlite.SQLiteDoneException e) {
                        return "no row";
                    }
                default: return "" + DatabaseUtils.queryNumEntries(mDb, "shadow");
            }
        }, () -> {
            final State s = view(w);
            switch (kind) {
                case 0: return "" + s.sum();
                case 1: return s.from(id);
                case 2: return "" + s.columns;
                case 3: return "" + s.rows.values().stream().filter(v -> v > 50).count();
                case 4: return "" + s.inserted;
                case 5: return s.rows.containsKey(id) ? "" + s.rows.get(id) : "no row";
                default: return "" + (s.temporary >= 0 ? s.temporary : 3);
            }
        });
    }

    /** What only the connection that writes can tell. */
    private void mainRead(int w, int kind) throws Exception {
        final String[] sql = {"SELECT changes()", "SELECT last_insert_rowid()", "select Total_Changes ()", "PRAGMA user_version",
                "SELECT count(*) FROM pragma_table_info('t')", "SELECT count(*) FROM sqlite_temp_master"};
        step(w, sql[kind], true, () -> "" + DatabaseUtils.longForQuery(mDb, sql[kind], null), () -> {
            final State s = view(w);
            return "" + new long[] {mChanges, mLastId, mTotalChanges, s.version, s.columns, s.temporary >= 0 ? 1 : 0}[kind];
        });
    }

    private void tables(int w, int kind) throws Exception {
        if (kind == 0) {
            final String column = "c" + mRandom.nextInt(1_000_000_000);
            step(w, "add a column", true, () -> {
                mDb.execSQL("ALTER TABLE t ADD COLUMN " + column + " DEFAULT 1");
                return "";
            }, () -> {
                view(w).columns++;
                return "";
            });
        } else if (kind == 1) {
            step(w, "temporary table", true, () -> {
                mDb.execSQL("DROP TABLE IF EXISTS temp.shadow");
                mDb.execSQL("create temporary table Shadow (x)");
                mDb.execSQL("INSERT INTO shadow VALUES (1)");
                return "";
            }, () -> {
                view(w).temporary = 1;
                mChanges = 1;
                mTotalChanges++;
                mLastId = 1;
                return "";
            });
            mEverTemporary = true;  // Also for whoever reads before this thread commits.
        } else {
            step(w, "drop temporary table", true, () -> {
                mDb.execSQL("DROP TABLE IF EXISTS temp.shadow");
                return "";
            }, () -> {
                view(w).temporary = -1;
                return "";
            });
        }
    }

    private void setting(int w, int kind) throws Exception {
        final boolean inside = mOwner == w;
        if (kind < 6) {
            final int version = mRandom.nextInt(100);
            step(w, "version " + version, true, () -> {
                mDb.setVersion(version);
                return "" + mDb.getVersion();
            }, () -> "" + (view(w).version = version));
        } else if (kind < 14) {
            final String sql = new String[] {"PRAGMA cache_size = -500", "PRAGMA temp_store = MEMORY", "PRAGMA foreign_keys = ON",
                    "PRAGMA recursive_triggers = ON", "PRAGMA wal_autocheckpoint = 10", "ANALYZE", "PRAGMA optimize", "PRAGMA case_sensitive_like = 0"}[kind - 6];
            // SQLite refuses this one during a transaction, and drops the temporary tables with it.
            if (sql.contains("temp_store") && (inside || mOwner >= 0 || mEverTemporary)) return;
            step(w, sql, true, () -> {
                mDb.execSQL(sql);
                // Of no interest, and it depends on what ANALYZE finds.
                mDb.execSQL("INSERT INTO inserted SELECT 1 WHERE 0");
                return "";
            }, () -> {
                mChanges = 0;
                if (sql.contains("like")) mOneConnection = true;
                return "";
            });
        } else if (kind < 18) {
            step(w, "cache " + kind, true, () -> {
                mDb.setMaxSqlCacheSize((kind - 14) * 4);
                return "";
            }, () -> "");
        } else if (kind == 18) {
            step(w, "function", true, () -> {
                mDb.setCustomScalarFunction("twice", s -> s + DatabaseUtils.longForQuery(mDb, "SELECT coalesce(sum(v), 0) FROM t", null));
                return DatabaseUtils.stringForQuery(mDb, "SELECT twice('sum ')", null);
            }, () -> {
                mOneConnection = true;
                return "sum " + view(w).sum();
            });
        } else if (kind < 21 && !inside) {
            step(w, "attach", true, () -> {
                mDb.execSQL("ATTACH ':memory:' AS other");
                mDb.execSQL("CREATE TABLE other.o (x)");
                final long rows = DatabaseUtils.queryNumEntries(mDb, "o");
                mDb.execSQL("DETACH other");
                return "" + rows;
            }, () -> {
                mOneConnection = true;
                return "0";
            });
        } else if (kind == 21 && !inside) {
            step(w, "savepoint without a transaction", true, () -> {
                mDb.execSQL("SAVEPOINT s");
                mDb.execSQL("UPDATE t SET v = v + 1000");
                final long sum = DatabaseUtils.longForQuery(mDb, "SELECT coalesce(sum(v), 0) FROM t", null);
                mDb.execSQL("ROLLBACK TO s");
                mDb.execSQL("RELEASE s");
                return "" + sum;
            }, () -> {
                mOneConnection = true;
                mChanges = mCommitted.rows.size();
                mTotalChanges += mChanges;
                return "" + (mCommitted.sum() + 1000L * mCommitted.rows.size());
            });
        } else if (kind == 22) {
            step(w, "checkpoint", true, () -> {
                try (Cursor c = mDb.rawQuery("PRAGMA wal_checkpoint(PASSIVE)", null)) {
                    c.getCount();
                } catch (android.database.sqlite.SQLiteException e) {
                    // Not during a transaction.
                }
                return "";
            }, () -> "");
        }
    }

    /** Inside a transaction. */
    private void savepoint(int w) throws Exception {
        if (mOwner != w) return;
        final Transaction t = mTransactions.peek();
        final String name = "s" + mTransactions.size();
        if (t.savepoint == null) {
            step(w, "savepoint", true, () -> {
                mDb.execSQL("SAVEPOINT " + name);
                return "";
            }, () -> {
                t.savepoint = mCurrent.copy();
                return "";
            });
        } else {
            step(w, "back to the savepoint", true, () -> {
                mDb.execSQL("ROLLBACK TO " + name);
                return "" + DatabaseUtils.longForQuery(mDb, "SELECT coalesce(sum(v), 0) FROM t", null);
            }, () -> {
                mCurrent = t.savepoint.copy();
                return "" + mCurrent.sum();
            });
        }
    }

    private void cursor(int w, int id) throws Exception {
        final int which = mRandom.nextInt(3);
        // A cursor is for one thread at a time.
        if (mWaiting != null && mWaiting.what.contains("cursor")) return;
        if (which >= mCursors.size()) {
            final OpenCursor c = new OpenCursor();
            c.from = id;
            step(w, "open a cursor", readsNeedMain(), () -> {
                c.cursor = mDb.rawQuery("SELECT _id, v FROM t WHERE _id >= ?", new String[] {"" + id});
                return "";
            }, () -> {
                mCursors.add(c);
                return "";
            });
            return;
        }
        final OpenCursor c = mCursors.get(which);
        final int what = mRandom.nextInt(5);
        if (what == 0) {
            mCursors.remove(c);
            step(w, "close a cursor", false, () -> {
                c.cursor.close();
                return "";
            }, () -> "");
            return;
        }
        final boolean again = what == 1;
        // Its rows stay what they were at first, whatever is written.
        step(w, (again ? "requery cursor " : "cursor ") + which, (c.rows == null || again) && readsNeedMain(), () -> {
            if (again) c.cursor.requery();
            return rows(c.cursor);
        }, () -> {
            if (c.rows == null || again) c.rows = view(w).from(c.from);
            return c.rows;
        });
    }

    private void cancel(int w, boolean others) throws Exception {
        if (others && (mSerial || readsNeedMain())) return;
        final CancellationSignal signal = new CancellationSignal();
        if (mRandom.nextBoolean()) signal.cancel();
        final Future<String> endless = start(w, () -> {
            try (Cursor c = mDb.rawQuery(ENDLESS, null, signal)) {
                return "" + c.getCount();
            }
        });
        signal.cancel();
        check(w, "canceled query", endless, () -> "canceled");
    }

    private void second(int w, int id) throws Exception {
        if (mSecond == null) {
            if (!mWal || mOwner >= 0) return;
            mSecond = mContext.openOrCreateDatabase(mName, Context.MODE_ENABLE_WRITE_AHEAD_LOGGING, null);
            mSecond.execSQL("PRAGMA synchronous = OFF");
        }
        final boolean write = mOwner < 0 && mRandom.nextBoolean();
        step(w, (write ? "write" : "read") + " through the second " + id, false, () -> {
            if (write) mSecond.execSQL("REPLACE INTO t (_id, v) VALUES (" + id + ", 7)");
            try (Cursor c = mSecond.rawQuery("SELECT _id, v FROM t", null)) {
                return rows(c);
            }
        }, () -> {
            if (write) {
                mCommitted.rows.put(id, 7);
                mCommitted.inserted++;
            }
            return mCommitted.rows.toString();
        });
    }

    private void yield(int w) throws Exception {
        if (mOwner != w || mTransactions.size() > 1 || mTransactions.peek().childFailed) return;
        final Waiting waiting = mWaiting;
        // Whoever begins a transaction would have to end it first.
        if (waiting != null && (waiting.what.startsWith("begin") || waiting.what.startsWith("savepoint"))) return;
        check(w, "yield", start(w, () -> "" + mDb.yieldIfContendedSafely()), () -> "" + (waiting != null));
        // Two statements, like those of a query and its parameters, may find the next transaction between them.
        if (waiting != null) end(w, true);
    }

    private void journal(int w) throws Exception {
        final boolean wal = !mWal;
        step(w, wal ? "write-ahead logging" : "no write-ahead logging", true, () -> {
            if (wal) {
                mDb.enableWriteAheadLogging();
            } else {
                mDb.disableWriteAheadLogging();
            }
            return "" + mDb.isWriteAheadLoggingEnabled();
        }, () -> "" + (mWal = wal));
    }

    /** While another thread reads. */
    private void close() throws Exception {
        final String sum = "" + mCommitted.sum();
        final Future<String> read = start(0, () -> {
            for (int i = 0; i < 3; i++) {
                final String got;
                try {
                    got = "" + DatabaseUtils.longForQuery(mDb, "SELECT coalesce(sum(v), 0) FROM t", null);
                } catch (IllegalStateException e) {
                    return sum;  // It is closed.
                }
                if (!got.equals(sum)) return got;
            }
            return sum;
        });
        if (mRandom.nextBoolean()) Thread.yield();
        mDb.close();
        check(0, "read during close()", read, () -> sum);
        if (mDb.isOpen() || !mContext.deleteDatabase(mName)) throw new AssertionError("something keeps the file open");
    }
}
