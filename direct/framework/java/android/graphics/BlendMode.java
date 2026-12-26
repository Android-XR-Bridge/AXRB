package android.graphics;

/** How a source is mixed with what is there. In the order of AOSP, each with its number in src/hle/color_filter.h or -1. */
public enum BlendMode {
    CLEAR(0), SRC(1), DST(2), SRC_OVER(3), DST_OVER(4), SRC_IN(5), DST_IN(6), SRC_OUT(7), DST_OUT(8), SRC_ATOP(9), DST_ATOP(10),
    XOR(11), PLUS(16), MODULATE(14), SCREEN(15), OVERLAY(17), DARKEN(12), LIGHTEN(13), COLOR_DODGE(-1), COLOR_BURN(-1),
    HARD_LIGHT(-1), SOFT_LIGHT(-1), DIFFERENCE(-1), EXCLUSION(-1), MULTIPLY(18), HUE(-1), SATURATION(-1), COLOR(-1), LUMINOSITY(-1);

    final int host;

    BlendMode(int host) {
        this.host = host;
    }
}
