package axrb.test.views;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.nio.ShortBuffer;
import java.util.Random;

/**
 * Bitmaps copied to and from every kind of buffer, and locked by native code. The results are digests of all the bytes,
 * positions and exceptions: they are the same whichever way the runtime copies (AXRB_DIRECT_QUICK_PIXELS).
 */
final class PixelCopies {
    private static final int[][] SIZES = {{1, 1}, {1, 9}, {5, 3}, {256, 2}, {257, 3}, {64, 64}, {300, 40}};
    private static final int KINDS = 15, SPARE = 24;

    private final Random mRandom = new Random(7);
    private long mDigest;

    /** Hashes what native code sees of the bitmap, changes every third pixel and leaves the others. */
    static native int changeBitmap(Bitmap bitmap, int seed);

    static void report() {
        Report.result("pixel_buffers", buffers());
        Report.result("pixel_locks", locked());
        Report.result("pixel_threads", threads());
    }

    private void add(long value) {
        mDigest = mDigest * 1000003 + value;
    }

    private Bitmap bitmap(int i) {
        final int width = SIZES[i % SIZES.length][0], height = SIZES[i % SIZES.length][1];
        final Bitmap.Config[] configs = {Bitmap.Config.ARGB_8888, Bitmap.Config.ARGB_8888, Bitmap.Config.RGBA_F16, Bitmap.Config.ALPHA_8,
                Bitmap.Config.RGB_565};
        final Bitmap b = Bitmap.createBitmap(width, height, configs[i % 5]);
        final int[] pixels = new int[width * height];
        for (int p = 0; p < pixels.length; p++) pixels[p] = mRandom.nextInt() | (i % 3 == 0 ? 0xff000000 : 0);
        b.setPixels(pixels, 0, width, 0, 0, width, height);
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setColor(0x7f3060c0);
        new Canvas(b).drawCircle(width * 0.4f, height * 0.5f, height * 0.4f + 1, paint);
        if (i % 7 == 5) b.setHasAlpha(!b.hasAlpha());
        if (i % 4 == 3) b.setPremultiplied(false);
        return b;
    }

    private static ByteBuffer part(ByteBuffer all, int from) {
        all.position(from);
        return all.slice();
    }

    /** A buffer over `memory` or `array` with some room before its position and after its limit. */
    private static Buffer buffer(int kind, ByteBuffer memory, ByteBuffer array, int bytes) {
        final Buffer b;
        int unit = 1;
        switch (kind) {
            case 0: b = part(memory, 0).order(ByteOrder.nativeOrder()); break;
            case 1: b = part(memory, 0).order(ByteOrder.BIG_ENDIAN); break;
            case 2: b = part(memory, 5); break;
            case 3: b = array; break;
            case 4: b = part(array, 7); break;
            case 5: b = part(memory, 0).order(ByteOrder.nativeOrder()).asIntBuffer(); unit = 4; break;
            case 6: b = part(memory, 0).order(ByteOrder.BIG_ENDIAN).asIntBuffer(); unit = 4; break;
            case 7: b = part(array, 0).order(ByteOrder.nativeOrder()).asIntBuffer(); unit = 4; break;
            case 8: b = part(memory, 0).order(ByteOrder.nativeOrder()).asShortBuffer(); unit = 2; break;
            case 9: b = part(memory, 0).order(ByteOrder.BIG_ENDIAN).asShortBuffer(); unit = 2; break;
            case 10: b = part(array, 0).order(ByteOrder.BIG_ENDIAN).asShortBuffer(); unit = 2; break;
            case 11: b = part(memory, 0).asReadOnlyBuffer(); break;
            case 12: b = array.asReadOnlyBuffer(); break;
            case 13: b = part(memory, 0).order(ByteOrder.nativeOrder()).asFloatBuffer(); unit = 4; break;  // not supported
            default: b = part(memory, 0); bytes--; break;  // too small
        }
        b.position(8 / unit);
        b.limit((8 + bytes) / unit);
        return b;
    }

    private void copy(Bitmap bitmap, Buffer buffer, boolean toBitmap) {
        try {
            if (toBitmap) bitmap.copyPixelsFromBuffer(buffer);
            else bitmap.copyPixelsToBuffer(buffer);
        } catch (RuntimeException e) {
            add((e.getClass().getName() + e.getMessage()).hashCode());
        }
        add(buffer.position());
        add(buffer.limit());
    }

