package android.database.sqlite;

import android.os.ParcelFileDescriptor;
import java.io.FileOutputStream;
import java.io.IOException;

/** A statement that returns no rows, or one value. */
public final class SQLiteStatement extends SQLiteProgram {
    SQLiteStatement(SQLiteDatabase db, String sql, Object[] args) {
        super(db, sql, args, null);
    }

    public void execute() {
        run(SQLiteDatabase.RESULT_NONE);
    }

    /** How many rows it changed. */
    public int executeUpdateDelete() {
        return ((Long) run(SQLiteDatabase.RESULT_CHANGES)).intValue();
    }

    /** The row it inserted, -1 if none. */
    public long executeInsert() {
        return (Long) run(SQLiteDatabase.RESULT_INSERTED);
    }

    public long simpleQueryForLong() {
        return (Long) run(SQLiteDatabase.RESULT_LONG);
    }

    public String simpleQueryForString() {
        return (String) run(SQLiteDatabase.RESULT_STRING);
    }

    public ParcelFileDescriptor simpleQueryForBlobFileDescriptor() {
        final byte[] blob = (byte[]) run(SQLiteDatabase.RESULT_BLOB);
        if (blob == null) return null;
        try {
            final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
            new Thread(() -> {
                try (FileOutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
                    out.write(blob);
                } catch (IOException e) {
                    // The reader closed its end.
                }
            }, "blob").start();
            return pipe[0];
        } catch (IOException e) {
            throw new SQLiteException("cannot hand out the blob", e);
        }
    }

    private Object run(int result) {
        acquireReference();
        try {
            return mDatabase.execute(mSql, mArgs, result);
        } finally {
            releaseReference();
        }
    }

    @Override
    public String toString() {
        return "SQLiteProgram: " + mSql;
    }
}
