package axrb.test.views;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.PorterDuffXfermode;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.view.View;
import android.widget.FrameLayout;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * What is drawn with a transfer mode, and in layers. The expected colours are computed here with the formulas in the documentation of
 * PorterDuff.Mode and BlendMode. A pixel that a shape covers only in part keeps as much of what was there, as in Skia, and all others stay as they are.
 */
final class Xfermodes extends Checks {
    private static final int SIZE = 24, BACK = 0xff2060c0;
    private static final int[] STRIPES = {BACK, 0x80c04020, 0};  // what is there

    private interface Draw {
        void on(Canvas canvas, Paint paint);
    }

    static void report(Context context) {
        final Xfermodes x = new Xfermodes();
        if ("0".equals(System.getenv("AXRB_DIRECT_BLEND"))) {
            x.off(context);
            x.report("xfermodes");
            return;
        }
        x.shapes();
        x.colours();
        x.sources();
        x.pictures();
        x.layers();
        x.views(context);
        x.report("xfermodes");
    }

    /** All of PorterDuff.Mode, and what BlendMode has besides. */
    private static List<Object> modes() {
        final List<Object> modes = new ArrayList<>(Arrays.asList(PorterDuff.Mode.values()));
        modes.add(BlendMode.MULTIPLY);
        for (String mode : ColorFilters.MORE_MODES) modes.add(BlendMode.valueOf(mode));
        return modes;
    }

    /** In BlendMode. */
    private static String name(Object mode) {
        return mode == PorterDuff.Mode.MULTIPLY ? "MODULATE" : mode == PorterDuff.Mode.ADD ? "PLUS" : mode.toString();
    }

    private static Paint paint(int color, Object mode) {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setColor(color);
        if (mode instanceof BlendMode) paint.setBlendMode((BlendMode) mode);
        else if (mode != null) paint.setXfermode(new PorterDuffXfermode((PorterDuff.Mode) mode));
        return paint;
    }

    private static Bitmap striped() {
        final Bitmap b = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
        for (int x = 0; x < SIZE; x++) {
            for (int y = 0; y < SIZE; y++) b.setPixel(x, y, STRIPES[x * STRIPES.length / SIZE]);
        }
        return b;
    }

    private static Bitmap filled(int width, int height, int color) {
        final Bitmap b = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
        b.eraseColor(color);
        return b;
    }

    private static int[] pixels(Bitmap b) {
        final int[] pixels = new int[b.getWidth() * b.getHeight()];
        b.getPixels(pixels, 0, b.getWidth(), 0, 0, b.getWidth(), b.getHeight());
        return pixels;
    }

    /** `color` with the mode on `there`, of which 1 - `coverage` stays. All of it multiplied by its alpha. */
    private static double[] blended(Object mode, int color, int there, double coverage) {
        final double[] s = ColorFilters.premultiplied(color), d = ColorFilters.premultiplied(there), out = ColorFilters.blend(name(mode), s, d);
        for (int k = 0; k < 4; k++) {
            if (mode == PorterDuff.Mode.ADD) out[k] = Math.min(1, coverage * s[k] + d[k]);  // the only one that Skia limits afterwards
            else out[k] = d[k] + coverage * (out[k] - d[k]);
        }
        return out;
    }

    private boolean compare(String what, double[] expected, int actual) {
        final double[] a = ColorFilters.premultiplied(actual);
        for (int k = 0; k < 4; k++) {
            if (Math.abs(expected[k] - a[k]) * 255 <= 2.6) continue;
            final StringBuilder text = new StringBuilder();
            for (double v : expected) text.append(Math.round(v * 255)).append(' ');
            same(what, text + "premultiplied", Integer.toHexString(actual));
            return false;
        }
        return true;
    }

