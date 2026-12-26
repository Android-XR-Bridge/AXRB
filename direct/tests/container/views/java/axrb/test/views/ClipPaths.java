package axrb.test.views;

import android.app.Dialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Region;
import android.graphics.Shader;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.view.View;
import android.view.ViewOutlineProvider;
import android.view.Window;
import android.widget.FrameLayout;
import android.widget.ImageView;

/**
 * Canvases that clip to paths, and views that clip to their outline. A pixel that a path covers in part gets as much of what is
 * drawn, as in Skia. How much that is shows the path itself, drawn in black.
 */
final class ClipPaths extends Checks {
    private static final int SIZE = 40, BACK = 0xff2060c0;
    private static final double[] ALL = new double[SIZE * SIZE];

    static {
        java.util.Arrays.fill(ALL, 1);
    }

    private interface Draw {
        void on(Canvas canvas);
    }

    static void report(Context context) {
        final ClipPaths c = new ClipPaths();
        if ("0".equals(System.getenv("AXRB_DIRECT_CLIP_PATHS"))) {
            c.off(context);
        } else {
            c.shapes();
            c.draws();
            c.rects();
            c.turned();
            c.turnedViews(context);
            c.saves();
            c.layers();
            c.outlines(context);
            c.drawables();
        }
        c.report("clip_paths");
    }

    // --- what is expected ---------------------------------------------------------------

    private static Bitmap filled(int color) {
        final Bitmap b = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
        b.eraseColor(color);
        return b;
    }

    private static int[] pixels(Bitmap b) {
        final int[] pixels = new int[b.getWidth() * b.getHeight()];
        b.getPixels(pixels, 0, b.getWidth(), 0, 0, b.getWidth(), b.getHeight());
        return pixels;
    }

    private static Paint paint(int color, PorterDuff.Mode mode) {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setColor(color);
        if (mode != null) paint.setXfermode(new PorterDuffXfermode(mode));
        return paint;
    }

    /** How much of each pixel is in the path. */
    private static double[] inside(Path path, Matrix matrix) {
        final Bitmap b = filled(0);
        final Canvas canvas = new Canvas(b);
        canvas.concat(matrix);
        canvas.drawPath(path, paint(0xff000000, null));
        final double[] share = new double[SIZE * SIZE];
        final int[] pixels = pixels(b);
        for (int i = 0; i < share.length; i++) share[i] = (pixels[i] >>> 24) / 255.0;
        return share;
    }

    private static double[] inside(Path path) {
        return inside(path, new Matrix());
    }

    private static double[] outside(double[] share) {
        final double[] out = new double[share.length];
        for (int i = 0; i < out.length; i++) out[i] = 1 - share[i];
        return out;
    }

    private static double[] both(double[] a, double[] b) {
        final double[] out = new double[a.length];
        for (int i = 0; i < out.length; i++) out[i] = a[i] * b[i];
        return out;
    }

    private static double[] rect(int l, int t, int r, int b) {
        final double[] out = new double[SIZE * SIZE];
        for (int y = t; y < b; y++) for (int x = l; x < r; x++) out[y * SIZE + x] = 1;
        return out;
    }

    /** What `clip` leaves of `draw` is `share` of each pixel; the rest is as before. */
    private void clipped(String what, double[] share, Draw clip, Draw draw) {
        part(what, () -> {
            for (int back : new int[] {BACK, 0x80206030}) {
                final Bitmap whole = filled(back), got = filled(back);
                draw.on(new Canvas(whole));
                final Canvas canvas = new Canvas(got);
                final int count = canvas.save();
                clip.on(canvas);
                draw.on(canvas);
                canvas.restoreToCount(count);
                same("after restore", new Rect(0, 0, SIZE, SIZE), canvas.getClipBounds());
                compare(pixels(filled(back)), pixels(whole), share, pixels(got));
            }
        });
    }

    private void compare(int[] before, int[] whole, double[] share, int[] got) {
        for (int i = 0; i < got.length; i++) {
            if (Double.isNaN(share[i])) continue;
            final double[] b = ColorFilters.premultiplied(before[i]), w = ColorFilters.premultiplied(whole[i]), g = ColorFilters.premultiplied(got[i]);
            for (int k = 0; k < 4; k++) {
                final double expected = b[k] + share[i] * (w[k] - b[k]);
                // In the edges it is a little more or less for a clip than for a shape, and more if several calls draw there.
                if (Math.abs(expected - g[k]) * 255 <= (share[i] == 0 || share[i] == 1 ? 5.1 : 32)) continue;
                same("at " + i % SIZE + "," + i / SIZE + " with " + Math.round(share[i] * 100) + " % of " + Integer.toHexString(whole[i]) + " on "
                        + Integer.toHexString(before[i]) + ", channel " + k, Math.round(expected * 255), Math.round(g[k] * 255));
                return;
            }
        }
    }

    // --- paths ---------------------------------------------------------------------------

    private static final Path CIRCLE = new Path(), CARD = new Path(), STAR = new Path(), TWO = new Path();

