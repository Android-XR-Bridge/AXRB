package axrb.test.views;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Rect;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ShortBuffer;
import java.util.Arrays;

/**
 * Every Bitmap.Config has the sizes, the bytes and the colours that Android gives it. The expected values follow the
 * documentation of Bitmap.Config and AOSP's libs/hwui/jni/Bitmap.cpp, not this runtime.
 */
final class BitmapConfigs {
    private final StringBuilder mWrong = new StringBuilder();
    private String mPart = "";

    /** Width, height, stride, format and flags of AndroidBitmap_getInfo. */
    static native int[] info(Bitmap bitmap);

    /** Locks the pixels, returns a copy of all their bytes and puts `replacement` there unless it is null. */
    static native byte[] exchange(Bitmap bitmap, byte[] replacement);

    private interface Part {
        void run() throws Exception;
    }

    private void part(String name, Part part) {
        mPart = name;
        try {
            part.run();
        } catch (Throwable e) {
            mWrong.append(name).append(" threw ").append(e).append("; ");
        }
    }

    private void same(String what, Object expected, Object actual) {
        if (!expected.equals(actual)) {
            mWrong.append(mPart).append(' ').append(what).append(": ").append(actual).append(" instead of ").append(expected).append("; ");
        }
    }

    private void colour(String what, int expected, int actual) {
        same(what, Integer.toHexString(expected), Integer.toHexString(actual));
    }

    /** A drawn colour, which may be off by two in each channel. */
    private void near(String what, int expected, int actual) {
        for (int shift = 0; shift < 32; shift += 8) {
            if (Math.abs((expected >> shift & 255) - (actual >> shift & 255)) > 2) {
                colour(what, expected, actual);
                return;
            }
        }
    }

    private static Bitmap filled(int width, int height, Bitmap.Config config, int colour) {
        final Bitmap b = Bitmap.createBitmap(width, height, config);
        b.eraseColor(colour);
        return b;
    }

    private static short[] shorts(Bitmap bitmap) {
        final ShortBuffer to = ShortBuffer.allocate(bitmap.getByteCount() / 2);
        bitmap.copyPixelsToBuffer(to);
        return to.array();
    }

    private static String hex(short... values) {
        final StringBuilder text = new StringBuilder();
        for (short v : values) text.append(Integer.toHexString(v & 0xffff)).append(' ');
        return text.toString();
    }

    private void sizes() {
        final Bitmap.Config[] configs = {Bitmap.Config.ALPHA_8, Bitmap.Config.RGB_565, Bitmap.Config.ARGB_4444,
                Bitmap.Config.ARGB_8888, Bitmap.Config.RGBA_F16};
        final int[] bytes = {1, 2, 4, 4, 8}, formats = {8, 4, 1, 1, 9};  // ANDROID_BITMAP_FORMAT_...
        for (int i = 0; i < configs.length; i++) {
            final int size = bytes[i], format = formats[i];
            final Bitmap.Config config = configs[i];
            part(config + " sizes", () -> {
                final Bitmap b = Bitmap.createBitmap(5, 3, config);
                same("getConfig", config == Bitmap.Config.ARGB_4444 ? Bitmap.Config.ARGB_8888 : config, b.getConfig());
                same("getRowBytes", 5 * size, b.getRowBytes());
                same("getByteCount", 15 * size, b.getByteCount());
                same("getAllocationByteCount", 15 * size, b.getAllocationByteCount());
                same("info", Arrays.toString(new int[] {5, 3, 5 * size, format, config == Bitmap.Config.RGB_565 ? 1 : 0}),
                        Arrays.toString(info(b)));
                same("locked bytes", 15 * size, exchange(b, null).length);
                for (boolean direct : new boolean[] {false, true}) {
                    final ByteBuffer exact = direct ? ByteBuffer.allocateDirect(15 * size) : ByteBuffer.allocate(15 * size);
                    b.copyPixelsToBuffer(exact);
                    same("position after copyPixelsToBuffer", 15 * size, exact.position());
                    exact.rewind();
                    b.copyPixelsFromBuffer(exact);
                    same("position after copyPixelsFromBuffer", 15 * size, exact.position());
                }
                try {
                    b.copyPixelsToBuffer(ByteBuffer.allocate(15 * size - 1));
                    same("a buffer that is too small", "exception", "none");
                } catch (RuntimeException e) {
                    same("exception", "Buffer not large enough for pixels", e.getMessage());
                }
            });
        }
    }

