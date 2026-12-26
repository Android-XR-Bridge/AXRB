package android.graphics;

/** Like PorterDuffColorFilter, with more modes. */
public final class BlendModeColorFilter extends ColorFilter {
    private final int mColor;
    private final BlendMode mMode;

    public BlendModeColorFilter(int color, BlendMode mode) {
        mColor = color;
        mMode = mode;
    }

    public int getColor() {
        return mColor;
    }

    public BlendMode getMode() {
        return mMode;
    }

    @Override
    int[] spec() {
        return blend(mMode.host, mColor);
    }

    @Override
    boolean scales() {
        return scales(mMode.host);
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
