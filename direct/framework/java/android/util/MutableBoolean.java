package android.util;

/** @deprecated an array of one element does the same */
@Deprecated
public final class MutableBoolean {
    public boolean value;

    public MutableBoolean(boolean value) {
        this.value = value;
    }
}