    /** What launchers do to find the visible part of an icon, and masks that are drawn in the colour of a paint. */
    private void alpha() {
        final int width = 7, height = 5;
        final Paint red = new Paint(), blue = new Paint();
        red.setColor(0x80ff0000);
        blue.setColor(0xff336699);
        part("ALPHA_8 drawn into", () -> {
            final Bitmap b = Bitmap.createBitmap(width, height, Bitmap.Config.ALPHA_8);
            new Canvas(b).drawRect(2, 1, 5, 3, red);
            final byte[] pixels = new byte[width * height], expected = new byte[width * height];
            for (int y = 1; y < 3; y++) Arrays.fill(expected, y * width + 2, y * width + 5, (byte) 0x80);
            b.copyPixelsToBuffer(ByteBuffer.wrap(pixels));
            same("bytes", Arrays.toString(expected), Arrays.toString(pixels));
            same("bytes for native code", Arrays.toString(expected), Arrays.toString(exchange(b, null)));
            colour("getPixel", 0x80000000, b.getPixel(3, 2));
            final int[] row = new int[width + 2];
            b.getPixels(row, 1, width + 2, 0, 1, width, 1);
            same("getPixels", Arrays.toString(new int[] {0, 0, 0, 1 << 31, 1 << 31, 1 << 31, 0, 0, 0}), Arrays.toString(row));
            final Bitmap copy = b.copy(Bitmap.Config.ARGB_8888, true);
            same("bytes of a copy", width * height * 4, copy.getByteCount());
            colour("a copy as ARGB_8888", 0x80000000, copy.getPixel(3, 2));
            same("compress", false, b.compress(Bitmap.CompressFormat.PNG, 100, new ByteArrayOutputStream()));
            b.eraseColor(0x55ffffff);
            colour("erased", 0x55000000, b.getPixel(0, 0));
        });
        part("ALPHA_8 from memory", () -> {
            final byte[] values = new byte[width * height], other = new byte[width * height];
            for (int i = 0; i < values.length; i++) {
                values[i] = (byte) (i * 7 + 17);
                other[i] = (byte) (255 - i);
            }
            values[0] = -1;
            values[1] = 0;
            final Bitmap b = Bitmap.createBitmap(width, height, Bitmap.Config.ALPHA_8);
            b.copyPixelsFromBuffer(ByteBuffer.wrap(values));
            colour("getPixel", (values[9] & 255) << 24, b.getPixel(2, 1));
            // The paint gives the colour and the bitmap the shape.
            final Bitmap to = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
            final Canvas canvas = new Canvas(to);
            canvas.drawBitmap(b, 0, 0, blue);
            colour("drawn in blue", 0xff336699, to.getPixel(0, 0));
            colour("drawn where it is transparent", 0, to.getPixel(1, 0));
            canvas.drawColor(0xffffffff);
            canvas.drawBitmap(b, 0, 0, blue);
            final int a = values[9] & 255;
            near("drawn in blue on white", 0xff000000 | (255 * 255 - a * (255 - 0x33)) / 255 << 16
                    | (255 * 255 - a * (255 - 0x66)) / 255 << 8 | (255 * 255 - a * (255 - 0x99)) / 255, to.getPixel(2, 1));
            canvas.drawColor(0xffffffff);
            blue.setAlpha(0x80);
            canvas.drawBitmap(b, 0, 0, blue);
            near("drawn in translucent blue on white", 0xff99b2cc, to.getPixel(0, 0));
            canvas.drawColor(0xffffffff);
            canvas.drawBitmap(b, 0, 0, null);
            colour("drawn without a paint", 0xff000000, to.getPixel(0, 0));
            same("bytes for native code", Arrays.toString(values), Arrays.toString(exchange(b, other)));
            colour("written by native code", (other[9] & 255) << 24, b.getPixel(2, 1));
            canvas.drawColor(0xffffffff);
            blue.setColor(0xff00ff00);
            canvas.drawBitmap(b, 0, 0, blue);
            colour("drawn after a change", 0xff00ff00, to.getPixel(0, 0));
        });
        part("parts of ALPHA_8", () -> {
            // Letters from an atlas, each in its colour, and none is looked at before all are drawn.
            final Bitmap atlas = Bitmap.createBitmap(64, 16, Bitmap.Config.ALPHA_8);
            final Canvas letters = new Canvas(atlas);
            blue.setColor(0xff000000);
            for (int i = 0; i < 4; i++) letters.drawRect(16 * i + i, 0, 16 * i + 16, 16, blue);
            final Bitmap to = filled(64, 16, Bitmap.Config.ARGB_8888, 0xffffffff);
            final Canvas canvas = new Canvas(to);
            final int[] colours = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xff102030};
            for (int i = 0; i < 4; i++) {
                blue.setColor(colours[i]);
                canvas.drawBitmap(atlas, new Rect(16 * i, 0, 16 * i + 16, 16), new Rect(48 - 16 * i, 0, 64 - 16 * i, 16), blue);
            }
            for (int i = 0; i < 4; i++) {
                colour("letter " + i, colours[i], to.getPixel(48 - 16 * i + 8, 8));
                colour("gap of letter " + i, i == 0 ? colours[0] : 0xffffffff, to.getPixel(48 - 16 * i, 8));
            }
            canvas.drawBitmap(atlas, new Rect(70, 0, 80, 16), new Rect(0, 0, 64, 16), blue);  // beside it
            colour("nothing drawn", colours[3], to.getPixel(8, 8));
        });
        part("extractAlpha", () -> {
            final Bitmap mask = filled(width, height, Bitmap.Config.ARGB_8888, 0x40123456).extractAlpha();
            same("getConfig", Bitmap.Config.ALPHA_8, mask.getConfig());
            same("getByteCount", width * height, mask.getByteCount());
            colour("getPixel", 0x40000000, mask.getPixel(0, 0));
            final Bitmap to = filled(width, height, Bitmap.Config.ARGB_8888, 0xff000000);
            blue.setColor(0xffffffff);
            new Canvas(to).drawBitmap(mask, 0, 0, blue);
            near("drawn in white on black", 0xff404040, to.getPixel(0, 0));
        });
    }

    private void rgb565() {
        part("RGB_565", () -> {
            final Bitmap b = filled(2, 2, Bitmap.Config.RGB_565, 0xff123456);
            colour("getPixel", 0xff103452, b.getPixel(1, 1));
            same("words", hex((short) 0x11aa, (short) 0x11aa, (short) 0x11aa, (short) 0x11aa), hex(shorts(b)));
            final short[] words = {(short) 0xf800, 0x07e0, 0x001f, (short) 0x8410};
            b.copyPixelsFromBuffer(ShortBuffer.wrap(words));
            final int[] pixels = new int[4];
            b.getPixels(pixels, 0, 2, 0, 0, 2, 2);
            final int[] colours = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xff848284};
            for (int i = 0; i < 4; i++) colour("getPixels", colours[i], pixels[i]);
            same("words again", hex(words), hex(shorts(b)));
            final ByteBuffer native565 = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN);
            native565.asShortBuffer().put(words);
            same("bytes for native code", Arrays.toString(native565.array()), Arrays.toString(exchange(b, new byte[] {0, -8, 0, -8, 0, -8, 0, -8})));
            colour("written by native code", 0xffff0000, b.getPixel(1, 0));
            b.setHasAlpha(true);
            same("hasAlpha", false, b.hasAlpha());
            final Bitmap copy = filled(2, 2, Bitmap.Config.ARGB_8888, 0x80ff0000).copy(Bitmap.Config.RGB_565, true);
            same("hasAlpha of a copy", false, copy.hasAlpha());
            colour("a copy of a translucent bitmap", 0xff840000, copy.getPixel(0, 0));
            final Bitmap to = filled(2, 2, Bitmap.Config.ARGB_8888, 0xffffffff);
            new Canvas(to).drawBitmap(copy, 0, 0, null);
            near("that copy drawn on white", 0xff820000, to.getPixel(0, 0));
            new Canvas(to).drawBitmap(Bitmap.createBitmap(2, 2, Bitmap.Config.RGB_565), 0, 0, null);
            colour("a new bitmap drawn on white", 0xff000000, to.getPixel(0, 0));
        });
    }

    private void halfFloats() {
        part("RGBA_F16", () -> {
            final Bitmap b = filled(1, 1, Bitmap.Config.RGBA_F16, 0xff0080ff);
            same("shorts", hex((short) 0, (short) 0x3804, (short) 0x3c00, (short) 0x3c00), hex(shorts(b)));
            b.eraseColor(0x80ffffff);  // multiplied by the alpha
            same("translucent shorts", hex((short) 0x3804, (short) 0x3804, (short) 0x3804, (short) 0x3804), hex(shorts(b)));
            b.copyPixelsFromBuffer(ShortBuffer.wrap(new short[] {0x3c00, 0, 0x3804, 0x3c00}));
            colour("getPixel", 0xffff0080, b.getPixel(0, 0));
            // Brighter than white and less than black, which a screen without HDR cannot show.
            b.copyPixelsFromBuffer(ShortBuffer.wrap(new short[] {0x4000, (short) 0xbc00, 0x0001, 0x3c00}));
            colour("values beyond a byte", 0xffff0000, b.getPixel(0, 0));
        });
    }

    private void copies() {
        part("copies", () -> {
            final Matrix turn = new Matrix(), quarter = new Matrix();
            turn.setRotate(45);
            quarter.setRotate(90);
            for (Bitmap.Config config : new Bitmap.Config[] {Bitmap.Config.ALPHA_8, Bitmap.Config.RGB_565}) {
                final Bitmap b = filled(8, 4, config, 0xff00ff00);
                same("config of a part", config, Bitmap.createBitmap(b, 1, 1, 4, 2).getConfig());
                same("config when scaled", config, Bitmap.createScaledBitmap(b, 3, 3, true).getConfig());
                same("config after a quarter turn", config, Bitmap.createBitmap(b, 0, 0, 8, 4, quarter, true).getConfig());
                same("config after an eighth", Bitmap.Config.ARGB_8888, Bitmap.createBitmap(b, 0, 0, 8, 4, turn, true).getConfig());
                same("bytes when scaled", 9 * (config == Bitmap.Config.ALPHA_8 ? 1 : 2), Bitmap.createScaledBitmap(b, 3, 3, true).getByteCount());
                same("sameAs in another config", false, b.sameAs(b.copy(Bitmap.Config.ARGB_8888, false)));
                final Bitmap twin = Bitmap.createBitmap(8, 4, config);
                final ByteBuffer pixels = ByteBuffer.allocateDirect(b.getByteCount());
                b.eraseColor(0xff123457);
                b.copyPixelsToBuffer(pixels);
                pixels.rewind();
                twin.copyPixelsFromBuffer(pixels);
                same("sameAs for equal pixels", true, b.sameAs(twin));
            }
        });
    }

    static void report() {
        final BitmapConfigs c = new BitmapConfigs();
        c.sizes();
        c.alpha();
        c.rgb565();
        c.halfFloats();
        c.copies();
        Report.result("bitmap_configs", c.mWrong.length() == 0 ? "ok" : c.mWrong);
    }
}
