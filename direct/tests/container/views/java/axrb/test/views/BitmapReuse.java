package axrb.test.views;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;
import java.util.Arrays;

/**
 * What image libraries do with their pools of bitmaps: reconfigure() and BitmapFactory.Options.inBitmap. The expected values
 * follow the documentation and AOSP's libs/hwui/jni/Bitmap.cpp and BitmapFactory.cpp, not this runtime.
 */
final class BitmapReuse extends Checks {
    private static final String TOO_SMALL = "Problem decoding into existing bitmap";

    private byte[] mPng, mJpeg;  // 40x20, translucent blue with a green pixel, and opaque

    /** Locks the pixels, lets reconfigure() run, unlocks. What each of the native calls returned. */
    static native String reconfigureLocked(Bitmap bitmap, int width, int height, Bitmap.Config config);

    private void is(Bitmap b, int width, int height, Bitmap.Config config, int pixelBytes, int allocation, boolean alpha) {
        same("size", width + "x" + height + " " + config, b.getWidth() + "x" + b.getHeight() + " " + b.getConfig());
        same("getRowBytes", width * pixelBytes, b.getRowBytes());
        same("getByteCount", width * height * pixelBytes, b.getByteCount());
        same("getAllocationByteCount", allocation, b.getAllocationByteCount());
        same("hasAlpha", alpha, b.hasAlpha());
        final int[] info = BitmapConfigs.info(b);
        same("info", width + " " + height + " " + width * pixelBytes, info[0] + " " + info[1] + " " + info[2]);
    }

    /** All pixels can be written, read and drawn. */
    private void usable(Bitmap b) {
        final int w = b.getWidth(), h = b.getHeight();
        b.eraseColor(0xffff0000);
        new Canvas(b).drawColor(0xff0000ff);
        b.setPixel(w - 1, h - 1, 0xffffffff);
        final Bitmap to = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        to.setDensity(b.getDensity());  // otherwise drawBitmap() scales
        new Canvas(to).drawBitmap(b, 0, 0, null);
        final boolean mask = b.getConfig() == Bitmap.Config.ALPHA_8;
        colour("first pixel drawn", mask ? 0xff000000 : 0xff0000ff, to.getPixel(0, 0));
        colour("last pixel drawn", mask ? 0xff000000 : 0xffffffff, to.getPixel(w - 1, h - 1));
        final ByteBuffer memory = ByteBuffer.allocate(b.getByteCount());
        b.copyPixelsToBuffer(memory);
        same("bytes copied", b.getByteCount(), memory.position());
        same("bytes locked", b.getByteCount(), BitmapConfigs.exchange(b, null).length);
    }

    private void reconfigure() {
        final Bitmap.Config full = Bitmap.Config.ARGB_8888, packed = Bitmap.Config.RGB_565, mask = Bitmap.Config.ALPHA_8;
        part("reconfigure", () -> {
            final Bitmap b = Bitmap.createBitmap(64, 32, full);
            b.setDensity(123);
            final Bitmap screen = Bitmap.createBitmap(64, 32, full);
            b.eraseColor(0xff00ff00);
            new Canvas(screen).drawBitmap(b, 0, 0, null);  // which the canvas may remember
            int generation = b.getGenerationId();
            b.reconfigure(48, 40, packed);
            is(b, 48, 40, packed, 2, 8192, false);
            same("another generation", true, generation != b.getGenerationId());
            usable(b);
            b.reconfigure(16, 16, full);
            is(b, 16, 16, full, 4, 8192, true);
            usable(b);
            generation = b.getGenerationId();
            b.setConfig(Bitmap.Config.ARGB_8888);
            same("another generation with the same size", true, generation != b.getGenerationId());
            b.setConfig(mask);
            b.setWidth(128);
            b.setHeight(64);
            is(b, 128, 64, mask, 1, 8192, true);
            usable(b);
            b.reconfigure(16, 64, Bitmap.Config.RGBA_F16);
            is(b, 16, 64, Bitmap.Config.RGBA_F16, 8, 8192, true);
            usable(b);
            b.reconfigure(64, 32, Bitmap.Config.ARGB_4444);
            is(b, 64, 32, full, 4, 8192, true);
            usable(b);
            same("isMutable", true, b.isMutable());
            same("getDensity", 123, b.getDensity());
        });
        part("reconfigure to an opaque bitmap", () -> {
            final Bitmap b = Bitmap.createBitmap(8, 8, full);
            same("isPremultiplied", true, b.isPremultiplied());
            b.setHasAlpha(false);
            same("isPremultiplied without alpha", false, b.isPremultiplied());
            b.reconfigure(4, 4, full);
            same("hasAlpha stays false", false, b.hasAlpha());
            b.setConfig(packed);
            b.setHasAlpha(true);
            same("hasAlpha of RGB_565", false, b.hasAlpha());
            b.setConfig(full);
            same("hasAlpha after RGB_565", true, b.hasAlpha());
            same("isPremultiplied after RGB_565", true, b.isPremultiplied());
            b.setPremultiplied(false);
            b.setConfig(packed);
            b.setConfig(full);
            same("setPremultiplied(false) stays", false, b.isPremultiplied());
        });
        part("reconfigure refuses", () -> {
            final Bitmap b = Bitmap.createBitmap(8, 8, packed);
            final Class<? extends Throwable> argument = IllegalArgumentException.class, state = IllegalStateException.class;
            b.setPixel(3, 3, 0xffffffff);
            refused("more than there is", argument, "Bitmap not large enough to support new configuration", () -> b.setConfig(full));
            refused("much more", argument, "Bitmap not large enough to support new configuration", () -> b.reconfigure(65536, 65536, mask));
            refused("no width", argument, "width and height must be > 0", () -> b.setWidth(0));
            is(b, 8, 8, packed, 2, 128, false);
            colour("the pixels stay", 0xffffffff, b.getPixel(3, 3));
            b.recycle();
            refused("a recycled one", state, "Can't call reconfigure() on a recycled bitmap", () -> b.setWidth(4));
            final Bitmap fixed = Bitmap.createBitmap(new int[16], 4, 4, full);
            refused("an immutable one", state, "only mutable bitmaps may be reconfigured", () -> fixed.setWidth(2));
        });
        part("reconfigure while native code has the pixels", () -> {
            final Bitmap b = Bitmap.createBitmap(64, 64, full);
            reconfigureLocked(b, 128, 128, mask);  // forbidden, but nothing may break
            is(b, 128, 128, mask, 1, 16384, true);
            usable(b);
        });
    }