    static {
        CIRCLE.addCircle(18.5f, 21, 14, Path.Direction.CW);
        CARD.addRoundRect(new RectF(4, 6, 36, 33), 9, 9, Path.Direction.CW);
        for (int i = 0; i < 5; i++) {
            final double a = Math.PI * 0.8 * i;
            final float x = 20 + 17 * (float) Math.sin(a), y = 20 - 17 * (float) Math.cos(a);
            if (i == 0) STAR.moveTo(x, y); else STAR.lineTo(x, y);
        }
        STAR.close();
        TWO.addRoundRect(new RectF(2, 2, 38, 38), new float[] {16, 16, 0, 0, 16, 8, 3, 3}, Path.Direction.CW);
        TWO.addCircle(20, 20, 9.5f, Path.Direction.CCW);
    }

    private static final Draw FILL = canvas -> canvas.drawColor(0xffe0a020);

    private void shapes() {
        final Path star = new Path(STAR), inverse = new Path(CARD), open = new Path();
        star.setFillType(Path.FillType.EVEN_ODD);
        inverse.setFillType(Path.FillType.INVERSE_WINDING);
        open.moveTo(5, 5);
        open.quadTo(39, 4, 30, 30);
        open.lineTo(12, 36);  // is closed for this
        final Matrix turned = new Matrix();
        turned.setRotate(20, 20, 20);
        turned.preScale(0.8f, 1.1f);
        clipped("circle", inside(CIRCLE), c -> c.clipPath(CIRCLE), FILL);
        clipped("card", inside(CARD), c -> c.clipPath(CARD), FILL);
        clipped("star", inside(STAR), c -> c.clipPath(STAR), FILL);
        clipped("even-odd star", inside(star), c -> c.clipPath(star), FILL);
        clipped("ring", inside(TWO), c -> c.clipPath(TWO), FILL);
        clipped("open", inside(open), c -> c.clipPath(open), FILL);
        clipped("turned", inside(CARD, turned), c -> {
            c.save();  // the matrix is that of the clip only
            c.concat(turned);
            c.clipPath(CARD);
            c.setMatrix(null);
        }, FILL);
        clipped("inverse", outside(inside(CARD)), c -> c.clipPath(inverse), FILL);
        clipped("out", outside(inside(CIRCLE)), c -> c.clipOutPath(CIRCLE), FILL);
        clipped("out of a ring", outside(inside(TWO)), c -> c.clipOutPath(TWO), FILL);
        clipped("DIFFERENCE", outside(inside(STAR)), c -> c.clipPath(STAR, Region.Op.DIFFERENCE), FILL);
        clipped("INTERSECT", inside(STAR), c -> c.clipPath(STAR, Region.Op.INTERSECT), FILL);
        clipped("two", both(inside(CARD), inside(CIRCLE)), c -> {
            c.clipPath(CARD);
            c.clipPath(CIRCLE);
        }, FILL);
        clipped("in and out", both(inside(CARD), outside(inside(CIRCLE))), c -> {
            c.clipOutPath(CIRCLE);
            c.clipPath(CARD);
        }, FILL);
        clipped("with a rectangle", both(inside(CIRCLE), rect(10, 0, 25, 30)), c -> {
            c.clipRect(10, 0, 25, 30);
            c.clipPath(CIRCLE);
        }, FILL);
        clipped("nothing", rect(0, 0, 0, 0), c -> same("result", false, c.clipPath(new Path())), FILL);
        clipped("outside of the canvas", rect(0, 0, 0, 0), c -> {
            c.translate(100, 0);
            same("result", false, c.clipPath(CIRCLE));
            c.translate(-100, 0);
        }, FILL);
        clipped("out, elsewhere", ALL, c -> {
            c.translate(100, 0);
            same("result", true, c.clipOutPath(CIRCLE));
            c.translate(-100, 0);
        }, FILL);
    }

    /** All kinds of calls, with the modes that need the pixels below. */
    private void draws() {
        final Bitmap picture = filled(0xffc04080);
        new Canvas(picture).drawCircle(20, 20, 12, paint(0x8040ff40, PorterDuff.Mode.SRC));
        final Paint tiles = paint(0xff000000, null);
        tiles.setShader(new BitmapShader(picture, Shader.TileMode.REPEAT, Shader.TileMode.REPEAT));
        final Draw[] draws = {
            c -> c.drawRect(3, 3, 37, 37, paint(0xa0ffffff, null)),
            c -> c.drawOval(new RectF(0, 5, 40, 35), paint(0xff10c0c0, null)),
            c -> c.drawBitmap(picture, 0, 0, null),
            c -> c.drawBitmap(picture, new Rect(0, 0, 20, 40), new RectF(-3, 0, 43, 40), paint(0x90000000, null)),
            c -> c.drawPaint(tiles),
            c -> c.drawText("WMWMW", 0, 30, text()),
            c -> c.drawLine(0, 0, 40, 40, text()),
            c -> c.drawColor(0x60ff0000),
            c -> c.drawColor(0, PorterDuff.Mode.CLEAR),
            c -> c.drawColor(0x8030c030, PorterDuff.Mode.SRC),
            c -> c.drawColor(0xff80c0ff, PorterDuff.Mode.MULTIPLY),
            c -> c.drawRect(0, 0, 40, 25.5f, paint(0, PorterDuff.Mode.CLEAR)),
            c -> c.drawOval(new RectF(2, 2, 38, 38), paint(0xc0ffc040, PorterDuff.Mode.SRC)),
            c -> c.drawOval(new RectF(2, 2, 38, 38), paint(0x80ffffff, PorterDuff.Mode.DST_IN)),
            c -> c.drawBitmap(picture, 0, 0, paint(0xff000000, PorterDuff.Mode.SRC)),
            c -> c.drawBitmap(picture, 0, 0, paint(0xff000000, PorterDuff.Mode.XOR)),
        };
        for (int i = 0; i < draws.length; i++) {
            clipped("drawing " + i, inside(CARD), c -> c.clipPath(CARD), draws[i]);
            clipped("drawing " + i + " out", outside(inside(TWO)), c -> c.clipOutPath(TWO), draws[i]);
        }
    }

