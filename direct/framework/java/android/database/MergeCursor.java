package android.database;

/** Several cursors one after the other. */
public class MergeCursor extends AbstractCursor {
    private final Cursor[] mCursors;
    private Cursor mCursor;

    public MergeCursor(Cursor[] cursors) {
        mCursors = cursors;
        mCursor = cursors[0];
        for (Cursor c : cursors) {
            if (c == null) continue;
            c.registerDataSetObserver(new DataSetObserver() {
                @Override
                public void onChanged() {
                    mPos = -1;
                }

                @Override
                public void onInvalidated() {
                    mPos = -1;
                }
            });
        }
    }

    @Override
    public int getCount() {
        int count = 0;
        for (Cursor c : mCursors) if (c != null) count += c.getCount();
        return count;
    }

    @Override
    public boolean onMove(int oldPosition, int newPosition) {
        mCursor = null;
        int start = 0;
        for (Cursor c : mCursors) {
            if (c == null) continue;
            if (newPosition < start + c.getCount()) {
                mCursor = c;
                return c.moveToPosition(newPosition - start);
            }
            start += c.getCount();
        }
        return false;
    }

    @Override
    public String getString(int column) {
        return mCursor.getString(column);
    }

    @Override
    public short getShort(int column) {
        return mCursor.getShort(column);
    }

    @Override
    public int getInt(int column) {
        return mCursor.getInt(column);
    }

    @Override
    public long getLong(int column) {
        return mCursor.getLong(column);
    }

    @Override
    public float getFloat(int column) {
        return mCursor.getFloat(column);
    }

    @Override
    public double getDouble(int column) {
        return mCursor.getDouble(column);
    }

    @Override
    public int getType(int column) {
        return mCursor.getType(column);
    }

    @Override
    public boolean isNull(int column) {
        return mCursor.isNull(column);
    }

    @Override
    public byte[] getBlob(int column) {
        return mCursor.getBlob(column);
    }

    @Override
    public String[] getColumnNames() {
        return mCursor != null ? mCursor.getColumnNames() : new String[0];
    }

    @Override
    public void deactivate() {
        for (Cursor c : mCursors) if (c != null) c.deactivate();
        super.deactivate();
    }

    @Override
    public void close() {
        for (Cursor c : mCursors) if (c != null) c.close();
        super.close();
    }

    @Override
    public void registerContentObserver(ContentObserver observer) {
        for (Cursor c : mCursors) if (c != null) c.registerContentObserver(observer);
    }

    @Override
    public void unregisterContentObserver(ContentObserver observer) {
        for (Cursor c : mCursors) if (c != null) c.unregisterContentObserver(observer);
    }

    @Override
    public void registerDataSetObserver(DataSetObserver observer) {
        for (Cursor c : mCursors) if (c != null) c.registerDataSetObserver(observer);
    }

    @Override
    public void unregisterDataSetObserver(DataSetObserver observer) {
        for (Cursor c : mCursors) if (c != null) c.unregisterDataSetObserver(observer);
    }

    @Override
    public boolean requery() {
        for (Cursor c : mCursors) if (c != null && !c.requery()) return false;
        return true;
    }
}