    private Bitmap decode(byte[] image, BitmapFactory.Options opts) {
        return BitmapFactory.decodeByteArray(image, 0, image.length, opts);
    }

    private void sameImage(byte[] image, Bitmap b) {
        final Bitmap expected = decode(image, null).copy(b.getConfig(), false);
        same("the image", true, expected.sameAs(b));
    }

    private static BitmapFactory.Options into(Bitmap b) {
        final BitmapFactory.Options opts = new BitmapFactory.Options();
        opts.inBitmap = b;
        return opts;
    }

    private void inBitmap(File directory) {
        final Bitmap.Config full = Bitmap.Config.ARGB_8888, packed = Bitmap.Config.RGB_565;
        part("inBitmap", () -> {
            final Bitmap b = Bitmap.createBitmap(40, 20, full);
            b.eraseColor(0xffff0000);
            b.setDensity(123);
            final int generation = b.getGenerationId(), density = Bitmap.createBitmap(1, 1, full).getDensity();
            same("the same object", true, decode(mPng, into(b)) == b);
            is(b, 40, 20, full, 4, 3200, true);
            sameImage(mPng, b);
            same("another generation", true, generation != b.getGenerationId());
            same("getDensity", density, b.getDensity());
            same("isMutable", true, b.isMutable());
            usable(b);
            final BitmapFactory.Options opts = into(b);
            same("from a stream", true, BitmapFactory.decodeStream(new ByteArrayInputStream(mJpeg), null, opts) == b);
            same("outWidth", "40x20", opts.outWidth + "x" + opts.outHeight);
            is(b, 40, 20, full, 4, 3200, false);
            sameImage(mJpeg, b);
        });
        part("inBitmap of another size and config", () -> {
            final Bitmap b = Bitmap.createBitmap(100, 50, packed);
            same("larger", true, decode(mPng, into(b)) == b);
            is(b, 40, 20, full, 4, 10000, true);
            sameImage(mPng, b);
            final BitmapFactory.Options opts = into(b);
            opts.inPreferredConfig = packed;
            opts.inSampleSize = 2;
            same("with inSampleSize", true, decode(mJpeg, opts) == b);
            is(b, 20, 10, packed, 2, 10000, false);
        });
        part("inBitmap that is scaled", () -> {
            final Bitmap b = Bitmap.createBitmap(80, 40, full);
            final BitmapFactory.Options opts = into(b);
            opts.inDensity = 160;
            opts.inTargetDensity = 320;
            opts.inPremultiplied = false;
            same("the same object", true, decode(mPng, opts) == b);
            is(b, 80, 40, full, 4, 12800, true);
            same("getDensity", 320, b.getDensity());
            same("isPremultiplied", false, b.isPremultiplied());
            opts.inTargetDensity = 328;
            refused("a little larger", IllegalArgumentException.class, TOO_SMALL, () -> decode(mPng, opts));
        });
        part("inBitmap refuses", () -> {
            final Class<? extends Throwable> argument = IllegalArgumentException.class;
            final Bitmap b = Bitmap.createBitmap(40, 19, full);
            b.eraseColor(0xffff0000);
            refused("too small", argument, TOO_SMALL, () -> decode(mPng, into(b)));
            is(b, 40, 19, full, 4, 3040, true);
            colour("the pixels stay", 0xffff0000, b.getPixel(39, 18));
            refused("no image", argument, TOO_SMALL, () -> decode(new byte[100], into(b)));
            final BitmapFactory.Options bounds = into(b);
            bounds.inJustDecodeBounds = true;
            refused("inJustDecodeBounds", argument, TOO_SMALL, () -> decode(mPng, bounds));
            final File file = new File(directory, "reuse.png");
            try (FileOutputStream out = new FileOutputStream(file)) {
                out.write(mPng);
            }
            same("a file for one that is too small", "null", "" + BitmapFactory.decodeFile(file.getPath(), into(b)));
            final Bitmap fixed = Bitmap.createBitmap(new int[800], 40, 20, full);
            final Bitmap other = decode(mPng, into(fixed));
            same("an immutable one is left alone", true, other != null && other != fixed && !other.isMutable());
            sameImage(mPng, other);
            b.recycle();
            refused("a recycled one", argument, "Cannot reuse a recycled Bitmap", () -> decode(mPng, into(b)));
        });
    }

