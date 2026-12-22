package android.system;

/** A time of seconds and microseconds. */
public final class StructTimeval {
    public final long tv_sec;
    public final long tv_usec;

    private StructTimeval(long tv_sec, long tv_usec) {
        this.tv_sec = tv_sec;
        this.tv_usec = tv_usec;
    }

    public static StructTimeval fromMillis(long millis) {
        return new StructTimeval(millis / 1000, (millis % 1000) * 1000);
    }

    public long toMillis() {
        return tv_sec * 1000 + tv_usec / 1000;
    }

    @Override
    public String toString() {
        return "StructTimeval[tv_sec=" + tv_sec + ",tv_usec=" + tv_usec + "]";
    }
}
