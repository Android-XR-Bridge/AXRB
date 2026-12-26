package android.graphics;

/** Blends a color with every pixel; the color is the source, the pixel the destination. */
public class PorterDuffColorFilter extends ColorFilter {
    private final int mColor;
    private final PorterDuff.Mode mMode;

    public PorterDuffColorFilter(int color, PorterDuff.Mode mode) {
        mColor = color;
        mMode = mode;
    }

    public int getColor() {
        return mColor;
    }

    public PorterDuff.Mode getMode() {
        return mMode;
    }

    @Override
    int[] spec() {
        return blend(mMode.ordinal(), mColor);
    }

    @Override
    boolean scales() {
        return scales(mMode.ordinal());
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof PorterDuffColorFilter && ((PorterDuffColorFilter) o).mColor == mColor
                && ((PorterDuffColorFilter) o).mMode == mMode;
    }

    @Override
    public int hashCode() {
        return 31 * mMode.hashCode() + mColor;
    }
}