    private static Paint text() {
        final Paint paint = paint(0xff000000, null);
        paint.setTextSize(24);
        paint.setStrokeWidth(5);
        return paint;
    }

    private void rects() {
        final Path whole = new Path(), half = new Path();
        whole.addRect(5, 7.1f, 30, 34.9f, Path.Direction.CCW);
        half.addRect(5.5f, 7.25f, 30, 34.75f, Path.Direction.CW);
        clipped("whole pixels", rect(5, 7, 30, 35), c -> c.clipPath(whole), FILL);
        clipped("parts of pixels", inside(half), c -> c.clipPath(half), FILL);
        clipped("all but a path of whole pixels", outside(rect(5, 7, 30, 35)), c -> c.clipOutPath(whole), FILL);
        clipped("clipOutRect", outside(rect(10, 8, 21, 30)), c -> c.clipOutRect(new RectF(10.4f, 7.6f, 20.7f, 30.2f)), FILL);
        clipped("clipOutRect with integers", outside(rect(10, 8, 21, 30)), c -> c.clipOutRect(new Rect(10, 8, 21, 30)), FILL);
        clipped("clipRect with DIFFERENCE", outside(rect(10, 8, 21, 30)), c -> c.clipRect(10, 8, 21, 30, Region.Op.DIFFERENCE), FILL);
        final int[][] edges = {{0, 0, 40, 12}, {-5, 30, 45, 40}, {0, -1, 7, 41}, {33, 0, 40, 40}};
        for (int[] e : edges) {
            clipped("all but a side", outside(rect(Math.max(0, e[0]), Math.max(0, e[1]), Math.min(SIZE, e[2]), Math.min(SIZE, e[3]))),
                    c -> c.clipOutRect(new Rect(e[0], e[1], e[2], e[3])), FILL);
        }
        clipped("all but everything", rect(0, 0, 0, 0), c -> same("result", false, c.clipOutRect(new Rect(-1, -1, 41, 41))), FILL);
        clipped("a cut in a line", both(outside(rect(12, 0, 25, 8)), inside(CARD)), c -> {
            c.clipOutRect(new Rect(12, 0, 25, 8));
            c.clipPath(CARD);
        }, c -> c.drawRect(4, 6, 36, 33, text()));
        part("bounds", () -> {
            final Canvas canvas = new Canvas(filled(0));
            canvas.clipPath(CARD);
            same("of a path", new Rect(4, 6, 36, 33), canvas.getClipBounds());
            canvas.clipOutRect(new Rect(0, 0, 40, 10));
            same("without the top", new Rect(4, 10, 36, 33), canvas.getClipBounds());
        });
    }

    /**
     * 1 for the pixels whose middle is in a rectangle of another space, and 0 for the rest: clipRect() has no smooth edges. NaN if the
     * middle is so near to an edge that both are right.
     */
    private static double[] middles(Matrix matrix, float l, float t, float r, float b) {
        final Matrix back = new Matrix();
        matrix.invert(back);
        final double[] out = new double[SIZE * SIZE];
        for (int i = 0; i < out.length; i++) {
            final float[] p = {i % SIZE + .5f, i / SIZE + .5f};
            back.mapPoints(p);
            final float in = Math.min(Math.min(p[0] - l, r - p[0]), Math.min(p[1] - t, b - p[1]));
            out[i] = Math.abs(in) < 0.07f ? Double.NaN : in > 0 ? 1 : 0;
        }
        return out;
    }

    private static Draw in(Matrix matrix, Draw draw) {
        return c -> {
            final Matrix before = c.getMatrix();
            c.concat(matrix);
            draw.on(c);
            c.setMatrix(before);
        };
    }

