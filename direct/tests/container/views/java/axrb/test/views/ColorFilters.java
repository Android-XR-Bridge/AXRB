package axrb.test.views;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Bitmap;
import android.graphics.BlendMode;
import android.graphics.BlendModeColorFilter;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.ColorMatrix;
import android.graphics.ColorMatrixColorFilter;
import android.graphics.LightingColorFilter;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.Rect;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.view.View;
import android.widget.ImageView;
import java.util.Arrays;
import java.util.List;
import java.util.function.UnaryOperator;

/**
 * Colour filters on bitmaps, and the tints that views and drawables make of them. The expected colours are computed here with the
 * formulas in the documentation of PorterDuff.Mode, BlendMode, ColorMatrix and LightingColorFilter.
 */
final class ColorFilters extends Checks {
    private static final int[] PIXELS = {0xffff0000, 0xff20c040, 0xff102080, 0xffffffff, 0xff000000, 0x80ff8000, 0x8040ff80, 0x40c0c0ff, 0,
            0xc0123456, 0xff808080, 0x20ffffff};

    static void report(Context context) {
        final ColorFilters c = new ColorFilters();
        c.modes();
        c.matrices();
        c.others();
        c.tints(context);
        c.report("color_filters");
    }

    /** Red, green, blue and alpha from 0 to 1, multiplied by the alpha. */
    static double[] premultiplied(int argb) {
        final double a = (argb >>> 24) / 255.0;
        return new double[] {(argb >> 16 & 255) / 255.0 * a, (argb >> 8 & 255) / 255.0 * a, (argb & 255) / 255.0 * a, a};
    }

    /** A source with the mode of this name on `d`, both multiplied by their alpha. */
    static double[] blend(String mode, double[] s, double[] d) {
        final double[] out = new double[4];
        final double sa = s[3], da = d[3];
        if (MORE_MODES.contains(mode)) {
            // As in W3C's "Compositing and Blending", which the documentation of BlendMode follows.
            final double[] cs = new double[3], cd = new double[3];
            for (int k = 0; k < 3; k++) {
                cs[k] = sa > 0 ? s[k] / sa : 0;
                cd[k] = da > 0 ? d[k] / da : 0;
            }
            final double[] mixed = mixed(mode, cs, cd);
            for (int k = 0; k < 3; k++) out[k] = (1 - da) * s[k] + (1 - sa) * d[k] + sa * da * mixed[k];
            out[3] = sa + da - sa * da;
        } else {
            for (int k = 0; k < 4; k++) out[k] = blend(mode, s[k], sa, d[k], da);
        }
        return out;
    }

    /** The modes that treat the alpha as SRC_OVER does, by their names in BlendMode. */
    static final List<String> MORE_MODES = Arrays.asList("COLOR_DODGE", "COLOR_BURN", "HARD_LIGHT", "SOFT_LIGHT", "DIFFERENCE", "EXCLUSION",
            "HUE", "SATURATION", "COLOR", "LUMINOSITY");

    private static double[] mixed(String mode, double[] s, double[] d) {
        switch (mode) {
            case "HUE": return luminosity(saturation(s, range(d)), light(d));
            case "SATURATION": return luminosity(saturation(d, range(s)), light(d));
            case "COLOR": return luminosity(s, light(d));
            case "LUMINOSITY": return luminosity(d, light(s));
        }
        final double[] out = new double[3];
        for (int k = 0; k < 3; k++) out[k] = mixed(mode, s[k], d[k]);
        return out;
    }

