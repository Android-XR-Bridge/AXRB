package axrb.test.views;

import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Icon;
import android.os.Bundle;
import android.os.Parcel;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.util.Arrays;

/**
 * Bitmaps in a Parcel, the Config RGBA_1010102, and what Config.HARDWARE refuses. The expected values follow the documentation
 * and AOSP's graphics/java/android/graphics/Bitmap.java and libs/hwui/jni/Bitmap.cpp, not this runtime.
 */
final class BitmapParcels extends Checks {
    private static final String NO_PIXELS = "pixel access is not supported on Config#HARDWARE bitmaps";

    static void report(Context context) {
        final BitmapParcels c = new BitmapParcels();
        c.parcels(context);
        c.tenBits();
        c.hardware();
        c.report("bitmap_parcels");
    }

    /** Something else in every pixel, partly transparent. */
    private static Bitmap filled(int width, int height, Bitmap.Config config) {
        final Bitmap b = Bitmap.createBitmap(width, height, config);
        final int[] pixels = new int[width * height];
        for (int i = 0; i < pixels.length; i++) pixels[i] = i * 0x01030507 + 0x40102030;
        b.setPixels(pixels, 0, width, 0, 0, width, height);
        return b;
    }

    private static int[] pixels(Bitmap b) {
        final int[] pixels = new int[b.getWidth() * b.getHeight()];
        b.getPixels(pixels, 0, b.getWidth(), 0, 0, b.getWidth(), b.getHeight());
        return pixels;
    }

    private static String about(Bitmap b) {
        return b.getWidth() + "x" + b.getHeight() + " " + b.getConfig() + " density " + b.getDensity() + (b.isMutable() ? " mutable" : "")
                + (b.hasAlpha() ? " alpha" : "") + (b.isPremultiplied() ? " premultiplied" : "");
    }

    private void parcels(Context context) {
        for (Bitmap.Config config : Bitmap.Config.values()) {
            if (config == Bitmap.Config.HARDWARE) continue;
            for (int kind = 0; kind < 3; kind++) {
                final boolean opaque = kind == 1, immutable = kind == 2;
                part(config + (opaque ? " opaque" : immutable ? " immutable" : ""), () -> {
                    Bitmap b = filled(31, 17, config);
                    if (opaque || config == Bitmap.Config.RGBA_1010102) {  // whose alpha has four steps only
                        b.setHasAlpha(false);
                        b.setPixels(pixels(b), 0, 31, 0, 0, 31, 17);
                        b.setHasAlpha(!opaque);
                    }
                    if (immutable) b = b.copy(config, false);
                    b.setDensity(123);
                    final int[] before = pixels(b);
                    final String about = about(b);
                    final Parcel parcel = Parcel.obtain();
                    parcel.writeInt(5);
                    parcel.writeParcelable(b, 0);
                    parcel.writeString("behind");
                    if (!immutable) b.eraseColor(0xff00ff00);
                    parcel.setDataPosition(0);
                    same("before it", 5, parcel.readInt());
                    final Bitmap read = parcel.readParcelable(Bitmap.class.getClassLoader());
                    same("behind it", "behind", parcel.readString());
                    parcel.recycle();
                    same("properties", about, about(read));
                    same("pixels", true, Arrays.equals(before, pixels(read)));
                    same("another one", true, read != b);
                });
            }
        }
        part("Bundle", () -> {
            final Bitmap large = filled(1500, 1100, Bitmap.Config.ARGB_8888);  // 6.6 MB, a Binder transaction has 1 MB
            final Bundle bundle = new Bundle();
            bundle.putParcelable("bitmap", large);
            bundle.putParcelableArray("two", new Bitmap[] {large, filled(2, 2, Bitmap.Config.RGB_565)});
            final Parcel parcel = Parcel.obtain();
            parcel.writeBundle(bundle);
            parcel.setDataPosition(0);
            final Bundle read = parcel.readBundle(getClass().getClassLoader());
            same("sameAs", true, large.sameAs(read.<Bitmap>getParcelable("bitmap")));
            same("array", "2x2", ((Bitmap) read.getParcelableArray("two")[1]).getWidth() + "x2");
        });
        part("Intent", () -> {
            final Bitmap b = filled(9, 5, Bitmap.Config.ARGB_8888);
            final Parcel parcel = Parcel.obtain();
            new Intent("test").putExtra("data", b).writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            same("sameAs", true, b.sameAs(Intent.CREATOR.createFromParcel(parcel).<Bitmap>getParcelableExtra("data")));
        });
        part("Icon", () -> {
            final Bitmap b = filled(9, 5, Bitmap.Config.ARGB_8888).copy(Bitmap.Config.HARDWARE, false);
            b.setDensity(77);
            final Parcel parcel = Parcel.obtain();
            Icon.createWithBitmap(b).writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            final Bitmap read = ((BitmapDrawable) Icon.CREATOR.createFromParcel(parcel).loadDrawable(context)).getBitmap();
            same("density", 77, read.getDensity());
            same("pixels", true, Arrays.equals(pixels(b.copy(Bitmap.Config.ARGB_8888, false)), pixels(read.copy(Bitmap.Config.ARGB_8888, false))));
        });
        part("recycled", () -> {
            final Bitmap b = filled(2, 2, Bitmap.Config.ARGB_8888);
            b.recycle();
            refused("writeToParcel", IllegalStateException.class, "Can't parcel a recycled bitmap", () -> b.writeToParcel(Parcel.obtain(), 0));
        });
    }