    /** clipRect() where it is no rectangle of pixels. */
    private void turned() {
        final Matrix turned = new Matrix(), skewed = new Matrix(), other = new Matrix(), diamond = new Matrix(), flat = new Matrix();
        turned.setRotate(20, 20.3f, 19.6f);
        skewed.setSkew(0.4f, 0, 0, 20);
        other.setRotate(-35, 22.1f, 21.2f);
        other.preScale(0.9f, 1.2f);
        diamond.setRotate(45, 20.2f, 20.1f);
        flat.setValues(new float[] {1, 0.5f, 0, 1, 0.5f, 0, 0, 0, 1});
        final double[] rect = middles(turned, 8, 10, 32, 30);
        clipped("turned rectangle", rect, in(turned, c -> same("result", true, c.clipRect(8, 10, 32, 30))), FILL);
        clipped("skewed", middles(skewed, 8, 10, 32, 30), in(skewed, c -> c.clipRect(new Rect(8, 10, 32, 30))), FILL);
        clipped("a diamond", middles(diamond, 6, 6, 34, 34), in(diamond, c -> c.clipRect(new RectF(6, 6, 34, 34), Region.Op.INTERSECT)), FILL);
        clipped("flat", rect(0, 0, 0, 0), in(flat, c -> c.clipRect(0, 0, 40, 40)), FILL);
        clipped("flat, for a shape", rect(0, 0, 0, 0), in(flat, c -> c.clipRect(0, 0, 40, 40)), c -> c.drawRect(5, 5, 35, 35, paint(0xffe0a020, null)));
        clipped("elsewhere", rect(0, 0, 0, 0), in(turned, c -> same("result", false, c.clipRect(100, 0, 120, 20))), FILL);
        clipped("two spaces", both(rect, middles(other, 3, 8, 30, 25)), c -> {
            in(turned, d -> d.clipRect(8, 10, 32, 30)).on(c);
            in(other, d -> d.clipRect(3, 8, 30, 25)).on(c);
        }, FILL);
        clipped("one across another", both(rect, middles(turned, 15, 0, 40, 20)), in(turned, c -> {
            c.clipRect(8, 10, 32, 30);
            c.clipRect(15, 0, 40, 20);
        }), FILL);
        clipped("a small one in a large one", rect, in(turned, c -> {
            c.clipRect(2, 3, 35, 36);
            c.clipRect(8, 10, 32, 30);
        }), FILL);
        clipped("a large one in a small one", rect, in(turned, c -> {
            c.clipRect(8, 10, 32, 30);
            c.clipRect(2, 3, 35, 36);
        }), FILL);
        clipped("with one that is not turned", both(rect, rect(0, 5, 22, 40)), c -> {
            c.clipRect(0, 5, 40, 40);
            in(turned, d -> d.clipRect(8, 10, 32, 30)).on(c);
            c.clipRect(0, 0, 22, 40);
        }, FILL);
        clipped("with a path around it", both(rect, inside(CIRCLE)), c -> {
            c.clipPath(CIRCLE);
            in(turned, d -> d.clipRect(8, 10, 32, 30)).on(c);
        }, FILL);
        clipped("with a path across it", both(rect, inside(CIRCLE)), c -> {
            in(turned, d -> d.clipRect(8, 10, 32, 30)).on(c);
            c.clipPath(CIRCLE);
        }, FILL);
        final Draw shape = in(turned, c -> c.drawRect(9, 11, 31, 29, paint(0xffe0a020, null)));
        clipped("with a path across it, for a shape", inside(CIRCLE), c -> {
            in(turned, d -> d.clipRect(8, 10, 32, 30)).on(c);
            c.clipPath(CIRCLE);
        }, shape);
        clipped("in a layer, for a shape", inside(CIRCLE), c -> {
            c.clipPath(CIRCLE);
            in(turned, d -> d.clipRect(8, 10, 32, 30)).on(c);
            c.saveLayer(null, null);
        }, shape);
        clipped("with a path in it", inside(CARD, turned), in(turned, c -> {
            c.clipRect(3, 5, 37, 34);
            c.clipPath(CARD);
        }), FILL);
        clipped("out of a path in it", both(middles(turned, 3, 5, 37, 34), outside(inside(CARD, turned))), in(turned, c -> {
            c.clipRect(3, 5, 37, 34);
            c.clipOutPath(CARD);
        }), FILL);
        clipped("around a layer in it", rect, in(turned, c -> c.clipRect(8, 10, 32, 30)), in(turned, c -> {
            c.saveLayer(10, 12, 20, 20, paint(0x90000000, null));  // as many pixels as these bounds need
            c.drawColor(0xffe0a020);
            c.restore();
        }));
        clipped("around a fading group", rect, in(turned, c -> c.clipRect(8, 10, 32, 30)), in(turned, c -> {
            c.saveLayerAlpha(8, 10, 32, 30, 128);
            c.drawColor(0xffe0a020);
            c.restore();
        }));
        part("a turned layer has whole pixels", () -> {
            if ("0".equals(System.getenv("AXRB_DIRECT_BLEND"))) return;  // no layers
            final Bitmap b = filled(BACK);
            final Canvas canvas = new Canvas(b);
            canvas.rotate(45, 20, 20);
            canvas.saveLayer(10, 10, 30, 30, null);
            canvas.drawColor(0xffe0a020);
            canvas.restore();
            compare(pixels(filled(BACK)), pixels(filled(0xffe0a020)), rect(5, 5, 35, 35), pixels(b));
            canvas.saveLayerAlpha(10, 10, 30, 30, 128);
            canvas.drawColor(0xff000000);
            canvas.restore();
            compare(pixels(filled(BACK)), pixels(filled(0xff705010)), rect(5, 5, 35, 35), pixels(b));
        });
        part("turned bounds", () -> {
            final Canvas canvas = new Canvas(filled(0));
            canvas.rotate(45, 20, 20);
            canvas.clipRect(10, 10, 30, 30);
            canvas.setMatrix(null);
            same("", new Rect(5, 5, 35, 35), canvas.getClipBounds());
        });
        part("after restore", () -> {
            final Bitmap b = filled(BACK);
            final Canvas canvas = new Canvas(b);
            canvas.concat(turned);
            canvas.save();
            canvas.clipRect(2, 3, 35, 36);
            canvas.save();
            canvas.clipRect(8, 10, 32, 30);
            canvas.drawColor(0xff20a040);
            canvas.restore();
            canvas.drawColor(0xffe0a020);
            compare(pixels(filled(BACK)), pixels(filled(0xffe0a020)), middles(turned, 2, 3, 35, 36), pixels(b));
            canvas.restore();
            canvas.drawColor(0xff20a040);
            compare(pixels(filled(BACK)), pixels(filled(0xff20a040)), ALL, pixels(b));
            canvas.clipRect(8, 10, 32, 30);
            canvas.setBitmap(b);
            canvas.drawColor(0xffe0a020);
            compare(pixels(filled(BACK)), pixels(filled(0xffe0a020)), ALL, pixels(b));
        });
        part("shapes one after another", () -> {
            final Paint colour = paint(0xffe0a020, null);
            final double[] first = middles(turned, 2, 3, 25, 36), both = both(first, middles(turned, 12, 5, 38, 30));
            for (int way = 0; way < 4; way++) {
                final Rect next = way == 0 ? new Rect(-40, -40, 80, 80) : way == 1 ? new Rect(3, 4, 24, 35) : new Rect(13, 6, 37, 29);
                final Bitmap b = filled(BACK), whole = filled(BACK);
                final Canvas canvas = new Canvas(b);
                canvas.concat(turned);
                canvas.save();
                canvas.clipRect(2, 3, 25, 36);
                canvas.clipRect(12, 5, 38, 30);
                canvas.drawRect(way == 1 ? 27 : 14, 8, way == 1 ? 36 : 20, 12, colour);  // in the second, or in both, and the next is not
                if (way == 2) canvas.restore();
                if (way == 3) canvas.setBitmap(b);
                canvas.setMatrix(turned);
                b.eraseColor(BACK);
                canvas.drawRect(next, colour);
                in(turned, c -> c.drawRect(next, colour)).on(new Canvas(whole));
                compare(pixels(filled(BACK)), pixels(whole), way < 2 ? both : ALL, pixels(b));
            }
        });
        inTurned(turned);
    }