    /** Draws with all modes. How much of each pixel is covered shows the same call without a mode, in a full colour on nothing. */
    private void everyMode(String what, Draw draw) {
        part(what, () -> {
            final int[] there = pixels(striped());
            for (int color : new int[] {0xff30c060, 0x9920e0a0}) {
                final Bitmap alone = filled(SIZE, SIZE, 0);
                draw.on(new Canvas(alone), paint(color | 0xff000000, null));
                final int[] covered = pixels(alone);
                int partly = 0;
                for (int c : covered) partly += c >>> 24 != 0 && c >>> 24 != 255 ? 1 : 0;
                same("has soft edges", true, partly > 0);
                for (Object mode : modes()) {
                    final Bitmap to = striped();
                    draw.on(new Canvas(to), paint(color, mode));
                    final int[] got = pixels(to);
                    for (int i = 0; i < got.length; i++) {
                        final String where = mode + " of " + Integer.toHexString(color) + " at " + i % SIZE + "," + i / SIZE;
                        if (covered[i] == 0) same(where, there[i], got[i]);
                        if (!compare(where, blended(mode, color, there[i], (covered[i] >>> 24) / 255.0), got[i])) break;
                    }
                }
            }
        });
    }

    /** With AXRB_DIRECT_BLEND=0 modes are ignored, and the alpha of a layer is in each call. */
    private void off(Context context) {
        final int red = 0xffff0000, green = 0xff00ff00;
        part("without modes", () -> {
            for (Object mode : modes()) {
                final Bitmap to = filled(5, 1, BACK);
                final Canvas canvas = new Canvas(to);
                canvas.drawRect(0, 0, 1, 1, paint(red, mode));
                canvas.drawBitmap(filled(1, 1, green), 1, 0, paint(0xff000000, mode));
                canvas.saveLayer(2, 0, 3, 1, paint(0xff000000, mode));
                canvas.drawRect(2, 0, 4, 1, paint(red, null));
                canvas.restore();
                final int[] got = pixels(to), expected = {red, green, red, red};
                for (int i = 0; i < 4; i++) colour(mode + " at " + i, expected[i], got[i]);
            }
            for (PorterDuff.Mode mode : PorterDuff.Mode.values()) {
                final Bitmap to = filled(5, 1, BACK);
                final Canvas canvas = new Canvas(to);
                canvas.clipRect(4, 0, 5, 1);
                canvas.drawColor(0x80ffffff, mode);
                final int[] got = pixels(to);
                near(mode + " of drawColor", mode == PorterDuff.Mode.CLEAR ? 0 : mode == PorterDuff.Mode.SRC ? 0x80ffffff : 0xff90b0e0, got[4]);
            }
        });
        part("without layers", () -> {
            final Bitmap to = filled(3, 1, 0xff000000);
            final Canvas canvas = new Canvas(to);
            canvas.saveLayerAlpha(0, 0, 1, 1, 128);
            canvas.drawRect(0, 0, 2, 1, paint(red, null));
            canvas.drawRect(1, 0, 3, 1, paint(green, null));
            canvas.restore();
            near("alone", 0xff800000, to.getPixel(0, 0));
            near("both", 0xff408000, to.getPixel(1, 0));
            near("outside", 0xff008000, to.getPixel(2, 0));
        });
        part("the paint of a view's layer", () -> {
            final View view = new View(context);
            view.setBackgroundColor(red);
            view.setLayerType(View.LAYER_TYPE_HARDWARE, paint(0, PorterDuff.Mode.CLEAR));
            final FrameLayout window = new FrameLayout(context);
            window.addView(view);
            window.layout(0, 0, 1, 1);
            view.layout(0, 0, 1, 1);
            final Bitmap to = filled(1, 1, BACK);
            window.draw(new Canvas(to));
            colour("ignored", red, to.getPixel(0, 0));
        });
    }