    private static double mixed(String mode, double s, double d) {
        switch (mode) {
            case "COLOR_DODGE": return d == 0 ? 0 : s == 1 ? 1 : Math.min(1, d / (1 - s));
            case "COLOR_BURN": return d == 1 ? 1 : s == 0 ? 0 : 1 - Math.min(1, (1 - d) / s);
            case "HARD_LIGHT": return s <= .5 ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d);
            case "SOFT_LIGHT":
                if (s <= .5) return d - (1 - 2 * s) * d * (1 - d);
                return d + (2 * s - 1) * ((d <= .25 ? ((16 * d - 12) * d + 4) * d : Math.sqrt(d)) - d);
            case "DIFFERENCE": return Math.abs(d - s);
            case "EXCLUSION": return d + s - 2 * d * s;
            default: throw new AssertionError(mode);
        }
    }

    private static double light(double[] c) {
        return .3 * c[0] + .59 * c[1] + .11 * c[2];
    }

    private static double least(double[] c) {
        return Math.min(c[0], Math.min(c[1], c[2]));
    }

    private static double range(double[] c) {
        return Math.max(c[0], Math.max(c[1], c[2])) - least(c);
    }

    /** `c` with another difference between its highest and its lowest colour, which becomes 0. */
    private static double[] saturation(double[] c, double range) {
        final double[] out = new double[3];
        for (int k = 0; k < 3 && range(c) > 0; k++) out[k] = (c[k] - least(c)) * range / range(c);
        return out;
    }

    private static double[] luminosity(double[] c, double light) {
        final double[] out = c.clone();
        for (int k = 0; k < 3; k++) out[k] += light - light(c);
        final double least = least(out), most = least + range(out);
        for (int k = 0; k < 3; k++) {
            if (least < 0) out[k] = light + (out[k] - light) * light / (light - least);
            if (most > 1) out[k] = light + (out[k] - light) * (1 - light) / (most - light);
        }
        return out;
    }

    private static double blend(String mode, double s, double sa, double d, double da) {
        switch (mode) {
            case "CLEAR": return 0;
            case "SRC": return s;
            case "DST": return d;
            case "SRC_OVER": return s + (1 - sa) * d;
            case "DST_OVER": return d + (1 - da) * s;
            case "SRC_IN": return s * da;
            case "DST_IN": return d * sa;
            case "SRC_OUT": return (1 - da) * s;
            case "DST_OUT": return (1 - sa) * d;
            case "SRC_ATOP": return da * s + (1 - sa) * d;
            case "DST_ATOP": return sa * d + (1 - da) * s;
            case "XOR": return (1 - da) * s + (1 - sa) * d;
            case "DARKEN": return (1 - da) * s + (1 - sa) * d + Math.min(s * da, d * sa);
            case "LIGHTEN": return (1 - da) * s + (1 - sa) * d + Math.max(s * da, d * sa);
            case "MODULATE": return s * d;
            case "SCREEN": return s + d - s * d;
            case "PLUS": return Math.min(1, s + d);
            case "OVERLAY": return (1 - da) * s + (1 - sa) * d + (2 * d < da ? 2 * s * d : sa * da - 2 * (da - d) * (sa - s));
            case "MULTIPLY": return s * d + s * (1 - da) + d * (1 - sa);
            default: throw new AssertionError(mode);
        }
    }

    private static UnaryOperator<double[]> blending(String mode, int color) {
        final double[] s = premultiplied(color);
        return d -> blend(mode, s, d);
    }

    private static UnaryOperator<double[]> matrix(float[] m) {
        return d -> {
            final double[] in = {0, 0, 0, d[3]}, out = new double[4];
            for (int i = 0; i < 3 && d[3] > 0; i++) in[i] = d[i] / d[3];
            for (int i = 0; i < 4; i++) {
                out[i] = m[5 * i + 4] / 255;
                for (int k = 0; k < 4; k++) out[i] += m[5 * i + k] * in[k];
                out[i] = Math.max(0, Math.min(1, out[i]));
            }
            for (int i = 0; i < 3; i++) out[i] *= out[3];
            return out;
        };
    }

    /** What is drawn is compared multiplied by its alpha, as it is in memory. */
    private void drawn(String what, int[] actual, int alpha, UnaryOperator<double[]> filter, int... pixels) {
        for (int i = 0; i < pixels.length; i++) {
            final double[] d = premultiplied(pixels[i]), a = premultiplied(actual[i]);
            for (int k = 0; k < 4; k++) d[k] = Math.round(d[k] * alpha) / 255.0;  // steps that COLOR_DODGE makes larger
            final double[] e = filter.apply(d);
            for (int k = 0; k < 4; k++) {
                if (Math.abs(e[k] - a[k]) * 255 <= 2.5) continue;
                final StringBuilder expected = new StringBuilder();
                for (double v : e) expected.append(Math.round(v * 255)).append(' ');
                same(what + " of " + Integer.toHexString(pixels[i]) + " with alpha " + alpha, expected + "premultiplied", Integer.toHexString(actual[i]));
                return;
            }
        }
    }

    private static int[] draw(Bitmap b, Paint paint) {
        final Bitmap to = Bitmap.createBitmap(b.getWidth(), 1, Bitmap.Config.ARGB_8888);
        new Canvas(to).drawBitmap(b, 0, 0, paint);
        return pixels(to);
    }

    private static int[] pixels(Bitmap b) {
        final int[] pixels = new int[b.getWidth()];
        b.getPixels(pixels, 0, pixels.length, 0, 0, pixels.length, 1);
        return pixels;
    }

    private static Bitmap bitmap(int... pixels) {
        final Bitmap b = Bitmap.createBitmap(pixels.length, 1, Bitmap.Config.ARGB_8888);
        b.setPixels(pixels, 0, pixels.length, 0, 0, pixels.length, 1);
        return b;
    }

    private void filtered(String what, ColorFilter filter, UnaryOperator<double[]> expected) {
        final Bitmap b = bitmap(PIXELS);
        for (int alpha : new int[] {255, 128}) {
            final Paint paint = new Paint();
            paint.setAlpha(alpha);
            paint.setColorFilter(filter);
            drawn(what, draw(b, paint), alpha, expected, PIXELS);
        }
        // A plain shape has the same colour as a bitmap of that colour.
        for (int color : new int[] {0xff20c040, 0x80ff8000}) {
            final Paint paint = new Paint();
            paint.setColor(color);
            paint.setColorFilter(filter);
            final Bitmap to = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
            new Canvas(to).drawRect(0, 0, 1, 1, paint);
            drawn(what + " on a rectangle", pixels(to), 255, expected, color);
        }
    }

    private void modes() {
        for (int color : new int[] {0xff3080c0, 0x99e06010}) {
            for (PorterDuff.Mode mode : PorterDuff.Mode.values()) {
                final String name = mode == PorterDuff.Mode.MULTIPLY ? "MODULATE" : mode == PorterDuff.Mode.ADD ? "PLUS" : mode.name();
                part("PorterDuff " + mode, () -> filtered(Integer.toHexString(color), new PorterDuffColorFilter(color, mode), blending(name, color)));
                part("BlendMode " + name, () -> filtered(Integer.toHexString(color),
                        new BlendModeColorFilter(color, BlendMode.valueOf(name)), blending(name, color)));
            }
            part("BlendMode MULTIPLY", () -> filtered(Integer.toHexString(color),
                    new BlendModeColorFilter(color, BlendMode.MULTIPLY), blending("MULTIPLY", color)));
        }
        // Black, white and grey are where the formulas of these change.
        for (int color : new int[] {0xff3080c0, 0x99e06010, 0xffffffff, 0xff000000, 0x80808080, 0x60ffff00, 0}) {
            for (String mode : MORE_MODES) {
                part("BlendMode " + mode, () -> filtered(Integer.toHexString(color),
                        new BlendModeColorFilter(color, BlendMode.valueOf(mode)), blending(mode, color)));
            }
        }
    }

    private void matrices() {
        part("saturation", () -> {
            final ColorMatrix grey = new ColorMatrix();
            grey.setSaturation(0);
            filtered("0", new ColorMatrixColorFilter(grey), matrix(new float[] {
                    .213f, .715f, .072f, 0, 0, .213f, .715f, .072f, 0, 0, .213f, .715f, .072f, 0, 0, 0, 0, 0, 1, 0}));
            final ColorMatrix more = new ColorMatrix();
            more.setSaturation(1.5f);
            filtered("1.5", new ColorMatrixColorFilter(more), matrix(new float[] {
                    1.3935f, -.3575f, -.036f, 0, 0, -.1065f, 1.1425f, -.036f, 0, 0, -.1065f, -.3575f, 1.464f, 0, 0, 0, 0, 0, 1, 0}));
        });
        part("ColorMatrix", () -> {
            final float[] negative = {-1, 0, 0, 0, 255, 0, -1, 0, 0, 255, 0, 0, -1, 0, 255, 0, 0, 0, 1, 0};
            filtered("negative", new ColorMatrixColorFilter(negative), matrix(negative));
            final float[] alpha = {0, 0, 0, 0, 40, 0, 0, 0, 0, 80, 0, 0, 0, 0, 120, .5f, .25f, 0, 0, 30};
            filtered("alpha of the colours", new ColorMatrixColorFilter(new ColorMatrix(alpha)), matrix(alpha));
            final ColorMatrix a = new ColorMatrix(), b = new ColorMatrix(), both = new ColorMatrix();
            a.setRotate(0, 90);  // green becomes blue's share and so on
            same("rotated", true, Math.abs(a.getArray()[7] - 1) < 1e-6 && Math.abs(a.getArray()[11] + 1) < 1e-6 && a.getArray()[0] == 1);
            b.set(new float[] {.5f, 0, 0, 0, 10, 0, .25f, 0, 0, 20, 0, 0, 1, 0, 30, 0, 0, 0, 1, 0});
            both.setConcat(a, b);
            final float[] expected = {.5f, 0, 0, 0, 10, 0, 0, 1, 0, 30, 0, -.25f, 0, 0, -20, 0, 0, 0, 1, 0};
            for (int i = 0; i < 20; i++) same("concat " + i, true, Math.abs(both.getArray()[i] - expected[i]) < 1e-4);
            final ColorMatrix pre = new ColorMatrix(a), post = new ColorMatrix(b);
            pre.preConcat(b);
            post.postConcat(a);
            same("pre, post", true, pre.equals(both) && post.equals(both));
        });
        part("LightingColorFilter", () -> {
            final float[] m = {128 / 255f, 0, 0, 0, 16, 0, 1, 0, 0, 0, 0, 0, 64 / 255f, 0, 200, 0, 0, 0, 1, 0};
            filtered("", new LightingColorFilter(0x80ff40, 0x1000c8), matrix(m));
        });
    }

    private void others() {
        part("a copy", () -> {
            final Bitmap b = bitmap(0xffff0000, 0x8000ff00);
            final Paint paint = new Paint();
            paint.setColorFilter(new PorterDuffColorFilter(0xff0000ff, PorterDuff.Mode.SRC_ATOP));
            near("drawn", 0xff0000ff, draw(b, paint)[0]);
            near("drawn again", 0x800000ff, draw(b, paint)[1]);
            b.setPixel(1, 0, 0xff00ff00);
            near("another pixel", 0xff0000ff, draw(b, paint)[1]);
            paint.setColorFilter(new PorterDuffColorFilter(0xffffff00, PorterDuff.Mode.MULTIPLY));
            near("another filter", 0xffff0000, draw(b, paint)[0]);
            paint.setColorFilter(null);
            near("no filter", 0xff00ff00, draw(b, paint)[1]);
            paint.setColorFilter(new PorterDuffColorFilter(0xff0000ff, PorterDuff.Mode.ADD));
            final Bitmap to = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
            new Canvas(to).drawBitmap(b, new Rect(1, 0, 2, 1), new Rect(0, 0, 1, 1), paint);
            near("another part", 0xff00ffff, to.getPixel(0, 0));
        });
        part("ALPHA_8", () -> {
            final Bitmap mask = bitmap(0xff000000, 0x80000000, 0).copy(Bitmap.Config.ALPHA_8, false);
            final Paint paint = new Paint();
            paint.setColor(0xffff0000);
            paint.setColorFilter(new PorterDuffColorFilter(0x800000ff, PorterDuff.Mode.SRC_ATOP));
            drawn("SRC_ATOP", draw(mask, paint), 255, blending("SRC_ATOP", 0x800000ff), 0xffff0000, 0x80ff0000, 0);
            paint.setColorFilter(new PorterDuffColorFilter(0xff0000ff, PorterDuff.Mode.DST_OVER));
            drawn("DST_OVER", draw(mask, paint), 255, blending("DST_OVER", 0xff0000ff), 0xffff0000, 0x80ff0000, 0);
        });
        part("a gradient", () -> {
            final Paint paint = new Paint();
            paint.setAlpha(128);
            paint.setShader(new android.graphics.LinearGradient(0, 0, 4, 0, 0xffff0000, 0xffff0000, android.graphics.Shader.TileMode.CLAMP));
            paint.setColorFilter(new PorterDuffColorFilter(0x8000ff00, PorterDuff.Mode.SRC_IN));
            final Bitmap to = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
            new Canvas(to).drawRect(0, 0, 1, 1, paint);
            drawn("SRC_IN", pixels(to), 128, blending("SRC_IN", 0x8000ff00), 0xffff0000);
        });
        part("without alpha", () -> {
            final Bitmap b = bitmap(0xff204060);
            b.setHasAlpha(false);
            final Paint paint = new Paint();
            paint.setColorFilter(new PorterDuffColorFilter(0xffff0000, PorterDuff.Mode.SRC_IN));
            near("SRC_IN", 0xffff0000, draw(b, paint)[0]);
        });
    }

    private static int first(Drawable d) {
        final Bitmap to = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888);
        d.setBounds(0, 0, 4, 4);
        d.draw(new Canvas(to));
        return to.getPixel(1, 1);
    }

    private static int first(View v) {
        final int size = View.MeasureSpec.makeMeasureSpec(4, View.MeasureSpec.EXACTLY);
        v.measure(size, size);
        v.layout(0, 0, 4, 4);
        final Bitmap to = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888);
        v.draw(new Canvas(to));
        return to.getPixel(1, 1);
    }

    private void tints(Context context) {
        final Bitmap red = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888);
        red.eraseColor(0xffff0000);
        part("BitmapDrawable", () -> {
            final BitmapDrawable d = new BitmapDrawable(context.getResources(), red);
            d.setTint(0xff00ff00);
            near("setTint", 0xff00ff00, first(d));
            near("newDrawable", 0xff00ff00, first(d.getConstantState().newDrawable()));
            d.setTintMode(PorterDuff.Mode.ADD);
            near("setTintMode", 0xffffff00, first(d));
            d.setColorFilter(0xff0000ff, PorterDuff.Mode.SRC_IN);
            near("a filter goes before the tint", 0xff0000ff, first(d));
            d.clearColorFilter();
            near("clearColorFilter", 0xffffff00, first(d));
            d.setTintList(null);
            near("no tint", 0xffff0000, first(d));
        });
        part("ImageView", () -> {
            final ImageView view = new ImageView(context);
            view.setImageTintList(ColorStateList.valueOf(0xff00ff00));
            view.setImageBitmap(red);
            near("tinted before the image came", 0xff00ff00, first(view));
            view.setImageTintMode(PorterDuff.Mode.MULTIPLY);
            near("setImageTintMode", 0xff000000, first(view));
            view.setColorFilter(0xff0000ff);
            view.setImageBitmap(red);
            near("a filter", 0xff0000ff, first(view));
            same("getColorFilter", new PorterDuffColorFilter(0xff0000ff, PorterDuff.Mode.SRC_ATOP), view.getColorFilter());
            view.clearColorFilter();
            view.setImageTintList(null);
            near("none", 0xffff0000, first(view));
        });
    }
}