    /** Red has the lowest ten bits of a word, the alpha the highest two. */
    private static int word(int r, int g, int b, int a) {
        return r | g << 10 | b << 20 | a << 30;
    }

    private void tenBits() {
        part("RGBA_1010102", () -> {
            final Bitmap.Config config = Bitmap.Config.RGBA_1010102;
            same("order", 6, config.ordinal());
            final Bitmap b = Bitmap.createBitmap(300, 2, config);  // more than one block of read_row
            same("getConfig", config, b.getConfig());
            same("bytes", "1200 2400 2400", b.getRowBytes() + " " + b.getByteCount() + " " + b.getAllocationByteCount());
            same("info", "[300, 2, 1200, 10, 0]", Arrays.toString(BitmapConfigs.info(b)));
            b.setPixel(0, 0, 0xffff8000);
            b.setPixel(299, 1, 0xff0000ff);
            final IntBuffer words = IntBuffer.allocate(600);
            b.copyPixelsToBuffer(words);
            same("position", 600, words.position());
            same("words", Integer.toHexString(word(1023, 514, 0, 3)) + " 0 " + Integer.toHexString(word(0, 0, 1023, 3)),
                    Integer.toHexString(words.get(0)) + " " + Integer.toHexString(words.get(1)) + " " + Integer.toHexString(words.get(599)));
            final byte[] locked = BitmapConfigs.exchange(b, null);
            same("locked", true, ByteBuffer.wrap(locked).order(ByteOrder.nativeOrder()).asIntBuffer().equals(IntBuffer.wrap(words.array())));
            words.put(0, word(0, 1023, 512, 3)).put(299, word(341, 0, 0, 1)).put(300, word(4, 8, 1023, 3)).rewind();
            b.copyPixelsFromBuffer(words);
            colour("green", 0xff00ff80, b.getPixel(0, 0));
            colour("a third", 0x55ff0000, b.getPixel(299, 0));
            colour("next row", 0xff0102ff, b.getPixel(0, 1));
            colour("the last", 0xff0000ff, b.getPixel(299, 1));
            BitmapConfigs.exchange(b, new byte[] {(byte) 0xff, 3, 0, (byte) 0xc0});
            colour("from native code", 0xffff0000, b.getPixel(0, 0));
            same("copy", config, b.copy(config, true).getConfig());
            b.reconfigure(150, 2, Bitmap.Config.RGBA_F16);
            refused("does not fit", IllegalArgumentException.class, null, () -> b.reconfigure(301, 2, config));
        });
    }

    private void hardware() {
        part("HARDWARE", () -> {
            final Bitmap soft = filled(8, 4, Bitmap.Config.ARGB_8888), b = soft.copy(Bitmap.Config.HARDWARE, false);
            final Class<IllegalStateException> state = IllegalStateException.class;
            refused("getPixel", state, "unable to getPixel(), " + NO_PIXELS, () -> b.getPixel(0, 0));
            refused("getPixels", state, "unable to getPixels(), " + NO_PIXELS, () -> pixels(b));
            refused("copyPixelsToBuffer", state, "unable to copyPixelsToBuffer, " + NO_PIXELS, () -> b.copyPixelsToBuffer(ByteBuffer.allocate(128)));
            refused("copyPixelsFromBuffer", state, "unable to copyPixelsFromBuffer, Config#HARDWARE bitmaps are immutable",
                    () -> b.copyPixelsFromBuffer(ByteBuffer.allocate(128)));
            same("sameAs a copy", true, b.sameAs(b.copy(Bitmap.Config.HARDWARE, false)));
            same("copy", true, soft.sameAs(b.copy(Bitmap.Config.ARGB_8888, false)));
            final Parcel parcel = Parcel.obtain();
            parcel.writeParcelable(b, 0);
            parcel.setDataPosition(0);
            final Bitmap read = parcel.readParcelable(null);
            same("pixels from a parcel", true, Arrays.equals(pixels(soft), pixels(read)));
        });
    }
}
