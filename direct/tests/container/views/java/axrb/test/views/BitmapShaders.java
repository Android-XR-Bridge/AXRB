package axrb.test.views;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.Shader;
import android.graphics.drawable.BitmapDrawable;

/** Shapes painted with a bitmap: which pixel of it is where follows the documentation of BitmapShader and Shader.TileMode. */
final class BitmapShaders extends Checks {
    private static final int WIDTH = 4, HEIGHT = 3, SIZE = 15;

    static void report(Context context) {
        final BitmapShaders c = new BitmapShaders();
        c.tiles();
        c.shapes();
        c.paints();
        c.drawables(context);
        c.report("bitmap_shaders");
    }

    private static int colour(int x, int y) {
        return 0xff000000 | (x * 60 + 40) << 16 | (y * 90 + 20) << 8 | (x + y) * 30;
    }

    private static Bitmap image() {
        final Bitmap b = Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++) b.setPixel(x, y, colour(x, y));
        }
        return b;
    }

    private static int tiled(Shader.TileMode mode, int at, int size) {
        if (mode == Shader.TileMode.CLAMP) return Math.max(0, Math.min(size - 1, at));
        if (mode == Shader.TileMode.REPEAT) return Math.floorMod(at, size);
        final int twice = Math.floorMod(at, 2 * size);
        return twice < size ? twice : 2 * size - 1 - twice;
    }

    private static Bitmap canvas() {
        return Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
    }

    private static Paint paint(Bitmap b, Shader.TileMode x, Shader.TileMode y, Matrix matrix) {
        final BitmapShader shader = new BitmapShader(b, x, y);
        shader.setLocalMatrix(matrix);
        final Paint paint = new Paint();
        paint.setShader(shader);
        return paint;
    }

    private void tiles() {
        for (Shader.TileMode x : new Shader.TileMode[] {Shader.TileMode.CLAMP, Shader.TileMode.REPEAT, Shader.TileMode.MIRROR}) {
            for (Shader.TileMode y : new Shader.TileMode[] {Shader.TileMode.CLAMP, Shader.TileMode.REPEAT, Shader.TileMode.MIRROR}) {
                part(x + " " + y, () -> {
                    final Bitmap to = canvas();
                    final Matrix matrix = new Matrix();
                    matrix.setTranslate(6, 4);
                    new Canvas(to).drawRect(0, 0, SIZE, SIZE, paint(image(), x, y, matrix));
                    for (int j = 0; j < SIZE; j++) {
                        for (int i = 0; i < SIZE; i++) near(i + "," + j, colour(tiled(x, i - 6, WIDTH), tiled(y, j - 4, HEIGHT)), to.getPixel(i, j));
                    }
                });
            }
        }
        part("matrices", () -> {
            final Matrix matrix = new Matrix();
            matrix.setScale(2, 3);
            final Paint paint = paint(image(), Shader.TileMode.REPEAT, Shader.TileMode.REPEAT, matrix);
            ((BitmapShader) paint.getShader()).setFilterMode(BitmapShader.FILTER_MODE_NEAREST);
            final Bitmap to = canvas();
            final Canvas canvas = new Canvas(to);
            canvas.translate(1, 0);
            canvas.drawRect(0, 0, SIZE, SIZE, paint);
            same("outside", 0, to.getPixel(0, 5));
            for (int i = 1; i < SIZE; i++) near("scaled " + i, colour((i - 1) / 2 % WIDTH, i / 3 % HEIGHT), to.getPixel(i, i));
        });
        part("mixed", () -> {
            final Bitmap two = Bitmap.createBitmap(2, 1, Bitmap.Config.ARGB_8888);
            two.setPixel(0, 0, 0xff000000);
            two.setPixel(1, 0, 0xffffffff);
            final Matrix matrix = new Matrix();
            matrix.setScale(4, 4);
            final Bitmap to = canvas();
            new Canvas(to).drawRect(0, 0, 8, 1, paint(two, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP, matrix));
            near("the edge", 0xff000000, to.getPixel(0, 0));
            near("between", 0xff9f9f9f, to.getPixel(4, 0));
        });
    }

    private void shapes() {
        part("a round picture", () -> {
            final Bitmap picture = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
            for (int y = 0; y < SIZE; y++) {
                for (int x = 0; x < SIZE; x++) picture.setPixel(x, y, 0xff000000 | x * 16 << 16 | y * 16 << 8);
            }
            final Paint paint = paint(picture, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP, null);
            paint.setAntiAlias(true);
            for (int shape = 0; shape < 3; shape++) {
                final Bitmap to = canvas();
                final Canvas canvas = new Canvas(to);
                if (shape == 0) canvas.drawCircle(7.5f, 7.5f, 7.5f, paint);
                else if (shape == 1) canvas.drawRoundRect(0, 0, SIZE, SIZE, 5, 5, paint);
                else canvas.drawOval(0, 0, SIZE, SIZE, paint);
                same("corner", 0, to.getPixel(0, 0));
                same("other corner", 0, to.getPixel(SIZE - 1, SIZE - 1));
                for (int[] at : new int[][] {{7, 7}, {7, 1}, {1, 7}, {13, 7}, {4, 10}}) {
                    near("shape " + shape + " at " + at[0] + "," + at[1], picture.getPixel(at[0], at[1]), to.getPixel(at[0], at[1]));
                }
            }
        });
        part("a stroke", () -> {
            final Paint paint = paint(image(), Shader.TileMode.REPEAT, Shader.TileMode.REPEAT, null);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(2);
            final Bitmap to = canvas();
            new Canvas(to).drawRect(2, 2, 12, 12, paint);
            near("on it", colour(5 % WIDTH, 2), to.getPixel(5, 2));
            same("within", 0, to.getPixel(7, 7));
        });
    }

    private static int first(Paint paint) {
        final Bitmap to = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
        new Canvas(to).drawRect(0, 0, 1, 1, paint);
        return to.getPixel(0, 0);
    }

    private void paints() {
        final Shader.TileMode clamp = Shader.TileMode.CLAMP;
        part("the paint", () -> {
            final Bitmap b = image();
            final Paint paint = paint(b, clamp, clamp, null);
            paint.setColor(0x80123456);
            near("only its alpha counts", 0x80000000 | colour(0, 0) & 0xffffff, first(paint));
            paint.setAlpha(255);
            b.setPixel(0, 0, 0xff0a0b0c);
            near("a changed bitmap", 0xff0a0b0c, first(paint));
            paint.setColorFilter(new PorterDuffColorFilter(0xff00ff00, PorterDuff.Mode.SRC_IN));
            near("a filter", 0xff00ff00, first(paint));
            paint.setColorFilter(new PorterDuffColorFilter(0x8000ff00, PorterDuff.Mode.SRC_IN));
            near("a filter with an alpha", 0x8000ff00, first(paint));
            paint.setColorFilter(null);
            near("no filter", 0xff0a0b0c, first(paint));
            near("a copy of the paint", 0xff0a0b0c, first(new Paint(paint)));
            paint.setShader(null);
            paint.setColor(0xff654321);
            near("no shader", 0xff654321, first(paint));
        });
        part("ALPHA_8", () -> {
            final Bitmap mask = Bitmap.createBitmap(1, 1, Bitmap.Config.ALPHA_8);
            mask.eraseColor(0x80000000);
            final Paint paint = paint(mask, clamp, clamp, null);
            paint.setColor(0xffff0000);
            near("has the paint's colour", 0x80ff0000, first(paint));
        });
        part("a recycled bitmap", () -> {
            final Bitmap b = image();
            final Paint paint = paint(b, clamp, clamp, null);
            b.recycle();
            first(paint);  // anything but a crash
        });
        part("its own bitmap", () -> {
            final Bitmap b = image();
            new Canvas(b).drawRect(0, 0, 1, 1, paint(b, clamp, clamp, null));
        });
    }

    private void drawables(Context context) {
        part("BitmapDrawable", () -> {
            final Bitmap b = image();
            final BitmapDrawable d = new BitmapDrawable(context.getResources(), b);
            d.setTileModeXY(Shader.TileMode.REPEAT, Shader.TileMode.MIRROR);
            d.setBounds(0, 0, SIZE, SIZE);
            for (BitmapDrawable which : new BitmapDrawable[] {d, (BitmapDrawable) d.getConstantState().newDrawable(context.getResources())}) {
                which.setBounds(0, 0, SIZE, SIZE);
                final Bitmap to = canvas();
                which.draw(new Canvas(to));
                near("repeated", colour(5 % WIDTH, 1), to.getPixel(5, 1));
                near("mirrored", colour(1, 1), to.getPixel(1, 4));
            }
            b.setDensity(50);
            d.setTargetDensity(150);
            final Bitmap to = canvas();
            d.draw(new Canvas(to));
            near("scaled", colour(3, 2), to.getPixel(10, 7));
            d.setTileModeXY(null, null);
            d.setBounds(0, 0, WIDTH, HEIGHT);
            d.setTargetDensity(b.getDensity());
            final Bitmap plain = canvas();
            d.draw(new Canvas(plain));
            near("not tiled any more", colour(2, 1), plain.getPixel(2, 1));
            same("nor outside", 0, plain.getPixel(6, 1));
        });
    }
}
