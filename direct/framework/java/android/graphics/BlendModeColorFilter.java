package android.graphics;

/** Like PorterDuffColorFilter, with more modes. */
public final class BlendModeColorFilter extends ColorFilter {
    private final int mColor;
    private final BlendMode mMode;

    public BlendModeColorFilter(int color, BlendMode mode) {
        mColor = color;
        mMode = mode;
        if (mode.host < 0) android.util.Log.w("BlendModeColorFilter", "not implemented, changes nothing: " + mode);
    }

    public int getColor() {
        return mColor;
    }

    public BlendMode getMode() {
        return mMode;
    }

    @Override
    int[] spec() {
        return mMode.host < 0 ? null : blend(mMode.host, mColor);
    }

    @Override
    boolean scales() {
        return mMode.host < 0 || scales(mMode.host);
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof BlendModeColorFilter && ((BlendModeColorFilter) o).mColor == mColor
                && ((BlendModeColorFilter) o).mMode == mMode;
    }

    @Override
    public int hashCode() {
        return 31 * mMode.hashCode() + mColor;
    }
}
