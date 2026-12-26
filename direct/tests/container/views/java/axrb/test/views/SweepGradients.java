package axrb.test.views;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.ComposeShader;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.PorterDuffXfermode;
import android.graphics.Shader;
import android.graphics.SweepGradient;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;

/** SweepGradient: the colour of every pixel is worked out from its angle at the centre. */
final class SweepGradients extends Checks {
    private static final int RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff, BACK = 0xff2060c0, SIZE = 40;

    static void report(Context context) {
        final SweepGradients s = new SweepGradients();
        if ("0".equals(System.getenv("AXRB_DIRECT_BLEND"))) {
            s.part("without modes", () -> s.colour("the colour of the paint", 0xff123456, s.drawn((c, p) -> {
                p.setColor(0xff123456);
                p.setShader(new SweepGradient(5, 5, RED, GREEN));
                c.drawRect(0, 0, SIZE, SIZE, p);
            }).getPixel(9, 5)));
            s.part("a drawable without modes", () -> {
                final GradientDrawable d = new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[] {RED, BLUE});
                d.setGradientType(GradientDrawable.SWEEP_GRADIENT);
                s.near("is a line, at its middle", 0xff7d0082, s.drawn(d).getPixel(3, 20));
            });
        } else {
            s.stops();
            s.places();
            s.paints();
            s.again();
            s.drawables(context);
        }
        s.part("arguments", () -> {
            s.refused("one colour", IllegalArgumentException.class, null, () -> new SweepGradient(0, 0, new int[] {RED}, null));
            s.refused("two positions for three colours", IllegalArgumentException.class, "color and position arrays must be of equal length",
                    () -> new SweepGradient(0, 0, new int[] {RED, GREEN, BLUE}, new float[] {0, 1}));
        });
        s.report("sweep_gradients");
    }

    private interface Draw {
        void on(Canvas canvas, Paint paint);
    }

    private Bitmap drawn(Draw draw) {
        final Bitmap to = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
        to.eraseColor(BACK);
        draw.on(new Canvas(to), new Paint());
        return to;
    }

    /** The colour at a part of the way round, on BACK, or 0 too near to a hard edge to tell. */
    private static int at(double turn, int[] colors, float[] positions) {
        final int n = colors.length;
        final double[] p = new double[n];
        for (int i = 0; i < n; i++) p[i] = Math.max(i > 0 ? p[i - 1] : 0, positions != null ? Math.min(positions[i], 1) : i / (n - 1.0));
        if (turn < .004 || turn > .996) return 0;
        for (int i = 1; i < n; i++) {
            if (p[i] == p[i - 1] && Math.abs(turn - p[i]) < .004) return 0;
        }
        int next = 0;
        while (next < n && p[next] <= turn) next++;
        final double[] a = ColorFilters.premultiplied(colors[Math.max(next - 1, 0)]), b = ColorFilters.premultiplied(colors[Math.min(next, n - 1)]);
        final double part = next == 0 || next == n ? 0 : (turn - p[next - 1]) / (p[next] - p[next - 1]);
        final double[] back = ColorFilters.premultiplied(BACK);
        final double alpha = a[3] + (b[3] - a[3]) * part;
        int out = 0xff;
        for (int k = 0; k < 3; k++) out = out << 8 | (int) Math.round((a[k] + (b[k] - a[k]) * part + back[k] * (1 - alpha)) * 255);
        return out;
    }

    /** The pixels in [from, to), or as many as there are: `toGradient` leads from the bitmap to the gradient's own place, with its centre at (cx, cy). */
    private void sweep(String what, Bitmap got, int from, int to, Matrix toGradient, float cx, float cy, int[] colors, float[] positions) {
        for (int y = from; y < Math.min(to, got.getHeight()); y++) {
            for (int x = from; x < to; x++) {
                final float[] point = {x + .5f, y + .5f};
                toGradient.mapPoints(point);
                final double turn = Math.atan2(point[1] - cy, point[0] - cx) / (2 * Math.PI);
                final int expected = at(turn < 0 ? turn + 1 : turn, colors, positions);
                if (expected != 0 && !near(what + " at " + x + "," + y, expected, got.getPixel(x, y))) return;  // one is enough
            }
        }
    }

    private void stops() {
        final int[][] colors = {{RED, BLUE}, {RED, 0xff00ff00, 0x800000ff, 0}, {RED, GREEN, BLUE}, {GREEN, RED, RED, BLUE}, {RED, GREEN, BLUE, RED}, {RED, BLUE}, {RED, GREEN}};
        final float[][] positions = {null, null, {.2f, .5f, .7f}, {0, .3f, .3f, 1}, {0, .6f, .3f, 1}, {.4f, .4f}, {-.5f, 2}};
        for (int i = 0; i < colors.length; i++) {
            final int[] c = colors[i];
            final float[] p = positions[i];
            part("stops " + i, () -> sweep("", drawn((canvas, paint) -> {
                paint.setShader(new SweepGradient(17, 21, c, p));
                canvas.drawRect(0, 0, SIZE, SIZE, paint);
            }), 0, SIZE, new Matrix(), 17, 21, c, p));
        }
        part("the ends meet at 0", () -> {
            final Bitmap to = drawn((c, p) -> {
                p.setShader(new SweepGradient(20, 20, RED, BLUE));
                c.drawRect(0, 0, SIZE, SIZE, p);
            });
            near("the first colour is below", RED, to.getPixel(39, 20));
            near("the last is above", BLUE, to.getPixel(39, 19));
            near("the middle is on the other side", 0xff800080, to.getPixel(0, 20));
        });
        part("what the arrays hold later", () -> {
            final int[] c = {RED, RED};
            final float[] p = {0, 1};
            final Shader shader = new SweepGradient(5, 5, c, p);
            c[0] = c[1] = GREEN;
            near("", RED, drawn((canvas, paint) -> {
                paint.setShader(shader);
                canvas.drawPaint(paint);
            }).getPixel(30, 30));
        });
    }

    private void places() {
        final int[] colors = {RED, GREEN, 0x800000ff, 0xffffffff};
        final Matrix turned = new Matrix();
        turned.setRotate(-90, 20, 20);
        turned.postScale(1.5f, .75f);
        for (int way = 0; way < 4; way++) {
            final int how = way;
            part("place " + way, () -> {
                final Matrix all = new Matrix();
                final Bitmap to = drawn((c, p) -> {
                    final Shader shader = new SweepGradient(18, 14, colors, null);
                    if (how != 0) shader.setLocalMatrix(turned);
                    if (how >= 2) {
                        c.translate(6, -2);
                        c.rotate(30);
                        c.scale(1.2f, .9f);
                    }
                    all.set(c.getMatrix());
                    if (how != 0) all.preConcat(turned);
                    p.setShader(how != 3 ? shader : new ComposeShader(new LinearGradient(0, 0, 1, 0, GREEN, GREEN, Shader.TileMode.CLAMP), shader, PorterDuff.Mode.SRC));
                    c.drawRect(-100, -100, 100, 100, p);
                });
                final Matrix back = new Matrix();
                same("a way back", true, all.invert(back));
                sweep("", to, 0, SIZE, back, 18, 14, colors, null);
            });
        }
        part("a wide one", () -> {
            final Bitmap to = Bitmap.createBitmap(700, 6, Bitmap.Config.ARGB_8888);
            to.eraseColor(BACK);
            final Paint p = new Paint();
            p.setShader(new SweepGradient(300, 3, colors, null));
            new Canvas(to).drawPaint(p);
            sweep("", to, 0, 700, new Matrix(), 300, 3, colors, null);
        });
        part("a matrix without a way back", () -> {
            final Matrix flat = new Matrix();
            flat.setScale(1, 0);
            colour("nothing", BACK, drawn((c, p) -> {
                final Shader shader = new SweepGradient(18, 14, colors, null);
                shader.setLocalMatrix(flat);
                p.setShader(shader);
                c.drawPaint(p);
            }).getPixel(20, 20));
        });
        part("a part of the canvas", () -> {
            final Bitmap to = drawn((c, p) -> {
                p.setShader(new SweepGradient(18, 14, colors, null));
                c.clipRect(10, 12, 30, 30);
                c.drawRect(0, 5, 25, SIZE, p);
            });
            sweep("", to, 12, 25, new Matrix(), 18, 14, colors, null);
            for (int[] point : new int[][] {{9, 15}, {25, 15}, {15, 11}, {15, 30}}) colour("beside it", BACK, to.getPixel(point[0], point[1]));
        });
    }

    private void paints() {
        final int[] colors = {RED, RED};
        final Draw[] calls = {(c, p) -> c.drawPaint(p), (c, p) -> c.drawRoundRect(2, 2, 38, 38, 5, 5, p), (c, p) -> c.drawOval(2, 2, 38, 38, p), (c, p) -> {
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(8);
            c.drawArc(6, 6, 34, 34, 0, 90, false, p);
        }, (c, p) -> {
            p.setStrokeWidth(10);
            c.drawLine(2, 30, 38, 30, p);
        }, (c, p) -> {
            final Path path = new Path();
            path.addCircle(20, 20, 18, Path.Direction.CW);
            c.drawPath(path, p);
        }, (c, p) -> {
            p.setTextSize(80);
            c.drawText("\u2588", -4, 48, p);
        }};
        for (int i = 0; i < calls.length; i++) {
            final int call = i;
            part("call " + call, () -> near("", RED, drawn((c, p) -> {
                p.setColor(0xff123456);  // only its alpha counts
                p.setShader(new SweepGradient(20, 20, colors, null));
                calls[call].on(c, p);
            }).getPixel(29, 29)));
        }
        part("the paint", () -> {
            final Shader red = new SweepGradient(20, 20, colors, null);
            near("its alpha", 0xff903060, drawn((c, p) -> {
                p.setShader(red);
                p.setAlpha(128);
                c.drawRect(0, 0, SIZE, SIZE, p);
            }).getPixel(5, 5));
            near("its filter", 0xffffff00, drawn((c, p) -> {
                p.setShader(red);
                p.setColorFilter(new PorterDuffColorFilter(GREEN, PorterDuff.Mode.ADD));
                c.drawRect(0, 0, SIZE, SIZE, p);
            }).getPixel(5, 5));
            near("its mode", 0xffff60c0, drawn((c, p) -> {
                p.setShader(red);
                p.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.ADD));
                c.drawRect(0, 0, SIZE, SIZE, p);
            }).getPixel(5, 5));
        });
    }

    /** Its picture may be kept for the next time, which must not show. */
    private void again() {
        final int[] colors = {RED, GREEN, BLUE};
        part("again", () -> {
            final Shader shader = new SweepGradient(15, 18, colors, null);
            final Matrix moved = new Matrix(), back = new Matrix();
            for (int time = 0; time < 12; time++) {
                if (time == 4) moved.setTranslate(7, 3);
                if (time == 8) moved.setRotate(45, 10, 10);
                shader.setLocalMatrix(moved);
                same("a way back", true, moved.invert(back));
                final int size = time == 8 || time == 9 ? 30 : SIZE, alpha = time == 6 ? 128 : 255;
                final Bitmap to = drawn((c, p) -> {
                    p.setShader(shader);
                    p.setAlpha(alpha);
                    c.drawRect(0, 0, size, size, p);
                });
                if (alpha == 255) sweep("time " + time, to, 0, size, back, 15, 18, colors, null);
                if (size < SIZE) colour("beside it", BACK, to.getPixel(35, 35));
            }
        });
        part("two at once", () -> {
            final Shader shader = new SweepGradient(15, 18, colors, null);
            final Bitmap[] last = new Bitmap[4];
            final Thread[] threads = new Thread[last.length];
            for (int i = 0; i < threads.length; i++) {
                final int which = i;
                threads[i] = new Thread(() -> {
                    for (int time = 0; time < 60; time++) {
                        last[which] = drawn((c, p) -> {
                            p.setShader(shader);
                            c.translate(which / 2 * 5, 0);
                            c.drawRect(0, 0, SIZE, SIZE, p);
                        });
                    }
                });
                threads[i].start();
            }
            for (Thread thread : threads) thread.join();
            for (int i = 0; i < last.length; i++) {
                final Matrix back = new Matrix();
                back.setTranslate(-(i / 2 * 5), 0);
                sweep("thread " + i, last[i], 6, SIZE, back, 15, 18, colors, null);
            }
        });
    }

    private Bitmap drawn(Drawable d) {
        return drawn((c, p) -> {
            d.setBounds(0, 0, SIZE, SIZE);
            d.draw(c);
        });
    }

    private void drawables(Context context) {
        final int[] colors = {RED, GREEN, BLUE};
        part("GradientDrawable", () -> {
            final GradientDrawable d = new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, colors);
            d.setGradientType(GradientDrawable.SWEEP_GRADIENT);
            sweep("", drawn(d), 0, SIZE, new Matrix(), 20, 20, colors, null);
            d.setUseLevel(true);
            d.setLevel(5000);
            sweep("half", drawn(d), 0, SIZE, new Matrix(), 20, 20, new int[] {RED, GREEN, BLUE, BLUE}, new float[] {0, .25f, .5f, 1});
            d.setUseLevel(false);
            d.setAlpha(0);
            colour("without alpha", BACK, drawn(d).getPixel(8, 8));
            sweep("of a resource", drawn(context.getDrawable(R.drawable.sweep_shape)), 0, SIZE, new Matrix(), 10, 20, colors, null);
        });
        part("VectorDrawable", () -> sweep("", drawn(context.getDrawable(R.drawable.sweep_vector)), 1, SIZE - 1, new Matrix(), 20, 20, new int[] {RED, BLUE}, null));
    }
}
