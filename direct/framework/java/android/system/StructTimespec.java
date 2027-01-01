package android.system;

/** A time of seconds and nanoseconds. */
public final class StructTimespec implements Comparable<StructTimespec> {
    public final long tv_sec;
    public final long tv_nsec;

    public StructTimespec(long tv_sec, long tv_nsec) {
        this.tv_sec = tv_sec;
        this.tv_nsec = tv_nsec;
        if (tv_nsec < 0 || tv_nsec > 999_999_999) {
            throw new IllegalArgumentException("tv_nsec value " + tv_nsec + " is not in [0, 999999999]");
        }
    }

    @Override
    public int compareTo(StructTimespec other) {
        final int seconds = Long.compare(tv_sec, other.tv_sec);
        return seconds != 0 ? seconds : Long.compare(tv_nsec, other.tv_nsec);
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof StructTimespec && compareTo((StructTimespec) o) == 0;
    }

    @Override
    public int hashCode() {
        return Long.hashCode(tv_sec) * 31 + Long.hashCode(tv_nsec);
    }

    @Override
    public String toString() {
        return "StructTimespec[tv_sec=" + tv_sec + ",tv_nsec=" + tv_nsec + "]";
    }
}
