package android.util;

/** @deprecated an array of one element does the same */
@Deprecated
public final class MutableLong {
    public long value;

    public MutableLong(long value) {
        this.value = value;
    }
}
