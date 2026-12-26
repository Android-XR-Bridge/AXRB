package android.util;

/** @deprecated an array of one element does the same */
@Deprecated
public final class MutableDouble {
    public double value;

    public MutableDouble(double value) {
        this.value = value;
    }
}
