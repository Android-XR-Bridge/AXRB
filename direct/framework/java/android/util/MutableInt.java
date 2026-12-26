package android.util;

/** @deprecated an array of one element does the same */
@Deprecated
public final class MutableInt {
    public int value;

    public MutableInt(int value) {
        this.value = value;
    }
}
