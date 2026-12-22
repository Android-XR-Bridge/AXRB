package android.database.sqlite;

import android.database.AbstractWindowedCursor;
import android.database.CursorWindow;
import java.util.HashMap;

/** The rows of a query, read when they are first needed. */
public class SQLiteCursor extends AbstractWindowedCursor {
    private final SQLiteCursorDriver mDriver;
    private final SQLiteQuery mQuery;
    private String[] mColumns;
    private HashMap<String, Integer> mColumnIndices;
    private boolean mFilled;

    @Deprecated
    public SQLiteCursor(SQLiteDatabase db, SQLiteCursorDriver driver, String editTable, SQLiteQuery query) {
        this(driver, editTable, query);
    }

    public SQLiteCursor(SQLiteCursorDriver driver, String editTable, SQLiteQuery query) {
        if (query == null) throw new IllegalArgumentException("query object cannot be null");
        mDriver = driver;
        mQuery = query;
    }

    public SQLiteDatabase getDatabase() {
        return mQuery.mDatabase;
    }

    private void fill() {
        if (mFilled) return;
        if (mWindow == null) mWindow = new CursorWindow(getDatabase().getPath());
        mColumns = mQuery.fill(mWindow);
        mFilled = true;
    }

    @Override
    public boolean onMove(int oldPosition, int newPosition) {
        fill();
        return true;
    }

    @Override
    public int getCount() {
        if (!mClosed) fill();
        return mWindow == null ? 0 : mWindow.getNumRows();
    }

    @Override
    public String[] getColumnNames() {
        if (mColumns == null) mColumns = mQuery.columnNames();
        return mColumns;
    }

    @Override
    public int getColumnIndex(String columnName) {
        if (mColumnIndices == null) {
            final String[] columns = getColumnNames();
            final HashMap<String, Integer> indices = new HashMap<>(columns.length * 2);
            for (int i = 0; i < columns.length; i++) indices.put(columns[i], i);
            mColumnIndices = indices;
        }
        final Integer exact = mColumnIndices.get(columnName);
        return exact != null ? exact : super.getColumnIndex(columnName);
    }

    @Override
    public void deactivate() {
        super.deactivate();
        mDriver.cursorDeactivated();
    }

    @Override
    public void close() {
        if (isClosed()) return;
        super.close();
        mQuery.close();
        mDriver.cursorClosed();
    }

    @Override
    public boolean requery() {
        if (isClosed() || !getDatabase().isOpen()) return false;
        mFilled = false;
        mPos = -1;
        mDriver.cursorRequeried(this);
        return super.requery();
    }

    @Override
    public void setWindow(CursorWindow window) {
        super.setWindow(window);
        mFilled = false;
    }

    public void setSelectionArguments(String[] selectionArgs) {
        mDriver.setBindArguments(selectionArgs);
    }

    public void setFillWindowForwardOnly(boolean fillWindowForwardOnly) {}
}