    private void shapes() {
        everyMode("a rectangle", (c, p) -> c.drawRect(2.5f, 3.25f, 21.5f, 20, p));
        everyMode("a round rectangle", (c, p) -> c.drawRoundRect(2, 3, 22, 20, 6, 5, p));
        everyMode("a circle", (c, p) -> c.drawCircle(12, 12, 10.5f, p));
        everyMode("an arc", (c, p) -> c.drawArc(2, 2, 22, 22, 30, 200, true, p));
        everyMode("a line", (c, p) -> {
            p.setStrokeWidth(5);
            p.setStrokeCap(Paint.Cap.SQUARE);
            c.drawLine(4, 5, 20, 18, p);
        });
        everyMode("a stroke", (c, p) -> {
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(4);
            c.drawOval(4, 5, 20, 19, p);
        });
        everyMode("a path", (c, p) -> {
            final Path path = new Path();
            path.moveTo(3, 20);
            path.quadTo(4, -8, 21, 12);
            path.cubicTo(20, 14, 12, 8, 12, 22);
            path.close();
            c.drawPath(path, p);
        });
        everyMode("a pointed stroke", (c, p) -> {
            final Path path = new Path();
            path.moveTo(9, 22);
            path.lineTo(12, 9);
            path.lineTo(15, 22);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(3);
            p.setStrokeMiter(10);
            c.drawPath(path, p);
        });
        everyMode("a thick path with ends", (c, p) -> {
            final Path path = new Path();
            path.moveTo(8, 9);
            path.lineTo(15, 14);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(13);
            p.setStrokeMiter(0);
            p.setStrokeCap(Paint.Cap.SQUARE);
            c.drawPath(path, p);
        });
        everyMode("a text", (c, p) -> {
            p.setTextSize(20);
            c.drawText("Ag", 0, 17, p);
        });
        everyMode("turned and clipped", (c, p) -> {
            c.clipRect(3, 4, 23, 21);
            c.rotate(25, 12, 12);
            c.scale(1.5f, 1);
            c.drawRect(3, 5, 13, 19, p);
        });
        everyMode("a bitmap", (c, p) -> {
            final Bitmap b = filled(5, 4, p.getColor());
            p.setColor(0xff000000);
            c.drawBitmap(b, null, new RectF(1.5f, 2.25f, 22.5f, 21), p);
        });
        everyMode("a turned bitmap", (c, p) -> {
            final Bitmap b = filled(16, 14, p.getColor());
            p.setColor(0xff000000);
            final Matrix m = new Matrix();
            m.setRotate(-20);
            m.postTranslate(2, 7);
            c.drawBitmap(b, m, p);
        });
        everyMode("a shader", (c, p) -> {
            p.setShader(new LinearGradient(0, 0, SIZE, 0, p.getColor(), p.getColor(), Shader.TileMode.CLAMP));
            p.setColor(0xff000000);
            c.drawCircle(12, 12, 10, p);
        });
    }

    /** Calls that cover all of the clip. */
    private void colours() {
        for (int how = 0; how < 3; how++) {
            final int call = how;
            part(call == 0 ? "drawColor" : call == 1 ? "drawPaint" : "drawPaint with a shader", () -> {
                for (int color : new int[] {0xff30c060, 0x9920e0a0}) {
                    for (Object mode : modes()) {
                        if (call == 0 && mode instanceof BlendMode) continue;
                        final Bitmap to = striped();
                        final Canvas canvas = new Canvas(to);
                        canvas.clipRect(2, 5, 22, 20);
                        final Paint paint = paint(call == 2 ? 0xff000000 : color, mode);
                        if (call == 2) paint.setShader(new LinearGradient(0, 0, SIZE, 0, color, color, Shader.TileMode.CLAMP));
                        if (call == 0) canvas.drawColor(color, (PorterDuff.Mode) mode);
                        else canvas.drawPaint(paint);
                        final int[] there = pixels(striped()), got = pixels(to);
                        for (int i = 0; i < got.length; i++) {
                            final int x = i % SIZE, y = i / SIZE;
                            final String where = mode + " of " + Integer.toHexString(color) + " at " + x + "," + y;
                            if (x < 2 || x >= 22 || y < 5 || y >= 20) same(where, there[i], got[i]);
                            else if (!compare(where, blended(mode, color, there[i], 1), got[i])) break;
                        }
                    }
                }
            });
        }
    }

