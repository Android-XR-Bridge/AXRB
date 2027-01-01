package android.database;

import android.content.ContentResolver;
import android.net.Uri;
import android.os.Bundle;
import java.lang.ref.WeakReference;
import java.util.Collections;
import java.util.List;

public abstract class AbstractCursor implements CrossProcessCursor {
    protected int mPos = -1;
    protected boolean mClosed;
    private Bundle mExtras = Bundle.EMPTY;
    private ContentResolver mNotifyResolver;
    private List<Uri> mNotifyUris;
    private UriObserver mUriObserver;
    private final DataSetObservable mDataSetObservable = new DataSetObservable();
    private final ContentObservable mContentObservable = new ContentObservable();

    public abstract int getCount();

    public abstract String[] getColumnNames();

    public abstract String getString(int column);

    public abstract short getShort(int column);

    public abstract int getInt(int column);

    public abstract long getLong(int column);

    public abstract float getFloat(int column);

    public abstract double getDouble(int column);

    public abstract boolean isNull(int column);

    public int getType(int column) {
        return FIELD_TYPE_STRING;
    }

    public byte[] getBlob(int column) {
        throw new UnsupportedOperationException("getBlob is not supported");
    }

    public int getColumnCount() {
        return getColumnNames().length;
    }

    public void deactivate() {
        observeUris(false);
        mDataSetObservable.notifyInvalidated();
    }

    public boolean requery() {
        if (!mClosed) {
            observeUris(true);
            mDataSetObservable.notifyChanged();
        }
        return !mClosed;
    }

    public boolean isClosed() {
        return mClosed;
    }

    public void close() {
        if (!mClosed) {
            mContentObservable.unregisterAll();
            observeUris(false);
            mDataSetObservable.notifyInvalidated();
        }
        mClosed = true;
    }

    public void copyStringToBuffer(int columnIndex, CharArrayBuffer buffer) {
        String result = getString(columnIndex);
        if (result != null) {
            char[] data = buffer.data;
            if (data == null || data.length < result.length()) {
                buffer.data = result.toCharArray();
            } else {
                result.getChars(0, result.length(), data, 0);
            }
            buffer.sizeCopied = result.length();
        } else {
            buffer.sizeCopied = 0;
        }
    }

    public final int getPosition() {
        return mPos;
    }

    public final boolean moveToPosition(int position) {
        final int count = getCount();
        if (position >= count) {
            mPos = count;
            return false;
        }
        if (position < 0) {
            mPos = -1;
            return false;
        }
        if (position == mPos) return true;
        final boolean moved = onMove(mPos, position);
        mPos = moved ? position : -1;
        return moved;
    }

    public boolean onMove(int oldPosition, int newPosition) {
        return true;
    }

    public CursorWindow getWindow() {
        return null;
    }

    public void fillWindow(int position, CursorWindow window) {
        DatabaseUtils.fillWindow(this, position, window);
    }

    public final boolean move(int offset) {
        return moveToPosition(mPos + offset);
    }

    public final boolean moveToFirst() {
        return moveToPosition(0);
    }

    public final boolean moveToLast() {
        return moveToPosition(getCount() - 1);
    }

    public final boolean moveToNext() {
        return moveToPosition(mPos + 1);
    }

    public final boolean moveToPrevious() {
        return moveToPosition(mPos - 1);
    }

    public final boolean isFirst() {
        return mPos == 0 && getCount() != 0;
    }

    public final boolean isLast() {
        int cnt = getCount();
        return mPos == (cnt - 1) && cnt != 0;
    }

    public final boolean isBeforeFirst() {
        if (getCount() == 0) return true;
        return mPos == -1;
    }

    public final boolean isAfterLast() {
        if (getCount() == 0) return true;
        return mPos == getCount();
    }

    public int getColumnIndex(String columnName) {
        final int periodIndex = columnName.lastIndexOf('.');
        if (periodIndex != -1) columnName = columnName.substring(periodIndex + 1);
        String[] columnNames = getColumnNames();
        for (int i = 0; i < columnNames.length; i++) {
            if (columnNames[i].equalsIgnoreCase(columnName)) return i;
        }
        return -1;
    }

    public int getColumnIndexOrThrow(String columnName) {
        final int index = getColumnIndex(columnName);
        if (index < 0) throw new IllegalArgumentException("column '" + columnName + "' does not exist");
        return index;
    }

    public String getColumnName(int columnIndex) {
        return getColumnNames()[columnIndex];
    }

    /** The observer hears of changes at the notification URIs. */
    public void registerContentObserver(ContentObserver observer) {
        mContentObservable.registerObserver(observer);
    }

    public void unregisterContentObserver(ContentObserver observer) {
        if (!mClosed) mContentObservable.unregisterObserver(observer);
    }

    protected void onChange(boolean selfChange) {
        mContentObservable.dispatchChange(selfChange, null);
        if (selfChange && mNotifyUris != null && mNotifyResolver != null) {
            mNotifyResolver.notifyChange(mNotifyUris, mUriObserver, ContentResolver.NOTIFY_SYNC_TO_NETWORK);
        }
    }

    public void registerDataSetObserver(DataSetObserver observer) {
        mDataSetObservable.registerObserver(observer);
    }

    public void unregisterDataSetObserver(DataSetObserver observer) {
        mDataSetObservable.unregisterObserver(observer);
    }

    /** Watches the notification URIs for the cursor. Does not keep the cursor: an application may forget to close it. */
    private static final class UriObserver extends ContentObserver {
        private final ContentResolver mResolver;
        private final WeakReference<AbstractCursor> mCursor;

        UriObserver(ContentResolver resolver, AbstractCursor cursor) {
            super(null);
            mResolver = resolver;
            mCursor = new WeakReference<>(cursor);
        }

        @Override
        public void onChange(boolean selfChange) {
            final AbstractCursor cursor = mCursor.get();
            if (cursor != null) cursor.onChange(false);
            else mResolver.unregisterContentObserver(this);
        }
    }

    private synchronized void observeUris(boolean on) {
        if (on == (mUriObserver != null) || mNotifyUris == null || mNotifyResolver == null) return;
        if (on) {
            mUriObserver = new UriObserver(mNotifyResolver, this);
            for (Uri uri : mNotifyUris) mNotifyResolver.registerContentObserver(uri, true, mUriObserver);
        } else {
            mNotifyResolver.unregisterContentObserver(mUriObserver);
            mUriObserver = null;
        }
    }

    public void setNotificationUri(ContentResolver cr, Uri notifyUri) {
        setNotificationUris(cr, Collections.singletonList(notifyUri));
    }

    public void setNotificationUris(ContentResolver cr, List<Uri> uris) {
        observeUris(false);
        mNotifyResolver = cr;
        mNotifyUris = uris;
        if (!mClosed) observeUris(true);
    }

    public Uri getNotificationUri() {
        return mNotifyUris == null ? null : mNotifyUris.get(0);
    }

    public List<Uri> getNotificationUris() {
        return mNotifyUris;
    }

    public boolean getWantsAllOnMoveCalls() {
        return false;
    }

    public void setExtras(Bundle extras) {
        mExtras = (extras == null) ? Bundle.EMPTY : extras;
    }

    public Bundle getExtras() {
        return mExtras;
    }

    public Bundle respond(Bundle extras) {
        return Bundle.EMPTY;
    }

    protected void checkPosition() {
        if (-1 == mPos || getCount() == mPos) {
            throw new CursorIndexOutOfBoundsException(mPos, getCount());
        }
    }
}