    private void pixels(Bitmap bitmap) {
        final int[] pixels = new int[bitmap.getWidth() * bitmap.getHeight()];
        bitmap.getPixels(pixels, 0, bitmap.getWidth(), 0, 0, bitmap.getWidth(), bitmap.getHeight());
        add(java.util.Arrays.hashCode(pixels));
    }

    /** Int and short arrays with an offset into them. */
    private void arrays(Bitmap bitmap, int bytes) {
        final int[] ints = new int[bytes / 4 + 9];
        final IntBuffer i = IntBuffer.wrap(ints, 2, bytes / 4 + 7).slice();
        i.position(3);
        copy(bitmap, i, false);
        add(java.util.Arrays.hashCode(ints));
        i.position(1);
        copy(bitmap, i, true);
        final short[] shorts = new short[bytes / 2 + 9];
        final ShortBuffer s = ShortBuffer.wrap(shorts, 3, bytes / 2 + 6).slice();
        s.position(2);
        copy(bitmap, s, false);
        add(java.util.Arrays.hashCode(shorts));
        s.position(1);
        copy(bitmap, s, true);
        pixels(bitmap);
    }

    static String buffers() {
        final PixelCopies c = new PixelCopies();
        for (int i = 0; i < 35; i++) {
            final Bitmap bitmap = c.bitmap(i);
            final int bytes = bitmap.getByteCount();
            final byte[] content = new byte[bytes + SPARE];
            for (int kind = 0; kind < KINDS; kind++) {
                final ByteBuffer memory = ByteBuffer.allocateDirect(bytes + SPARE), array = ByteBuffer.allocate(bytes + SPARE);
                c.copy(bitmap, buffer(kind, memory, array, bytes), false);
                for (ByteBuffer from : new ByteBuffer[] {memory, array}) {
                    from.clear();
                    from.get(content);
                    c.add(java.util.Arrays.hashCode(content));
                    c.mRandom.nextBytes(content);
                    from.clear();
                    from.put(content).clear();
                }
                c.copy(bitmap, buffer(kind, memory, array, bytes), true);
                c.pixels(bitmap);
            }
            c.arrays(bitmap, bytes);
            bitmap.recycle();
            c.copy(bitmap, ByteBuffer.allocateDirect(bytes), false);
            c.copy(bitmap, ByteBuffer.allocateDirect(bytes), true);
        }
        return Long.toHexString(c.mDigest);
    }

    static String locked() {
        final PixelCopies c = new PixelCopies();
        for (int i = 0; i < 70; i++) {
            final Bitmap bitmap = c.bitmap(i);
            c.pixels(bitmap);
            c.add(changeBitmap(bitmap, i));
            c.pixels(bitmap);
        }
        return Long.toHexString(c.mDigest);
    }

    /** One bitmap per thread, of growing and shrinking sizes: nobody gets another's pixels. */
    static String threads() {
        final java.util.concurrent.atomic.AtomicInteger wrong = new java.util.concurrent.atomic.AtomicInteger();
        final Thread[] threads = new Thread[4];
        for (int t = 0; t < threads.length; t++) {
            final int colour = 0xff102030 * (t + 1) | 0xff000000;
            threads[t] = new Thread(() -> {
                for (int i = 0; i < 60; i++) {
                    final int size = 20 + (i * 37 & 127);
                    final Bitmap bitmap = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888);
                    bitmap.eraseColor(colour);
                    changeBitmap(bitmap, 0);
                    final IntBuffer pixels = IntBuffer.allocate(size * size);
                    bitmap.copyPixelsToBuffer(pixels);
                    final int rgba = colour & 0xff00ff00 | (colour & 255) << 16 | colour >> 16 & 255;
                    for (int p = 0; p < size * size; p++) {
                        if (pixels.get(p) != (p % 3 == 0 ? 0xff000000 : rgba)) wrong.incrementAndGet();
                    }
                }
            });
            threads[t].start();
        }
        try {
            for (Thread t : threads) t.join();
        } catch (InterruptedException e) {
            return e.toString();
        }
        return Integer.toString(wrong.get());
    }
}