    private void sources() {
        part("the alpha of the paint", () -> {
            final Bitmap to = filled(1, 1, BACK);
            new Canvas(to).drawBitmap(filled(1, 1, 0xff30c060), 0, 0, paint(0x80000000, PorterDuff.Mode.DST_IN));
            compare("DST_IN", blended(PorterDuff.Mode.DST_IN, 0x80000000, BACK, 1), to.getPixel(0, 0));
        });
        part("a part of a bitmap", () -> {
            final Bitmap b = Bitmap.createBitmap(6, 5, Bitmap.Config.ARGB_8888), to = filled(8, 8, BACK);
            for (int i = 0; i < 30; i++) b.setPixel(i % 6, i / 6, 0xff000000 | i * 8 << 16 | i);
            final Canvas canvas = new Canvas(to);
            canvas.translate(-1, 1);
            canvas.clipRect(4, 2, 7, 5);
            canvas.drawBitmap(b, new Rect(1, 1, 6, 5), new Rect(3, 1, 8, 5), paint(0xff000000, PorterDuff.Mode.SRC));
            for (int y = 0; y < 8; y++) {
                for (int x = 0; x < 8; x++) {
                    final boolean drawn = x >= 3 && x < 6 && y >= 3 && y < 6;
                    colour(x + "," + y, drawn ? b.getPixel(x - 1, y - 1) : BACK, to.getPixel(x, y));
                }
            }
        });
        part("a mask", () -> {
            final Bitmap mask = Bitmap.createBitmap(2, 1, Bitmap.Config.ALPHA_8), to = filled(2, 1, BACK);
            mask.setPixel(0, 0, 0xff000000);
            new Canvas(to).drawBitmap(mask, 0, 0, paint(0xff30c060, PorterDuff.Mode.SRC));
            colour("covered", 0xff30c060, to.getPixel(0, 0));
            colour("empty", 0, to.getPixel(1, 0));
        });
        part("a colour filter", () -> {
            final Bitmap to = filled(1, 1, BACK);
            final Paint paint = paint(0xff000000, PorterDuff.Mode.ADD);
            paint.setColorFilter(new PorterDuffColorFilter(0xff400000, PorterDuff.Mode.SRC_IN));
            new Canvas(to).drawBitmap(filled(1, 1, 0xffffffff), 0, 0, paint);
            colour("comes first", 0xff6060c0, to.getPixel(0, 0));
        });
        part("the paint", () -> {
            final Bitmap to = filled(1, 1, BACK);
            final Paint paint = paint(0, PorterDuff.Mode.CLEAR);
            final Paint copy = new Paint(paint);
            copy.setXfermode(null);
            new Canvas(to).drawRect(0, 0, 1, 1, copy);
            colour("without a mode", BACK, to.getPixel(0, 0));
            copy.set(paint);
            new Canvas(to).drawRect(0, 0, 1, 1, copy);
            colour("as set", 0, to.getPixel(0, 0));
        });
        part("BlendMode of a paint", () -> {
            final Paint paint = new Paint();
            same("at first", true, paint.getBlendMode() == null);
            for (BlendMode mode : BlendMode.values()) {
                paint.setBlendMode(mode);
                same("set", mode, paint.getBlendMode());
                same("of a copy", mode, new Paint(paint).getBlendMode());
                same("has an Xfermode", true, paint.getXfermode() != null);
            }
            paint.setBlendMode(null);
            same("none", true, paint.getBlendMode() == null && paint.getXfermode() == null);
            for (PorterDuff.Mode mode : PorterDuff.Mode.values()) {
                paint.setXfermode(new PorterDuffXfermode(mode));
                same("of a PorterDuffXfermode", BlendMode.valueOf(name(mode)), paint.getBlendMode());
            }
            paint.reset();
            same("after reset()", true, paint.getBlendMode() == null);
        });
        part("a bitmap without alpha", () -> {
            final Bitmap to = Bitmap.createBitmap(2, 1, Bitmap.Config.RGB_565);
            to.eraseColor(0xffffffff);
            final Canvas canvas = new Canvas(to);
            canvas.drawRect(0, 0, 1, 1, paint(0, PorterDuff.Mode.CLEAR));
            colour("CLEAR", 0xff000000, to.getPixel(0, 0));
            canvas.drawRect(0, 0, 2, 1, paint(0xff0000ff, PorterDuff.Mode.DST_OVER));
            colour("DST_OVER", 0xff000000, to.getPixel(0, 0));
            colour("DST_OVER", 0xffffffff, to.getPixel(1, 0));
        });
        part("nothing", () -> {
            final Bitmap to = filled(4, 4, BACK);
            final Canvas canvas = new Canvas(to);
            canvas.drawRect(9, 9, 12, 12, paint(0, PorterDuff.Mode.CLEAR));
            canvas.drawRect(-9, -9, 0, 0, paint(0, PorterDuff.Mode.CLEAR));
            canvas.drawText("  ", 0, 3, paint(0, PorterDuff.Mode.CLEAR));
            canvas.drawBitmap(filled(2, 2, 0xff000000), 1e9f, 0, paint(0, PorterDuff.Mode.CLEAR));
            canvas.drawRect(-1e9f, 1, 1e9f, 2, paint(0, PorterDuff.Mode.CLEAR));
            for (int i = 0; i < 16; i++) colour("at " + i, i / 4 == 1 ? 0 : BACK, to.getPixel(i % 4, i / 4));
        });
    }

