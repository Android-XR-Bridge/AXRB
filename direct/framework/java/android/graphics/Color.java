package android.graphics;

import java.util.Arrays;
import java.util.HashMap;
import java.util.Locale;
import java.util.function.DoubleUnaryOperator;

public class Color {
    public static final int BLACK = 0xFF000000;
    public static final int DKGRAY = 0xFF444444;
    public static final int GRAY = 0xFF888888;
    public static final int LTGRAY = 0xFFCCCCCC;
    public static final int WHITE = 0xFFFFFFFF;
    public static final int RED = 0xFFFF0000;
    public static final int GREEN = 0xFF00FF00;
    public static final int BLUE = 0xFF0000FF;
    public static final int YELLOW = 0xFFFFFF00;
    public static final int CYAN = 0xFF00FFFF;
    public static final int MAGENTA = 0xFFFF00FF;
    public static final int TRANSPARENT = 0;

    private static final HashMap<String, Integer> NAMES = new HashMap<String, Integer>();

    static {
        NAMES.put("black", BLACK);
        NAMES.put("darkgray", DKGRAY);
        NAMES.put("gray", GRAY);
        NAMES.put("lightgray", LTGRAY);
        NAMES.put("white", WHITE);
        NAMES.put("red", RED);
        NAMES.put("green", GREEN);
        NAMES.put("blue", BLUE);
        NAMES.put("yellow", YELLOW);
        NAMES.put("cyan", CYAN);
        NAMES.put("magenta", MAGENTA);
        NAMES.put("aqua", 0xFF00FFFF);
        NAMES.put("fuchsia", 0xFFFF00FF);
        NAMES.put("darkgrey", DKGRAY);
        NAMES.put("grey", GRAY);
        NAMES.put("lightgrey", LTGRAY);
        NAMES.put("lime", 0xFF00FF00);
        NAMES.put("maroon", 0xFF800000);
        NAMES.put("navy", 0xFF000080);
        NAMES.put("olive", 0xFF808000);
        NAMES.put("purple", 0xFF800080);
        NAMES.put("silver", 0xFFC0C0C0);
        NAMES.put("teal", 0xFF008080);
    }

    private final float[] mComponents;
    private final ColorSpace mColorSpace;

    /** Opaque black in sRGB. */
    public Color() {
        this(new float[] {0, 0, 0, 1}, srgb());
    }

    private Color(float[] components, ColorSpace space) {
        mComponents = components;
        mColorSpace = space;
    }

    private static ColorSpace srgb() {
        return ColorSpace.get(ColorSpace.Named.SRGB);
    }

    private static float saturate(float v) {
        return v <= 0 ? 0 : v >= 1 ? 1 : v;
    }

    public static Color valueOf(int color) {
        return new Color(new float[] {red(color) / 255f, green(color) / 255f, blue(color) / 255f, alpha(color) / 255f},
                srgb());
    }

    public static Color valueOf(long color) {
        return new Color(new float[] {red(color), green(color), blue(color), alpha(color)}, colorSpace(color));
    }

    public static Color valueOf(float r, float g, float b) {
        return new Color(new float[] {r, g, b, 1}, srgb());
    }

    public static Color valueOf(float r, float g, float b, float a) {
        return new Color(new float[] {saturate(r), saturate(g), saturate(b), saturate(a)}, srgb());
    }

    public static Color valueOf(float r, float g, float b, float a, ColorSpace space) {
        requireThree(space);
        return new Color(new float[] {r, g, b, a}, space);
    }

    public static Color valueOf(float[] components, ColorSpace space) {
        final int count = space.getComponentCount() + 1;
        if (components.length < count) {
            throw new IllegalArgumentException("Received a component array of length " + components.length
                    + " but the color model requires " + count + " (including alpha)");
        }
        return new Color(Arrays.copyOf(components, count), space);
    }

    private static void requireThree(ColorSpace space) {
        if (space.getComponentCount() > 3) {
            throw new IllegalArgumentException("The color space must use a color model with at most 3 components");
        }
    }

    public ColorSpace getColorSpace() {
        return mColorSpace;
    }

    public ColorSpace.Model getModel() {
        return mColorSpace.getModel();
    }

    public boolean isWideGamut() {
        return mColorSpace.isWideGamut();
    }

    public boolean isSrgb() {
        return mColorSpace.isSrgb();
    }

    public int getComponentCount() {
        return mComponents.length;
    }

    public float red() {
        return mComponents[0];
    }

    public float green() {
        return mComponents[1];
    }

    public float blue() {
        return mComponents[2];
    }