    /** What lies in the turned rectangle keeps its smooth edges, and what does not is cut, whatever the call. */
    private void inTurned(Matrix turned) {
        final Bitmap picture = filled(0xffc04080);
        final Paint fill = paint(0xc0ffffff, null), line = paint(0xff10c0c0, null), small = text(), wide = text(), shaded = paint(0xff000000, null);
        line.setStyle(Paint.Style.STROKE);
        line.setStrokeWidth(4);
        small.setTextSize(12);
        wide.setTextSize(12);
        wide.setTextScaleX(2);
        shaded.setShader(new BitmapShader(picture, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP));
        // Each with a place where all of it is in 8, 10, 32, 30, and one where it is cut at each side.
        final Draw[] draws = {
            c -> c.drawRect(0, 0, 24, 20, fill), c -> c.drawRoundRect(2, 2, 22, 18, 5, 5, line), c -> c.drawOval(0, 0, 24, 20, fill), c -> c.drawOval(2, 2, 22, 18, line),
            c -> c.drawArc(3, 3, 21, 17, 10, 300, false, line), c -> c.drawLine(3, 10, 21, 10, line), c -> c.drawPath(new Path(at(CIRCLE, 12, 10)), shaded),
            c -> c.drawPath(at(CIRCLE, 12, 10), line), c -> c.drawBitmap(picture, null, new RectF(0, 0, 24, 20), null),
            c -> c.drawBitmap(picture, null, new RectF(0, 0, 24, 20), paint(0x80000000, null)), c -> c.drawText("WM", 0, 14, small), c -> c.drawText("i", 6, 14, wide),
            c -> c.drawRect(0, 0, 24, 20, paint(0xc0ffc040, PorterDuff.Mode.SRC)), c -> c.drawOval(0, 0, 24, 20, paint(0xff000000, PorterDuff.Mode.CLEAR)),
        };
        final double[] share = middles(turned, 8, 10, 32, 30);
        for (int i = 0; i < draws.length; i++) {
            final Draw draw = draws[i];
            final int call = i;
            part("call " + i + " in a turned rectangle", () -> {
                final Bitmap whole = filled(BACK), got = filled(BACK);
                in(turned, c -> { c.translate(8, 10); draw.on(c); }).on(new Canvas(whole));
                in(turned, c -> { c.clipRect(8, 10, 32, 30); c.translate(8, 10); draw.on(c); }).on(new Canvas(got));
                if (call != 6 && call != 7 && call != 11) same("as without", true, java.util.Arrays.equals(pixels(whole), pixels(got)));
                same("something", false, java.util.Arrays.equals(pixels(filled(BACK)), pixels(got)));
            });
            for (int[] d : new int[][] {{-4, 0}, {4, 0}, {0, -9}, {0, 9}}) {
                clipped("call " + i + " moved by " + d[0] + "," + d[1], share, in(turned, c -> c.clipRect(8, 10, 32, 30)),
                        in(turned, c -> { c.translate(8 + d[0], 10 + d[1]); draw.on(c); }));
            }
        }
        // Half of its width fits at each end. The corners of its square ends reach further, as it is slanted.
        final Paint slanted = paint(0xff10c0c0, null);
        slanted.setStrokeWidth(10);
        slanted.setStrokeCap(Paint.Cap.SQUARE);
        clipped("the corners of a slanted line", share, in(turned, c -> c.clipRect(8, 10, 32, 30)), in(turned, c -> c.drawLine(13.2f, 15.2f, 22.8f, 24.8f, slanted)));
    }

