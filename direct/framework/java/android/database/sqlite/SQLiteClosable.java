package android.database.sqlite;

import java.io.Closeable;

/** An object with a reference count that is released when the count reaches zero. */
public abstract class SQLiteClosable implements Closeable {
    private int mReferenceCount = 1;

    protected abstract void onAllReferencesReleased();

    @Deprecated
    protected void onAllReferencesReleasedFromContainer() {
        onAllReferencesReleased();
    }

    public void acquireReference() {
        synchronized (this) {
            if (mReferenceCount <= 0) throw new IllegalStateException("attempt to re-open an already-closed object: " + this);
            mReferenceCount++;
        }
    }

    public void releaseReference() {
        final boolean last;
        synchronized (this) {
            last = --mReferenceCount == 0;
        }
        if (last) onAllReferencesReleased();
    }

    @Deprecated
    public void releaseReferenceFromContainer() {
        final boolean last;
        synchronized (this) {
            last = --mReferenceCount == 0;
        }
        if (last) onAllReferencesReleasedFromContainer();
    }

    public void close() {
        releaseReference();
    }
}