    public float alpha() {
        return mComponents[mComponents.length - 1];
    }

    public float getComponent(int component) {
        return mComponents[component];
    }

    public float[] getComponents() {
        return mComponents.clone();
    }

    public float[] getComponents(float[] components) {
        if (components == null) return getComponents();
        if (components.length < mComponents.length) {
            throw new IllegalArgumentException("The specified array's length must be at least " + mComponents.length);
        }
        System.arraycopy(mComponents, 0, components, 0, mComponents.length);
        return components;
    }

    public Color convert(ColorSpace space) {
        return new Color(ColorSpace.connect(mColorSpace, space).transform(getComponents()), space);
    }

    public int toArgb() {
        final float[] c = mColorSpace.isSrgb() ? mComponents : convert(srgb()).mComponents;
        return argb(c[3], c[0], c[1], c[2]);
    }

    public long pack() {
        return pack(mComponents[0], mComponents[1], mComponents[2], mComponents[3], mColorSpace);
    }

    public float luminance() {
        return luminance(mComponents[0], mComponents[1], mComponents[2], mColorSpace);
    }

    @Override
    public boolean equals(Object o) {
        return o != null && o.getClass() == getClass() && Arrays.equals(mComponents, ((Color) o).mComponents)
                && mColorSpace.equals(((Color) o).mColorSpace);
    }

    @Override
    public int hashCode() {
        return 31 * Arrays.hashCode(mComponents) + mColorSpace.hashCode();
    }

    @Override
    public String toString() {
        final StringBuilder b = new StringBuilder("Color(");
        for (float c : mComponents) b.append(c).append(", ");
        return b.append(mColorSpace.getName()).append(')').toString();
    }

    // Colours in a long: an sRGB one is its ARGB int in the upper half. All others have three half floats, ten bits
    // of alpha and, in the lowest six bits, the id of the space, which sRGB has as 0.

    public static ColorSpace colorSpace(long color) {
        return ColorSpace.get((int) (color & 0x3f));
    }

    private static float component(long color, int half, int octet) {
        return (color & 0x3f) == 0 ? (color >> octet & 0xff) / 255f : Float.float16ToFloat((short) (color >> half));
    }

    public static float red(long color) {
        return component(color, 48, 48);
    }

    public static float green(long color) {
        return component(color, 32, 40);
    }

    public static float blue(long color) {
        return component(color, 16, 32);
    }

    public static float alpha(long color) {
        return (color & 0x3f) == 0 ? (color >> 56 & 0xff) / 255f : (color >> 6 & 0x3ff) / 1023f;
    }

    public static boolean isSrgb(long color) {
        return colorSpace(color).isSrgb();
    }

    public static boolean isWideGamut(long color) {
        return colorSpace(color).isWideGamut();
    }

    public static boolean isInColorSpace(long color, ColorSpace space) {
        return (color & 0x3f) == space.getId();
    }

    public static int toArgb(long color) {
        return (color & 0x3f) == 0 ? (int) (color >> 32) : valueOf(color).toArgb();
    }

    public static long pack(int color) {
        return (long) color << 32;
    }

    public static long pack(float red, float green, float blue) {
        return pack(red, green, blue, 1);
    }

    public static long pack(float red, float green, float blue, float alpha) {
        return pack(argb(alpha, red, green, blue));
    }

    public static long pack(float red, float green, float blue, float alpha, ColorSpace space) {
        if (space.isSrgb()) return pack(red, green, blue, alpha);
        final int id = space.getId();
        if (id == ColorSpace.MIN_ID) {
            throw new IllegalArgumentException("Unknown color space, please use a color space returned by "
                    + "ColorSpace.get()");
        }
        requireThree(space);
        return half(red) << 48 | half(green) << 32 | half(blue) << 16
                | (long) (saturate(alpha) * 1023 + 0.5f) << 6 | id;
    }

    private static long half(float v) {
        return Float.floatToFloat16(v) & 0xffffL;
    }

    public static long convert(int color, ColorSpace space) {
        return valueOf(color).convert(space).pack();
    }

    public static long convert(long color, ColorSpace space) {
        return valueOf(color).convert(space).pack();
    }

    public static long convert(float r, float g, float b, float a, ColorSpace source, ColorSpace destination) {
        return convert(r, g, b, a, ColorSpace.connect(source, destination));
    }

    public static long convert(long color, ColorSpace.Connector connector) {
        return convert(red(color), green(color), blue(color), alpha(color), connector);
    }

