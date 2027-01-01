package android.media;

/** Where a clock was in the media at a time of the system. */
public final class MediaTimestamp {
    public static final MediaTimestamp TIMESTAMP_UNKNOWN = new MediaTimestamp(-1, -1, 0);

    private final long mMediaTimeUs;
    private final long mNanoTime;
    private final float mRate;

    public MediaTimestamp(long mediaTimeUs, long nanoTimeNs, float clockRate) {
        mMediaTimeUs = mediaTimeUs;
        mNanoTime = nanoTimeNs;
        mRate = clockRate;
    }

    public long getAnchorMediaTimeUs() {
        return mMediaTimeUs;
    }

    public long getAnchorSytemNanoTime() {
        return mNanoTime;
    }

    public long getAnchorSystemNanoTime() {
        return mNanoTime;
    }

    public float getMediaClockRate() {
        return mRate;
    }
}
