package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.database.Cursor;
import android.database.DatabaseUtils;
import android.database.sqlite.SQLiteDatabase;
import java.io.File;
import java.io.FileOutputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Queries that read much of a database larger than SQLite's page cache (on Windows through a mapping of the file), while
 * the file gets smaller and larger, is written by others, replaced and deleted.
 */
final class LargeDatabaseTest {
    private static final int ROWS = 6000;
    // By date the rows are far apart in the file.
    private static final String FILL = "WITH RECURSIVE n(x) AS (SELECT ? UNION ALL SELECT x + 1 FROM n WHERE x < " + (ROWS - 1) + ") "
            + "INSERT INTO m SELECT x, x * 7919 % " + ROWS + ", printf('%0500d', x) FROM n";

    private final Context mContext;

    LargeDatabaseTest(Context context) {
        mContext = context;
    }

    void run() throws Exception {
        for (boolean wal : new boolean[] {false, true}) {
            for (boolean incremental : new boolean[] {false, true}) shrink(wal, incremental);
            replace(wal);
            threads(wal);
        }
    }

    private SQLiteDatabase open(File file, boolean wal) {
        return SQLiteDatabase.openDatabase(file.getPath(), null,
                SQLiteDatabase.CREATE_IF_NECESSARY | (wal ? SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING : 0));
    }

    private SQLiteDatabase create(File file, boolean wal, boolean incremental) {
        mContext.deleteDatabase(file.getName());
        same(file.exists(), false);
        file.getParentFile().mkdirs();
        final SQLiteDatabase db = open(file, wal);
        db.execSQL("PRAGMA synchronous = OFF");
        if (incremental) {
            db.execSQL("PRAGMA auto_vacuum = INCREMENTAL");
            db.execSQL("VACUUM");
        }
        db.execSQL("CREATE TABLE m (_id INTEGER PRIMARY KEY, date INTEGER, body TEXT)");
        db.execSQL("CREATE INDEX m_date ON m (date)");
        db.execSQL(FILL, new Object[] {0});
        checkpoint(db);
        return db;
    }

    private static void checkpoint(SQLiteDatabase db) {
        try (Cursor c = db.rawQuery("PRAGMA wal_checkpoint(TRUNCATE)", null)) {
            c.moveToFirst();
        }
    }

    /** Reads every row, in the order of the index and then in that of the table. */
    private static void all(SQLiteDatabase db, long rows) {
        final String want = rows + " " + rows * 500 + " " + rows * (rows - 1) / 2;
        for (String order : new String[] {"date", "_id"}) {
            same(DatabaseUtils.stringForQuery(db, "SELECT count(*) || ' ' || coalesce(sum(length(body)), 0) || ' ' || coalesce(sum(CAST(body AS INTEGER)), 0) FROM (SELECT body FROM m "
                    + "WHERE body NOT LIKE '%x%' ORDER BY " + order + ")", null), want);
        }
    }

    /** One connection makes the file smaller and larger, another one has read all of it and stays open. */
    private void shrink(boolean wal, boolean incremental) {
        final File file = mContext.getDatabasePath("large.db");
        final SQLiteDatabase db = create(file, wal, incremental);
        final SQLiteDatabase other = open(file, wal);
        for (int round = 0; round < 2; round++) {
            checkpoint(db);
            all(other, ROWS);
            all(db, ROWS);
            final long before = file.length();
            db.execSQL("DELETE FROM m WHERE _id >= 700");
            db.execSQL(incremental ? "PRAGMA incremental_vacuum" : "VACUUM");
            checkpoint(db);
            same(file.length() < before / 5, true);
            all(other, 700);
            db.execSQL(FILL, new Object[] {700});
            all(db, ROWS);
            all(other, ROWS);
        }
        same(DatabaseUtils.stringForQuery(other, "PRAGMA journal_mode", null), wal ? "wal" : "truncate");
        db.close();
        same(other.isDatabaseIntegrityOk(), true);
        other.close();
        same(mContext.deleteDatabase(file.getName()) && !file.exists(), true);
    }

    /** A backup is written over the file of a database that is still open, and moved to the place of one that was just closed. */
    private void replace(boolean wal) throws Exception {
        final File file = mContext.getDatabasePath("large.db");
        create(file, wal, false).close();
        final byte[] backup = Files.readAllBytes(file.toPath());
        SQLiteDatabase db = open(file, wal);
        db.execSQL("DELETE FROM m WHERE _id >= 1500");
        checkpoint(db);
        all(db, 1500);
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(backup);
        }
        db.close();
        db = open(file, wal);
        all(db, ROWS);
        same(db.isDatabaseIntegrityOk(), true);
        db.execSQL("DELETE FROM m");
        db.close();
        final File moved = new File(file + ".backup");
        Files.write(moved.toPath(), backup);
        Files.move(moved.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING);
        db = open(file, wal);
        all(db, ROWS);
        db.close();
        // The same name again, for another database.
        same(mContext.deleteDatabase(file.getName()), true);
        db = open(file, wal);
        db.execSQL("CREATE TABLE m (_id INTEGER PRIMARY KEY, date INTEGER, body TEXT)");
        all(db, 0);
        db.close();
        mContext.deleteDatabase(file.getName());
    }

    /** Each transaction leaves the rows' sum as it was, and every read finds it so. */
    private void threads(boolean wal) throws Exception {
        final File file = mContext.getDatabasePath("large.db");
        final SQLiteDatabase db = create(file, wal, false);
        final SQLiteDatabase other = open(file, wal);
        for (SQLiteDatabase d : new SQLiteDatabase[] {db, other}) d.execSQL("PRAGMA synchronous = OFF");
        final AtomicBoolean stop = new AtomicBoolean();
        final Throwable[] failures = new Throwable[3];
        final Thread[] readers = new Thread[failures.length];
        for (int t = 0; t < readers.length; t++) {
            final int me = t;
            readers[t] = new Thread(() -> {
                try {
                    while (!stop.get()) all(me == 0 ? db : other, ROWS);
                } catch (Throwable e) {
                    failures[me] = e;
                }
            });
            readers[t].start();
        }
        try {
            for (int i = 0; i < 8; i++) {
                db.beginTransaction();
                try {
                    db.execSQL("DELETE FROM m WHERE _id >= ?", new Object[] {i * 700});
                    db.execSQL(FILL, new Object[] {i * 700});
                    if (i % 4 != 3) db.setTransactionSuccessful();
                } finally {
                    db.endTransaction();
                }
                if (i % 3 == 2) checkpoint(db);
            }
        } finally {
            stop.set(true);
            for (Thread t : readers) t.join();
        }
        for (Throwable e : failures) if (e != null) throw new AssertionError("a reader failed: " + e, e);
        all(db, ROWS);
        same(db.isDatabaseIntegrityOk(), true);
        db.close();
        other.close();
        mContext.deleteDatabase(file.getName());
    }
}