    private void preferredConfig(File directory) {
        final Bitmap.Config full = Bitmap.Config.ARGB_8888, packed = Bitmap.Config.RGB_565, floats = Bitmap.Config.RGBA_F16;
        final Bitmap.Config[][] cases = {{null, full, full}, {Bitmap.Config.ARGB_4444, full, full}, {full, full, full},
                {packed, full, packed}, {floats, floats, floats}, {Bitmap.Config.HARDWARE, Bitmap.Config.HARDWARE, Bitmap.Config.HARDWARE}};
        for (Bitmap.Config[] c : cases) {
            for (int opaque = 0; opaque < 2; opaque++) {
                final byte[] image = opaque == 0 ? mPng : mJpeg;
                final Bitmap.Config expected = c[1 + opaque];
                part("inPreferredConfig " + c[0] + (opaque == 0 ? " with alpha" : " without alpha"), () -> {
                    final BitmapFactory.Options opts = new BitmapFactory.Options();
                    opts.inPreferredConfig = c[0];
                    opts.inJustDecodeBounds = true;
                    same("only the bounds", "null", "" + decode(image, opts));
                    same("outConfig of the bounds", expected, opts.outConfig);
                    opts.inJustDecodeBounds = false;
                    final Bitmap b = decode(image, opts);
                    same("getConfig", expected, b.getConfig());
                    same("outConfig", expected, opts.outConfig);
                    same("getByteCount", 800 * (expected == packed ? 2 : expected == floats ? 8 : 4), b.getByteCount());
                    same("hasAlpha", image == mPng, b.hasAlpha());
                    same("isMutable", false, b.isMutable());
                });
            }
        }
        part("HARDWARE", () -> {
            final BitmapFactory.Options opts = new BitmapFactory.Options();
            opts.inPreferredConfig = Bitmap.Config.HARDWARE;
            final Bitmap b = decode(mPng, opts);
            final android.graphics.Matrix turn = new android.graphics.Matrix();
            turn.setRotate(90);
            final Bitmap turned = Bitmap.createBitmap(b, 0, 0, 40, 20, turn, true);
            same("turned", "20x40 HARDWARE", turned.getWidth() + "x" + turned.getHeight() + " " + turned.getConfig());
            opts.inMutable = true;
            refused("a mutable one", IllegalArgumentException.class, null, () -> decode(mPng, opts));
            opts.inPreferredConfig = packed;
            same("inMutable", true, decode(mJpeg, opts).isMutable());
        });
        part("bounds", () -> {
            final BitmapFactory.Options opts = new BitmapFactory.Options();
            opts.inJustDecodeBounds = true;
            opts.inDensity = 160;
            opts.inTargetDensity = 320;
            decode(mPng, opts);
            same("are not scaled", "40x20", opts.outWidth + "x" + opts.outHeight);
            decode(new byte[100], opts);
            same("of no image", "-1x-1 null null", opts.outWidth + "x" + opts.outHeight + " " + opts.outMimeType + " " + opts.outConfig);
        });
        part("decodeFileDescriptor", () -> {
            final File file = new File(directory, "descriptor.bin");
            try (FileOutputStream out = new FileOutputStream(file)) {
                out.write(new byte[7]);
                out.write(mPng);
            }
            try (FileInputStream in = new FileInputStream(file)) {
                in.skip(7);
                for (int i = 0; i < 2; i++) sameImage(mPng, BitmapFactory.decodeFileDescriptor(in.getFD()));
                same("the position", 7L, in.getChannel().position());
            }
        });
    }

    static void report(Context context) {
        final BitmapReuse c = new BitmapReuse();
        final Bitmap b = Bitmap.createBitmap(40, 20, Bitmap.Config.ARGB_8888);
        b.eraseColor(0x800000ff);
        b.setPixel(39, 19, 0xff00ff00);
        final ByteArrayOutputStream png = new ByteArrayOutputStream(), jpeg = new ByteArrayOutputStream();
        b.compress(Bitmap.CompressFormat.PNG, 100, png);
        b.compress(Bitmap.CompressFormat.JPEG, 100, jpeg);
        c.mPng = png.toByteArray();
        c.mJpeg = jpeg.toByteArray();
        c.reconfigure();
        c.inBitmap(context.getCacheDir());
        c.preferredConfig(context.getCacheDir());
        c.report("bitmap_reuse");
    }
}
