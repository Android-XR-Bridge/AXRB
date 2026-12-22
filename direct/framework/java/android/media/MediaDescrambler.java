package android.media;

/** Conditional access for broadcasts: not supported. */
public final class MediaDescrambler implements AutoCloseable {
    public MediaDescrambler(int caSystemId) {
        throw new UnsupportedOperationException("Unsupported CA_system_id " + caSystemId);
    }

    @Override
    public void close() {}
}