    private static Path at(Path path, float x, float y) {
        final Path moved = new Path();
        path.offset(x - 18.5f, y - 21, moved);  // the middle of CIRCLE
        return moved;
    }

    private void turnedViews(Context context) {
        part("turned views", () -> {
            final FrameLayout root = new FrameLayout(context), frame = new FrameLayout(context);
            final Plain large = new Plain(context);
            root.addView(frame);
            frame.addView(large);
            place(root, 0, 0, SIZE, SIZE);
            place(frame, 8, 10, 32, 30);
            place(large, -20, -20, 50, 50);
            frame.setRotation(20);
            frame.setClipToPadding(false);  // or it cuts them itself
            final Matrix matrix = new Matrix();
            matrix.setRotate(20, 20, 20);
            drawn("what sticks out", root, middles(matrix, 8, 10, 32, 30));
            root.setClipChildren(false);
            drawn("where children may stick out", root, middles(matrix, -12, -10, 58, 60));
            root.setClipChildren(true);
            frame.removeView(large);
            final Bitmap[] both = new Bitmap[2];
            frame.setBackgroundColor(0xffe0a020);
            for (int i = 0; i < 2; i++) {
                root.setClipChildren(i == 0);
                root.draw(new Canvas(both[i] = filled(BACK)));
            }
            same("the edges of a view", true, java.util.Arrays.equals(pixels(both[0]), pixels(both[1])));
        });
        part("a turned picture", () -> {
            final FrameLayout root = new FrameLayout(context);
            final ImageView view = new ImageView(context);
            view.setImageBitmap(filled(0xffe0a020));
            view.setScaleType(ImageView.ScaleType.CENTER);
            root.addView(view);
            place(root, 0, 0, SIZE, SIZE);
            place(view, 5, 14, 35, 26);
            view.setRotation(-35);
            final Matrix matrix = new Matrix();
            matrix.setRotate(-35, 20, 20);
            drawn("cut at its view", root, middles(matrix, 5, 14, 35, 26));
        });
    }

    /** One clip for many calls, which come and go in every order. */
    private void saves() {
        part("many calls", () -> {
            final Bitmap b = filled(BACK);
            final Canvas canvas = new Canvas(b), other = new Canvas(b);
            final double[] card = inside(CARD), circle = both(card, inside(CIRCLE));
            final int[] one = pixels(filled(0xffe0a020)), two = pixels(filled(0xff20a040)), back = pixels(filled(BACK));
            canvas.save();
            canvas.clipPath(CARD);
            for (int i = 0; i < 5; i++) canvas.drawRect(8 * i, 0, 8 * i + 8, 40, paint(0xffe0a020, null));
            compare(back, one, card, pixels(b));
            final int[] first = pixels(b);
            canvas.save();
            canvas.clipPath(CIRCLE);
            canvas.drawRect(0, 0, 40, 20, paint(0xff20a040, null));
            b.getPixel(3, 3);  // in between
            canvas.drawRect(0, 20, 40, 40, paint(0xff20a040, null));
            compare(first, two, circle, pixels(b));
            canvas.restore();
            b.eraseColor(BACK);
            canvas.drawRect(0, 0, 20, 40, paint(0xffe0a020, null));
            other.drawPoint(0, 0, text());
            canvas.drawRect(20, 0, 40, 40, paint(0xffe0a020, null));
            b.setPixel(1, 1, BACK);
            final int[] third = pixels(b);
            for (int y = 0; y < 5; y++) for (int x = 0; x < 5; x++) third[y * SIZE + x] = back[0];  // the point
            compare(back, one, card, third);
            canvas.restore();
            canvas.drawColor(0xff20a040);
            compare(back, two, ALL, pixels(b));
        });
        part("another bitmap", () -> {
            final Bitmap b = filled(BACK), next = filled(BACK);
            final Canvas canvas = new Canvas(b);
            canvas.save();
            canvas.clipPath(CARD);
            canvas.setBitmap(next);
            canvas.drawColor(0xffe0a020);
            compare(pixels(b), pixels(filled(0xffe0a020)), ALL, pixels(next));
        });
    }

