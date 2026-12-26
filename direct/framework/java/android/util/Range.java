package android.util;

public final class Range<T extends Comparable<? super T>> {
    private final T mLower;
    private final T mUpper;

    public Range(T lower, T upper) {
        if (lower == null || upper == null) throw new NullPointerException();
        if (lower.compareTo(upper) > 0) throw new IllegalArgumentException("lower must be less than or equal to upper");
        mLower = lower;
        mUpper = upper;
    }

    public static <T extends Comparable<? super T>> Range<T> create(T lower, T upper) {
        return new Range<T>(lower, upper);
    }

    public T getLower() {
        return mLower;
    }

    public T getUpper() {
        return mUpper;
    }

    public boolean contains(T value) {
        return value.compareTo(mLower) >= 0 && value.compareTo(mUpper) <= 0;
    }

    public boolean contains(Range<T> range) {
        return contains(range.mLower) && contains(range.mUpper);
    }

    /** What both have in common. @throws IllegalArgumentException if that is nothing */
    public Range<T> intersect(Range<T> range) {
        return range.contains(this) ? this : contains(range) ? range : between(greater(mLower, range.mLower), less(mUpper, range.mUpper));
    }

    public Range<T> intersect(T lower, T upper) {
        return between(greater(mLower, lower), less(mUpper, upper));
    }

    /** The smallest range with both in it. */
    public Range<T> extend(Range<T> range) {
        return range.contains(this) ? range : extend(range.mLower, range.mUpper);
    }

    public Range<T> extend(T lower, T upper) {
        return between(less(mLower, lower), greater(mUpper, upper));
    }

    public Range<T> extend(T value) {
        return extend(value, value);
    }

    private Range<T> between(T lower, T upper) {
        return lower == mLower && upper == mUpper ? this : new Range<T>(lower, upper);
    }

    private static <T extends Comparable<? super T>> T less(T a, T b) {
        return a.compareTo(b) <= 0 ? a : b;
    }

    private static <T extends Comparable<? super T>> T greater(T a, T b) {
        return a.compareTo(b) >= 0 ? a : b;
    }

    public T clamp(T value) {
        if (value.compareTo(mLower) < 0) return mLower;
        if (value.compareTo(mUpper) > 0) return mUpper;
        return value;
    }

    public boolean equals(Object obj) {
        if (!(obj instanceof Range)) return false;
        Range<?> other = (Range<?>) obj;
        return mLower.equals(other.mLower) && mUpper.equals(other.mUpper);
    }

    public int hashCode() {
        return mLower.hashCode() * 31 + mUpper.hashCode();
    }

    public String toString() {
        return "[" + mLower + ", " + mUpper + "]";
    }
}
