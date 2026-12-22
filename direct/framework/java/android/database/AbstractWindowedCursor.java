package android.database;

/** A cursor whose rows are in a CursorWindow. */
public abstract class AbstractWindowedCursor extends AbstractCursor {
    protected CursorWindow mWindow;

    @Override
    protected void checkPosition() {
        super.checkPosition();
        if (mWindow == null) {
            throw new StaleDataException("Attempting to access a closed CursorWindow."
                    + "Most probable cause: cursor is deactivated prior to calling this method.");
        }
    }

    @Override
    public byte[] getBlob(int column) {
        checkPosition();
        return mWindow.getBlob(mPos, column);
    }

    @Override
    public String getString(int column) {
        checkPosition();
        return mWindow.getString(mPos, column);
    }

    @Override
    public short getShort(int column) {
        checkPosition();
        return mWindow.getShort(mPos, column);
    }

    @Override
    public int getInt(int column) {
        checkPosition();
        return mWindow.getInt(mPos, column);
    }

    @Override
    public long getLong(int column) {
        checkPosition();
        return mWindow.getLong(mPos, column);
    }

    @Override
    public float getFloat(int column) {
        checkPosition();
        return mWindow.getFloat(mPos, column);
    }

    @Override
    public double getDouble(int column) {
        checkPosition();
        return mWindow.getDouble(mPos, column);
    }

    @Override
    public int getType(int column) {
        checkPosition();
        return mWindow.getType(mPos, column);
    }

    @Override
    public boolean isNull(int column) {
        return getType(column) == FIELD_TYPE_NULL;
    }

    @Deprecated
    public boolean isBlob(int column) {
        return getType(column) == FIELD_TYPE_BLOB;
    }

    @Deprecated
    public boolean isString(int column) {
        return getType(column) == FIELD_TYPE_STRING;
    }

    @Deprecated
    public boolean isLong(int column) {
        return getType(column) == FIELD_TYPE_INTEGER;
    }

    @Deprecated
    public boolean isFloat(int column) {
        return getType(column) == FIELD_TYPE_FLOAT;
    }

    @Override
    public CursorWindow getWindow() {
        return mWindow;
    }

    public void setWindow(CursorWindow window) {
        if (window == mWindow) return;
        if (mWindow != null) mWindow.close();
        mWindow = window;
    }

    public boolean hasWindow() {
        return mWindow != null;
    }

    @Override
    public void deactivate() {
        super.deactivate();
        setWindow(null);
    }

    @Override
    public void close() {
        super.close();
        setWindow(null);
    }
}