    private void layers() {
        clipped("around a layer", inside(CARD), c -> c.clipPath(CARD), c -> {
            c.saveLayer(null, paint(0x90000000, null));
            c.drawColor(0xffe0a020);
            c.drawCircle(20, 20, 8, paint(0, PorterDuff.Mode.CLEAR));
            c.restore();
        });
        clipped("around a layer with a mode", inside(CARD), c -> c.clipPath(CARD), c -> {
            c.saveLayer(new RectF(7, 2, 39, 30), paint(0xff000000, PorterDuff.Mode.MULTIPLY));
            c.drawColor(0xffe0a0c0);
            c.restore();
        });
        clipped("in a layer", inside(CIRCLE), c -> {
            c.saveLayer(3, 5, 37, 39, null);
            c.clipPath(CIRCLE);
        }, FILL);
        clipped("in a layer elsewhere", inside(CIRCLE), c -> {
            c.saveLayer(2, 4, 36, 38, null);
            c.clipPath(CIRCLE);
        }, FILL);
        clipped("in a layer and around it", both(inside(CARD), inside(CIRCLE)), c -> {
            c.clipPath(CARD);
            c.saveLayer(null, null);
            c.clipPath(CIRCLE);
        }, FILL);
        part("the hole of a SurfaceView", () -> {
            final Bitmap b = filled(BACK);
            final Canvas canvas = new Canvas(b);
            canvas.clipPath(CARD);
            canvas.saveLayer(null, null);
            canvas.clipPath(CIRCLE);
            Canvas.class.getMethod("punchHole").invoke(canvas);
            canvas.restoreToCount(1);
            compare(pixels(filled(BACK)), pixels(filled(0)), both(inside(CARD), inside(CIRCLE)), pixels(b));
        });
    }

    // --- views ------------------------------------------------------------------------------

    private static final class Plain extends View {
        int asked, invalidated;

        Plain(Context context) {
            super(context);
        }

        @Override
        public void invalidate() {
            invalidated++;
            super.invalidate();
        }

        @Override
        protected void onDraw(Canvas canvas) {
            canvas.drawColor(0xffe0a020);
        }
    }

    private static Path round(int l, int t, int r, int b, float radius) {
        final Path path = new Path();
        path.addRoundRect(new RectF(l, t, r, b), radius, radius, Path.Direction.CW);
        return path;
    }

    private void drawn(String what, View root, double[] share) {
        final Bitmap b = filled(BACK);
        root.draw(new Canvas(b));
        final String part = what;
        part(part, () -> compare(pixels(filled(BACK)), pixels(filled(0xffe0a020)), share, pixels(b)));
    }