    /** The ways in which libraries cut pictures. */
    private void pictures() {
        final int size = 40;
        final Bitmap picture = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888);
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) picture.setPixel(x, y, 0xff000000 | x * 6 << 16 | y * 6 << 8);
        }
        final Bitmap[] round = {filled(size, size, 0), filled(size, size, 0), filled(size, size, 0), filled(size, size, 0)};
        part("round pictures", () -> {
            Canvas canvas = new Canvas(round[0]);  // a circle, and the picture where it is
            canvas.drawCircle(20, 20, 20, paint(0xff000000, null));
            canvas.drawBitmap(picture, null, new RectF(0, 0, size, size), paint(0xff000000, PorterDuff.Mode.SRC_IN));
            canvas = new Canvas(round[1]);  // the picture, of which a mask leaves the circle
            final Bitmap mask = filled(size, size, 0);
            new Canvas(mask).drawCircle(20, 20, 20, paint(0xffffffff, null));
            canvas.drawBitmap(picture, 0, 0, null);
            canvas.drawBitmap(mask, 0, 0, paint(0xff000000, PorterDuff.Mode.DST_IN));
            canvas = new Canvas(round[2]);  // the same in a layer
            canvas.drawBitmap(picture, 0, 0, null);
            canvas.saveLayer(null, paint(0xff000000, PorterDuff.Mode.DST_IN));
            canvas.drawCircle(20, 20, 20, paint(0xff000000, null));
            canvas.restore();
            canvas = new Canvas(round[3]);  // the picture, of which all but a circle is cleared
            canvas.drawBitmap(picture, 0, 0, null);
            final Path corners = new Path();
            corners.addCircle(20, 20, 20, Path.Direction.CW);
            corners.setFillType(Path.FillType.INVERSE_EVEN_ODD);
            canvas.drawPath(corners, paint(0, PorterDuff.Mode.CLEAR));
            for (int way = 0; way < round.length; way++) {
                for (int[] corner : new int[][] {{0, 0}, {39, 0}, {0, 39}, {39, 39}, {4, 4}, {35, 5}}) {
                    colour(way + " at " + corner[0] + "," + corner[1], 0, round[way].getPixel(corner[0], corner[1]));
                }
                for (int[] at : new int[][] {{20, 20}, {20, 1}, {1, 20}, {38, 20}, {8, 8}, {31, 32}}) {
                    near(way + " at " + at[0] + "," + at[1], picture.getPixel(at[0], at[1]), round[way].getPixel(at[0], at[1]));
                }
            }
        });
    }

    private void layers() {
        final int red = 0xffff0000, green = 0xff00ff00;
        part("an empty layer", () -> {
            final Bitmap to = filled(4, 4, BACK);
            final Canvas canvas = new Canvas(to);
            canvas.saveLayer(null, null);
            canvas.drawColor(red);
            canvas.save();
            canvas.restore();
            canvas.drawRect(1, 0, 4, 4, paint(0, PorterDuff.Mode.CLEAR));
            canvas.restore();
            colour("drawn", red, to.getPixel(0, 0));
            colour("cleared", BACK, to.getPixel(1, 0));
        });
        part("alpha", () -> {
            for (int how = 0; how < 3; how++) {
                final Bitmap to = filled(3, 1, 0xff000000);
                final Canvas canvas = new Canvas(to);
                final Paint half = paint(0x80ffffff, null);
                if (how == 0) canvas.saveLayerAlpha(0, 0, 3, 1, 128);
                else if (how == 1) canvas.saveLayer(0, 0, 3, 1, half);
                else canvas.saveLayerAlpha(null, 128, Canvas.ALL_SAVE_FLAG);
                half.setAlpha(255);  // the layer has the paint as it was
                canvas.drawRect(0, 0, 2, 1, paint(red, null));
                canvas.drawRect(1, 0, 3, 1, paint(green, null));
                canvas.restore();
                near(how + " below", 0xff800000, to.getPixel(0, 0));
                near(how + " above", 0xff008000, to.getPixel(1, 0));  // not a mix of both
                near(how + " alone", 0xff008000, to.getPixel(2, 0));
            }
        });
        part("a colour filter", () -> {
            final Bitmap to = filled(2, 1, BACK);
            final Canvas canvas = new Canvas(to);
            final Paint paint = new Paint();
            paint.setColorFilter(new PorterDuffColorFilter(red, PorterDuff.Mode.SRC_IN));
            canvas.saveLayer(null, paint);
            canvas.drawRect(0, 0, 1, 1, paint(green, null));
            canvas.restore();
            colour("drawn", red, to.getPixel(0, 0));
            colour("empty", BACK, to.getPixel(1, 0));
        });
        part("every mode", () -> {
            for (Object mode : modes()) {
                final Bitmap to = striped();
                final Canvas canvas = new Canvas(to);
                canvas.clipRect(0, 2, SIZE, 20);
                canvas.saveLayer(0, 2, SIZE, 12, paint(0xff000000, mode));  // what changes empty pixels does so in all of the clip
                canvas.drawRect(0, 0, SIZE, 10, paint(0x9920e0a0, null));
                canvas.restore();
                final int[] there = pixels(striped()), got = pixels(to);
                for (int i = 0; i < got.length; i++) {
                    final int y = i / SIZE;
                    final String where = mode + " at " + i % SIZE + "," + y;
                    if (y < 2 || y >= 20) same(where, there[i], got[i]);
                    else if (!compare(where, blended(mode, y < 10 ? 0x9920e0a0 : 0, there[i], 1), got[i])) break;
                }
            }
        });
        part("bounds, clips and matrices", () -> {
            final Bitmap to = filled(12, 12, BACK);
            final Canvas canvas = new Canvas(to);
            canvas.translate(2, 1);
            final int count = canvas.saveLayer(1, 1, 5, 6, null);
            same("count", 1, count);
            final Rect clip = new Rect();
            canvas.getClipBounds(clip);
            same("clip", new Rect(1, 1, 5, 6), clip);
            canvas.translate(1, 0);
            canvas.saveLayer(null, null);
            canvas.drawColor(red);
            canvas.drawRect(1, 2, 2, 3, paint(0, PorterDuff.Mode.CLEAR));
            canvas.restore();
            canvas.drawRect(2, 3, 3, 4, paint(green, null));
            final float[] m = new float[9];
            canvas.getMatrix().getValues(m);
            same("matrix", "3.0 1.0", m[Matrix.MTRANS_X] + " " + m[Matrix.MTRANS_Y]);
            canvas.restoreToCount(count);
            canvas.drawRect(6, 6, 7, 7, paint(green, null));
            for (int y = 0; y < 12; y++) {
                for (int x = 0; x < 12; x++) {
                    int expected = x >= 3 && x < 7 && y >= 2 && y < 7 ? red : BACK;
                    if (x == 4 && y == 3) expected = BACK;
                    if (x == 5 && y == 4 || x == 8 && y == 7) expected = green;
                    colour(x + "," + y, expected, to.getPixel(x, y));
                }
            }
        });
        part("nothing", () -> {
            final Bitmap to = filled(4, 4, BACK);
            final Canvas canvas = new Canvas(to);
            canvas.save();
            canvas.clipRect(2, 2, 2, 2);
            canvas.saveLayer(null, null);
            canvas.drawColor(red);
            canvas.restore();
            canvas.restore();
            canvas.saveLayer(9, 9, 12, 12, null);
            canvas.drawColor(red);
            canvas.restore();
            canvas.saveLayerAlpha(null, 0);
            canvas.drawColor(red);
            canvas.restore();
            colour("drawn", BACK, to.getPixel(3, 3));
            same("saves", 1, canvas.getSaveCount());
            canvas.drawColor(red);
            colour("afterwards", red, to.getPixel(3, 3));
        });
    }

    /** What a view with a layer clears is missing in its layer, not in the window. */
    private void views(Context context) {
        part("the layer of a view", () -> {
            for (int type : new int[] {View.LAYER_TYPE_HARDWARE, View.LAYER_TYPE_SOFTWARE}) {
                final int[] radius = {0};
                final View hole = new View(context) {
                    @Override
                    protected void onDraw(Canvas canvas) {
                        canvas.drawColor(0xffff0000);
                        if (radius[0] > 0) canvas.drawRect(0, 0, radius[0], radius[0], paint(0, PorterDuff.Mode.CLEAR));
                    }
                };
                hole.setLayerType(type, null);
                final FrameLayout window = new FrameLayout(context);
                window.setBackgroundColor(BACK);
                window.addView(hole, new FrameLayout.LayoutParams(6, 6));
                window.measure(View.MeasureSpec.makeMeasureSpec(8, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(8, View.MeasureSpec.EXACTLY));
                window.layout(0, 0, 8, 8);
                for (int frame = 0; frame < 4; frame++) {
                    radius[0] = frame == 2 ? 0 : 3;
                    final Bitmap to = filled(8, 8, 0);
                    window.draw(new Canvas(to));
                    colour("frame " + frame + " in the hole", radius[0] == 0 ? 0xffff0000 : BACK, to.getPixel(1, 1));
                    colour("frame " + frame + " beside it", 0xffff0000, to.getPixel(4, 4));
                    colour("frame " + frame + " outside", BACK, to.getPixel(7, 7));
                }
            }
        });
        part("the hole of a SurfaceView", () -> {
            final Bitmap to = filled(4, 4, BACK);
            final Canvas canvas = new Canvas(to);
            canvas.translate(1, 0);
            canvas.saveLayer(null, null);
            canvas.drawColor(0xffff0000);
            canvas.saveLayer(0, 1, 3, 4, null);
            canvas.clipRect(0, 0, 1, 4);
            Canvas.class.getMethod("punchHole").invoke(canvas);
            canvas.restore();
            canvas.restore();
            for (int i = 0; i < 16; i++) colour("at " + i, i % 4 == 1 && i > 3 ? 0 : 0xffff0000, to.getPixel(i % 4, i / 4));
        });
        part("the paint of a layer", () -> {
            final View view = new View(context);
            view.setBackgroundColor(0xffffffff);
            final Paint paint = new Paint();
            paint.setColorFilter(new PorterDuffColorFilter(0xffff0000, PorterDuff.Mode.MULTIPLY));
            view.setLayerType(View.LAYER_TYPE_HARDWARE, paint);
            final FrameLayout window = new FrameLayout(context);
            window.addView(view);
            window.layout(0, 0, 4, 4);
            view.layout(0, 0, 4, 4);
            Bitmap to = filled(4, 4, BACK);
            window.draw(new Canvas(to));
            colour("filtered", 0xffff0000, to.getPixel(1, 1));
            view.setLayerType(View.LAYER_TYPE_NONE, paint);
            window.draw(new Canvas(to));
            colour("without a layer", 0xffffffff, to.getPixel(1, 1));
        });
    }
}
