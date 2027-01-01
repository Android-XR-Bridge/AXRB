package android.database.sqlite;

import android.os.CancellationSignal;

/** An SQL statement with its arguments. Not for several threads at once. */
public abstract class SQLiteProgram extends SQLiteClosable {
    final SQLiteDatabase mDatabase;
    final String mSql;
    final Object[] mArgs;

    SQLiteProgram(SQLiteDatabase db, String sql, Object[] args, CancellationSignal cancellation) {
        mDatabase = db;
        mSql = sql.trim();
        mArgs = new Object[db.parameterCount(mSql, cancellation)];
        if (args != null) {
            if (args.length > mArgs.length) {
                throw new IllegalArgumentException("Too many bind arguments.  " + args.length + " arguments were provided but the statement needs "
                        + mArgs.length + " arguments.");
            }
            System.arraycopy(args, 0, mArgs, 0, args.length);
        }
    }

    @Deprecated
    public final int getUniqueId() {
        return -1;
    }

    private void bind(int index, Object value) {
        if (index < 1 || index > mArgs.length) {
            throw new IllegalArgumentException("Cannot bind argument at index " + index + " because the index is out of range.  The statement has "
                    + mArgs.length + " parameters.");
        }
        mArgs[index - 1] = value;
    }

    private static <T> T given(T value, int index) {
        if (value == null) throw new IllegalArgumentException("the bind value at index " + index + " is null");
        return value;
    }

    public void bindNull(int index) {
        bind(index, null);
    }

    public void bindLong(int index, long value) {
        bind(index, value);
    }

    public void bindDouble(int index, double value) {
        bind(index, value);
    }

    public void bindString(int index, String value) {
        bind(index, given(value, index));
    }

    public void bindBlob(int index, byte[] value) {
        bind(index, given(value, index));
    }

    public void clearBindings() {
        java.util.Arrays.fill(mArgs, null);
    }

    public void bindAllArgsAsStrings(String[] args) {
        if (args == null) return;
        for (int i = args.length; i > 0; i--) bindString(i, args[i - 1]);
    }

    @Override
    protected void onAllReferencesReleased() {
        clearBindings();
    }
}