    private static void place(View v, int l, int t, int r, int b) {
        v.measure(View.MeasureSpec.makeMeasureSpec(r - l, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(b - t, View.MeasureSpec.EXACTLY));
        v.layout(l, t, r, b);
    }

    private void outlines(Context context) {
        part("outlines", () -> {
            final FrameLayout root = new FrameLayout(context);
            final Plain view = new Plain(context);
            root.addView(view);
            place(root, 0, 0, SIZE, SIZE);
            place(view, 4, 6, 36, 33);
            view.setOutlineProvider(new ViewOutlineProvider() {
                @Override
                public void getOutline(View v, Outline outline) {
                    view.asked++;
                    outline.setRoundRect(0, 0, v.getWidth(), v.getHeight(), 9);
                }
            });
            drawn("not clipped", root, rect(4, 6, 36, 33));
            view.setClipToOutline(true);
            drawn("clipped", root, inside(CARD));
            view.asked = 0;
            drawn("again", root, inside(CARD));
            same("asked again", 0, view.asked);
            view.invalidated = 0;
            view.invalidateOutline();
            same("drawn again", 1, view.invalidated);
            view.scrollTo(3, 5);
            drawn("scrolled", root, inside(CARD));
            view.scrollTo(0, 0);
            place(view, 4, 6, 30, 30);
            drawn("smaller", root, inside(round(4, 6, 30, 30, 9)));
            view.setOutlineProvider(ViewOutlineProvider.PADDED_BOUNDS);
            view.setPadding(2, 3, 4, 5);
            drawn("padded", root, rect(6, 9, 26, 25));
            view.setOutlineProvider(new ViewOutlineProvider() {
                @Override
                public void getOutline(View v, Outline outline) {
                    outline.setOval(0, 0, 26, 24);  // no circle: Android does not clip to these
                }
            });
            drawn("oval", root, rect(4, 6, 30, 30));
            view.setOutlineProvider(null);
            drawn("no provider", root, rect(4, 6, 30, 30));

            // A card: the picture in it has the round corners of its background.
            final FrameLayout card = new FrameLayout(context);
            final GradientDrawable shape = new GradientDrawable();
            shape.setColor(0xffe0a020);
            shape.setCornerRadius(9);
            card.setBackground(shape);
            root.removeAllViews();
            root.addView(card);
            card.addView(view);
            place(card, 4, 6, 36, 33);
            place(view, 0, 0, 32, 27);
            drawn("card without", root, rect(4, 6, 36, 33));
            card.setClipToOutline(true);
            drawn("card", root, inside(CARD));
            shape.setCornerRadius(4);
            drawn("card with other corners", root, inside(round(4, 6, 36, 33, 4)));
            card.setBackground(new ColorDrawable(0xffe0a020));
            drawn("card without corners", root, rect(4, 6, 36, 33));
        });
        // Theme.Material sets windowClipToOutline, and Theme does not: themes_material.xml and themes.xml in AOSP.
        for (boolean material : new boolean[] {true, false}) {
            part("a window", () -> {
                final Dialog dialog = new Dialog(context, material ? android.R.style.Theme_Material_Dialog_NoActionBar : android.R.style.Theme_Dialog);
                final GradientDrawable shape = new GradientDrawable();
                shape.setCornerRadius(9);
                dialog.getWindow().setBackgroundDrawable(shape);
                dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
                dialog.setContentView(new Plain(context));
                final View decor = dialog.getWindow().getDecorView();
                same("clips", material, decor.getClipToOutline());
                final FrameLayout root = new FrameLayout(context);
                root.addView(decor);
                place(root, 0, 0, SIZE, SIZE);
                place(decor, 4, 6, 36, 33);
                drawn(material ? "a window with round corners" : "a window that does not clip", root, material ? inside(CARD) : rect(4, 6, 36, 33));
            });
        }
    }

    private void outline(String what, Drawable d, Rect rect, float radius, boolean path) {
        d.setBounds(2, 3, 22, 33);
        final Outline outline = new Outline();
        d.getOutline(outline);
        final Rect got = new Rect();
        same(what, rect != null, outline.getRect(got));
        if (rect != null) same(what, rect, got);
        if (rect != null) same(what + "'s radius", radius, outline.getRadius());
        same(what + " can clip", !path, outline.canClip());
    }

    private void drawables() {
        part("drawables", () -> {
            final Rect all = new Rect(2, 3, 22, 33);
            final GradientDrawable round = new GradientDrawable(), oval = new GradientDrawable(), corners = new GradientDrawable();
            round.setCornerRadius(50);
            oval.setShape(GradientDrawable.OVAL);
            corners.setCornerRadii(new float[] {8, 8, 8, 8, 0, 0, 0, 0});
            outline("colour", new ColorDrawable(-1), all, 0, false);
            outline("shape", round, all, 10, false);
            outline("oval", oval, null, 0, true);
            outline("corners", corners, null, 0, true);
            outline("inset", new InsetDrawable(round, 1, 2, 3, 4), new Rect(3, 5, 19, 29), 8, false);
            outline("layers", new LayerDrawable(new Drawable[] {round, new ColorDrawable(-1)}), all, 10, false);
            final StateListDrawable states = new StateListDrawable();
            states.addState(new int[0], round);
            states.setState(new int[0]);
            outline("states", states, all, 10, false);
            outline("ripple", new RippleDrawable(ColorStateList.valueOf(-1), round, new ColorDrawable(-1)), all, 10, false);
            outline("the mask of a ripple", new RippleDrawable(ColorStateList.valueOf(-1), null, round), null, 0, false);
        });
    }

    // --- AXRB_DIRECT_CLIP_PATHS=0 --------------------------------------------------------------

    private void off(Context context) {
        clipped("bounds", rect(4, 7, 33, 35), c -> c.clipPath(CIRCLE), FILL);
        clipped("nothing out", ALL, c -> {
            c.clipOutPath(CIRCLE);
            c.clipOutRect(new Rect(3, 3, 9, 9));
        }, FILL);
        clipped("the bounds of a turned rectangle", rect(5, 5, 35, 35), c -> {
            c.rotate(45, 20, 20);
            c.clipRect(10, 10, 30, 30);
            c.setMatrix(null);
        }, FILL);
        final FrameLayout root = new FrameLayout(context);
        final Plain view = new Plain(context);
        root.addView(view);
        place(root, 0, 0, SIZE, SIZE);
        place(view, 4, 6, 36, 33);
        view.setClipToOutline(true);
        view.setOutlineProvider(new ViewOutlineProvider() {
            @Override
            public void getOutline(View v, Outline outline) {
                outline.setRoundRect(0, 0, v.getWidth(), v.getHeight(), 9);
            }
        });
        drawn("outline", root, rect(4, 6, 36, 33));
    }
}