    public static long convert(float r, float g, float b, float a, ColorSpace.Connector connector) {
        final float[] c = connector.transform(r, g, b);
        return pack(c[0], c[1], c[2], a, connector.getDestination());
    }

    /** The relative luminance (WCAG 2.0), by which applications pick dark or light text. */
    public static float luminance(int color) {
        return luminance(red(color) / 255.0, green(color) / 255.0, blue(color) / 255.0, srgb());
    }

    public static float luminance(long color) {
        return luminance(red(color), green(color), blue(color), colorSpace(color));
    }

    private static float luminance(double r, double g, double b, ColorSpace space) {
        if (space.getModel() != ColorSpace.Model.RGB) {
            throw new IllegalArgumentException("The specified color must be encoded in an RGB color space. "
                    + "The supplied color space is " + space.getModel());
        }
        final DoubleUnaryOperator eotf = ((ColorSpace.Rgb) space).getEotf();
        return saturate((float) (0.2126 * eotf.applyAsDouble(r) + 0.7152 * eotf.applyAsDouble(g)
                + 0.0722 * eotf.applyAsDouble(b)));
    }

    /** Hue from 0 to 360, saturation and value from 0 to 1. */
    public static void RGBToHSV(int red, int green, int blue, float[] hsv) {
        if (hsv.length < 3) throw new RuntimeException("3 components required for hsv");
        final int max = Math.max(red, Math.max(green, blue));
        final int delta = max - Math.min(red, Math.min(green, blue));
        float hue = 0;
        if (delta != 0) {
            hue = red == max ? (float) (green - blue) / delta
                    : green == max ? 2 + (float) (blue - red) / delta : 4 + (float) (red - green) / delta;
            hue *= 60;
            if (hue < 0) hue += 360;
        }
        hsv[0] = hue;
        hsv[1] = delta == 0 ? 0 : (float) delta / max;
        hsv[2] = max / 255f;
    }

    public static void colorToHSV(int color, float[] hsv) {
        RGBToHSV(red(color), green(color), blue(color), hsv);
    }

    public static int HSVToColor(float[] hsv) {
        return HSVToColor(255, hsv);
    }

    public static int HSVToColor(int alpha, float[] hsv) {
        if (hsv.length < 3) throw new RuntimeException("3 components required for hsv");
        final float saturation = saturate(hsv[1]);
        final float value = saturate(hsv[2]);
        final int v = octet(value);
        if (saturation <= 1f / 4096) return argb(alpha, v, v, v);
        final float sixth = hsv[0] < 0 || hsv[0] >= 360 ? 0 : hsv[0] / 60;
        final int sector = (int) sixth;
        final float in = sixth - sector;
        final int p = octet((1 - saturation) * value);
        final int q = octet((1 - saturation * in) * value);
        final int t = octet((1 - saturation * (1 - in)) * value);
        switch (sector) {
            case 0: return argb(alpha, v, t, p);
            case 1: return argb(alpha, q, v, p);
            case 2: return argb(alpha, p, v, t);
            case 3: return argb(alpha, p, q, v);
            case 4: return argb(alpha, t, p, v);
            default: return argb(alpha, v, p, q);
        }
    }

    private static int octet(float v) {
        return (int) (v * 255 + 0.5f);
    }

    public static int rgb(float red, float green, float blue) {
        return argb(1, red, green, blue);
    }

    public static int argb(float alpha, float red, float green, float blue) {
        return argb(octet(alpha), octet(red), octet(green), octet(blue));
    }

    public static int alpha(int color) {
        return color >>> 24;
    }

    public static int red(int color) {
        return (color >> 16) & 0xFF;
    }

    public static int green(int color) {
        return (color >> 8) & 0xFF;
    }

    public static int blue(int color) {
        return color & 0xFF;
    }

    public static int rgb(int red, int green, int blue) {
        return 0xff000000 | (red << 16) | (green << 8) | blue;
    }

    public static int argb(int alpha, int red, int green, int blue) {
        return (alpha << 24) | (red << 16) | (green << 8) | blue;
    }

    public static int parseColor(String colorString) {
        if (colorString.length() > 0 && colorString.charAt(0) == '#') {
            long color = Long.parseLong(colorString.substring(1), 16);
            if (colorString.length() == 7) {
                color |= 0x00000000ff000000L;
            } else if (colorString.length() != 9) {
                throw new IllegalArgumentException("Unknown color");
            }
            return (int) color;
        }
        Integer color = NAMES.get(colorString.toLowerCase(Locale.ROOT));
        if (color != null) return color;
        throw new IllegalArgumentException("Unknown color");
    }
}
