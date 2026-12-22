package android.media;

import java.io.Closeable;
import java.io.IOException;

/** Media the app provides itself, by position. Called on any thread. */
public abstract class MediaDataSource implements Closeable {
    public abstract int readAt(long position, byte[] buffer, int offset, int size) throws IOException;

    /** -1 when the size is unknown. */
    public abstract long getSize() throws IOException;
}
