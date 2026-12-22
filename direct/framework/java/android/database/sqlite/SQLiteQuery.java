package android.database.sqlite;

import android.database.CursorWindow;
import android.os.CancellationSignal;

/** The statement of a cursor. */
public final class SQLiteQuery extends SQLiteProgram {
    private final CancellationSignal mCancellation;

    SQLiteQuery(SQLiteDatabase db, String query, CancellationSignal cancellation) {
        super(db, query, null, cancellation);
        mCancellation = cancellation;
    }

    /** Reads every row into `window`; the names of the columns. */
    String[] fill(CursorWindow window) {
        acquireReference();
        try {
            return mDatabase.query(mSql, mArgs, window, mCancellation);
        } finally {
            releaseReference();
        }
    }

    String[] columnNames() {
        return mDatabase.columnNames(mSql, mCancellation);
    }

    @Override
    public String toString() {
        return "SQLiteQuery: " + mSql;
    }
}
