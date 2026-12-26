package android.graphics;

/** Base class for color filters (tints). The host applies them: src/hle/color_filter.h. */
public class ColorFilter {
    /**
     * Hidden: the ordinal of a PorterDuff.Mode (18 is BlendMode.MULTIPLY) and the colour to blend in, or the bits of a
     * ColorMatrix's 20 floats. Null changes nothing.
     */
    int[] spec() {
        return null;
    }

    /** Hidden: whether an alpha does the same before and after this filter. */
    boolean scales() {
        return true;
    }

    /** Hidden: the color `argb` after this filter. */
    final int filter(int argb) {
        final int[] spec = spec();
        return spec == null ? argb : nativeFilter(argb, spec);
    }

    static int[] blend(int mode, int color) {
        return new int[] {mode, color};
    }

    /** The modes that only multiply the pixel's colour and alpha: SRC_IN, DST, SRC_ATOP and the like. */
    static boolean scales(int mode) {
        return (1 << mode & (1 << 0 | 1 << 2 | 1 << 5 | 1 << 6 | 1 << 8 | 1 << 9 | 1 << 14)) != 0;
    }

    static int[] bits(float[] matrix) {
        final int[] bits = new int[20];
        for (int i = 0; i < 20; i++) bits[i] = Float.floatToRawIntBits(matrix[i]);
        return bits;
    }

    private static native int nativeFilter(int argb, int[] spec);
}
