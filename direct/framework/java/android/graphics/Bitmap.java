package android.graphics;

import android.os.Parcel;
import android.os.Parcelable;
import android.util.DisplayMetrics;
import java.io.IOException;
import java.io.OutputStream;

/**
 * A pixel buffer held by the host. It has 32 premultiplied bits per pixel
 * whatever the Config; apps see the sizes, the bytes and the colours that the
 * Config has on Android. The collector frees the pixels once the Bitmap is
 * unreachable, or at once on recycle().
 */
public final class Bitmap implements Parcelable {
    public static final int DENSITY_NONE = 0;

    public enum Config {
        ALPHA_8, RGB_565, ARGB_4444, ARGB_8888, RGBA_F16, HARDWARE, RGBA_1010102
    }

    public enum CompressFormat {
        JPEG, PNG, WEBP, WEBP_LOSSY, WEBP_LOSSLESS
    }

    /** Read by libjnigraphics.so. */
    final long mNativePtr;
    /**
     * The same. What the Config has in memory: 1 the alpha, 2 a 5-6-5 word, 4 bytes R, G, B, A, 8 the same as floats,
     * and 10 a word of 10 bits for each of R, G, B and 2 for the alpha.
     */
    private int mPixelFormat;
    private final java.lang.ref.Cleaner.Cleanable mCleanable;
    private int mWidth;
    private int mHeight;
    private Config mConfig;
    /** What the first size and Config need, and any later ones may. */
    private final int mAllocationBytes;
    private boolean mMutable;
    private boolean mRecycled;
    private boolean mPremultiplied = true;
    int mDensity = sDefaultDensity();
    byte[] mNinePatchChunk;
    private Bitmap mFiltered;
    private int mFilteredColor;
    private int[] mFilter;
    private long mFilteredGeneration;
    private final Rect mFilteredPart = new Rect();

    static int sDefaultDensity() {
        return DisplayMetrics.DENSITY_DEVICE_STABLE;
    }

    Bitmap(long nativePtr, int width, int height, Config config, boolean mutable) {
        if (nativePtr == 0) throw new RuntimeException("internal error: native bitmap is 0");
        mNativePtr = nativePtr;
        become(width, height, config);
        mAllocationBytes = getByteCount();
        mMutable = mutable;
        mCleanable = com.axrb.runtime.NativeCleaner.register(this, nativePtr, (long) width * height * 4,
                Bitmap::nativeFree);
    }

    private void become(int width, int height, Config config) {
        mWidth = width;
        mHeight = height;
        // "Any bitmap created with [ARGB_4444] will be created using ARGB_8888 instead", says its documentation.
        mConfig = config != null && config != Config.ARGB_4444 ? config : Config.ARGB_8888;
        mPixelFormat = mConfig == Config.ALPHA_8 ? 1 : mConfig == Config.RGB_565 ? 2 : mConfig == Config.RGBA_F16 ? 8
                : mConfig == Config.RGBA_1010102 ? 10 : 4;
    }

    private static int pixelBytes(Config config) {
        return config == Config.ALPHA_8 ? 1 : config == Config.RGB_565 ? 2 : config == Config.RGBA_F16 ? 8 : 4;
    }

    // --- creation ----------------------------------------------------------------

    public static Bitmap createBitmap(int width, int height, Config config) {
        return createBitmap(width, height, config, true);
    }

    public static Bitmap createBitmap(int width, int height, Config config, boolean hasAlpha) {
        if (width <= 0 || height <= 0) throw new IllegalArgumentException("width and height must be > 0");
        if (config == Config.HARDWARE) throw new IllegalArgumentException("can't create mutable bitmap with Config.HARDWARE");
        boolean alpha = hasAlpha && config != Config.RGB_565;
        Bitmap b = new Bitmap(nativeCreate(width, height, alpha), width, height, config, true);
        b.eraseColor(alpha ? Color.TRANSPARENT : Color.BLACK);
        return b;
    }

    public static Bitmap createBitmap(DisplayMetrics display, int width, int height, Config config) {
        Bitmap b = createBitmap(width, height, config);
        if (display != null) b.mDensity = display.densityDpi;
        return b;
    }

    public static Bitmap createBitmap(int[] colors, int offset, int stride, int width, int height, Config config) {
        Bitmap b = createBitmap(width, height, config);
        b.setPixels(colors, offset, stride, 0, 0, width, height);
        b.mMutable = false;
        return b;
    }

    public static Bitmap createBitmap(int[] colors, int width, int height, Config config) {
        return createBitmap(colors, 0, width, width, height, config);
    }

    public static Bitmap createBitmap(Bitmap src) {
        return createBitmap(src, 0, 0, src.getWidth(), src.getHeight());
    }

    public static Bitmap createBitmap(Bitmap source, int x, int y, int width, int height) {
        return createBitmap(source, x, y, width, height, null, false);
    }

    public static Bitmap createBitmap(Bitmap source, int x, int y, int width, int height, Matrix m, boolean filter) {
        source.checkRecycled("Can't create a bitmap from a recycled bitmap");
        if (x < 0 || y < 0 || width <= 0 || height <= 0 || x + width > source.mWidth || y + height > source.mHeight) {
            throw new IllegalArgumentException("x + width must be <= bitmap.width() and y + height <= height()");
        }
        if (m == null || m.isIdentity()) {
            if (x == 0 && y == 0 && width == source.mWidth && height == source.mHeight && !source.mMutable) {
                return source;
            }
            Bitmap b = new Bitmap(nativeCopy(source.mNativePtr, x, y, width, height, width, height, filter), width,
                    height, source.mConfig, false);
            b.mDensity = source.mDensity;
            return b;
        }
        if (m.rectStaysRect() && m.m[Matrix.MSKEW_X] == 0 && m.m[Matrix.MSKEW_Y] == 0
                && m.m[Matrix.MSCALE_X] > 0 && m.m[Matrix.MSCALE_Y] > 0) {
            int dw = Math.max(1, Math.round(width * m.m[Matrix.MSCALE_X]));
            int dh = Math.max(1, Math.round(height * m.m[Matrix.MSCALE_Y]));
            Bitmap b = new Bitmap(nativeCopy(source.mNativePtr, x, y, width, height, dw, dh, filter), dw, dh,
                    source.mConfig, false);
            b.mDensity = source.mDensity;
            return b;
        }
        // General transform: draw through a canvas.
        RectF dst = new RectF(0, 0, width, height);
        m.mapRect(dst);
        int dw = Math.max(1, Math.round(dst.width()));
        int dh = Math.max(1, Math.round(dst.height()));
        // As on Android: of the others, none has both colours and transparent corners.
        boolean turned = !m.rectStaysRect() && source.mConfig != Config.RGBA_F16;
        boolean hardware = source.mConfig == Config.HARDWARE;  // nothing can draw into such a one
        Bitmap b = createBitmap(dw, dh, turned || hardware ? Config.ARGB_8888 : source.mConfig, true);
        Canvas c = new Canvas(b);
        c.translate(-dst.left, -dst.top);
        c.concat(m);
        Paint p = new Paint();
        p.setFilterBitmap(filter);
        c.drawBitmap(source, new Rect(x, y, x + width, y + height), new RectF(0, 0, width, height), p);
        b.mDensity = source.mDensity;
        b.mMutable = false;
        if (hardware) b.mConfig = Config.HARDWARE;
        return b;
    }

    public static Bitmap createScaledBitmap(Bitmap src, int dstWidth, int dstHeight, boolean filter) {
        if (dstWidth <= 0 || dstHeight <= 0) throw new IllegalArgumentException("width and height must be > 0");
        src.checkRecycled("Can't scale a recycled bitmap");
        Bitmap b = new Bitmap(nativeCopy(src.mNativePtr, 0, 0, src.mWidth, src.mHeight, dstWidth, dstHeight, filter),
                dstWidth, dstHeight, src.mConfig, false);
        b.mDensity = src.mDensity;
        return b;
    }

    public Bitmap copy(Config config, boolean isMutable) {
        checkRecycled("Can't copy a recycled bitmap");
        Bitmap b;
        if (config == Config.RGB_565 && mConfig != Config.RGB_565) {
            b = createBitmap(mWidth, mHeight, config);  // black, which is what is left where this one is transparent
            b.mDensity = mDensity;
            new Canvas(b).drawBitmap(this, 0, 0, null);
            b.mMutable = isMutable;
            return b;
        }
        if (mConfig == Config.ALPHA_8 && config != Config.ALPHA_8) {
            b = new Bitmap(nativeFiltered(mNativePtr, 0, 0, mWidth, mHeight, true, Color.BLACK, null), mWidth, mHeight, config, isMutable);
            b.setHasAlpha(hasAlpha());
        } else {
            b = new Bitmap(nativeCopy(mNativePtr, 0, 0, mWidth, mHeight, mWidth, mHeight, false), mWidth, mHeight, config,
                    isMutable);
        }
        b.mDensity = mDensity;
        return b;
    }

    public Bitmap extractAlpha() {
        return copy(Config.ALPHA_8, true);
    }

    /**
     * What Canvas.drawBitmap draws of a part of this bitmap, if that is not just its pixels: ALPHA_8 has the paint's colour, the
     * others only the alpha of that, and then comes the ColorFilter.spec(), or null. The last one is kept, as masks and icons are
     * often drawn again. The caller holds this object's lock until it is drawn.
     */
    long filtered(int color, int[] filter, Rect part) {
        final long generation = nativeGeneration(mNativePtr);
        if (mFiltered == null || mFilteredColor != color || !java.util.Arrays.equals(mFilter, filter) || mFilteredGeneration != generation
                || !mFilteredPart.equals(part)) {
            if (mFiltered != null) mFiltered.recycle();
            mFiltered = null;
            mFiltered = new Bitmap(nativeFiltered(mNativePtr, part.left, part.top, part.width(), part.height(), mConfig == Config.ALPHA_8,
                    color, filter), part.width(), part.height(), Config.ARGB_8888, false);
            mFilteredColor = color;
            mFilter = filter;
            mFilteredGeneration = generation;
            mFilteredPart.set(part);
        }
        return mFiltered.mNativePtr;
    }

    // --- reuse ---------------------------------------------------------------------------

    public void reconfigure(int width, int height, Config config) {
        checkRecycled("Can't call reconfigure() on a recycled bitmap");
        if (width <= 0 || height <= 0) throw new IllegalArgumentException("width and height must be > 0");
        if (!mMutable) throw new IllegalStateException("only mutable bitmaps may be reconfigured");
        if (!fits(width, height, config)) {
            throw new IllegalArgumentException("Bitmap not large enough to support new configuration");
        }
        // An opaque bitmap stays opaque, but for RGB_565, which only has to be (Bitmap_reconfigure in libs/hwui/jni/Bitmap.cpp).
        final boolean alpha = config != Config.RGB_565 && (mConfig == Config.RGB_565 || hasAlpha());
        nativeReconfigure(mNativePtr, width, height, alpha);
        become(width, height, config != Config.HARDWARE ? config : Config.ARGB_8888);
    }

    public void setWidth(int width) {
        reconfigure(width, mHeight, mConfig);
    }

    public void setHeight(int height) {
        reconfigure(mWidth, height, mConfig);
    }

    public void setConfig(Config config) {
        reconfigure(mWidth, mHeight, config);
    }

    boolean fits(int width, int height, Config config) {
        return (long) width * height * pixelBytes(config) <= mAllocationBytes;
    }

    /** For BitmapFactory: takes over a decoded image, which has to fit, and frees it. */
    void take(long decoded, int width, int height, Config config) {
        nativeTake(mNativePtr, decoded);
        become(width, height, config);
    }

    // --- properties --------------------------------------------------------------------

    private void checkRecycled(String message) {
        if (mRecycled) throw new IllegalStateException(message);
    }

    private void checkHardware(String message) {
        if (mConfig == Config.HARDWARE) throw new IllegalStateException(message);
    }

    private int pixelBytes(java.nio.Buffer buffer, String what) {
        checkRecycled(what + " called on a recycled bitmap");
        int shift = buffer instanceof java.nio.ByteBuffer ? 0 : buffer instanceof java.nio.ShortBuffer ? 1
                : buffer instanceof java.nio.IntBuffer ? 2 : -1;
        if (shift < 0) throw new RuntimeException("unsupported Buffer subclass");
        int bytes = getByteCount();
        if ((long) buffer.remaining() << shift < bytes) throw new RuntimeException("Buffer not large enough for pixels");
        return bytes;
    }

    /**
     * Copies between the bitmap and the buffer's own memory. False, and nothing is done, for a buffer in the other byte
     * order, a read-only one that is to be written, and a view of another kind of array.
     */
    private boolean copyPixels(java.nio.Buffer buffer, int bytes, boolean toBitmap) {
        java.nio.ByteOrder order = java.nio.ByteOrder.nativeOrder();
        int shift = 0;
        if (buffer instanceof java.nio.ShortBuffer) {
            order = ((java.nio.ShortBuffer) buffer).order();
            shift = 1;
        } else if (buffer instanceof java.nio.IntBuffer) {
            order = ((java.nio.IntBuffer) buffer).order();
            shift = 2;
        }
        boolean array = buffer.hasArray();
        if (order != java.nio.ByteOrder.nativeOrder() || !array && (!buffer.isDirect() || buffer.isReadOnly() && !toBitmap)) {
            return false;
        }
        long start = ((long) buffer.position() + (array ? buffer.arrayOffset() : 0)) << shift;
        if (!nativeCopyPixels(mNativePtr, mWidth, mHeight, mPixelFormat, array ? buffer.array() : buffer, array, start, toBitmap)) {
            return false;
        }
        buffer.position(buffer.position() + (bytes >> shift));
        return true;
    }

    public void copyPixelsToBuffer(java.nio.Buffer dst) {
        checkHardware("unable to copyPixelsToBuffer, pixel access is not supported on Config#HARDWARE bitmaps");
        copyTo(dst);
    }

    private void copyTo(java.nio.Buffer dst) {
        int bytes = pixelBytes(dst, "copyPixelsToBuffer");
        if (copyPixels(dst, bytes, false)) return;
        final int start = dst.position(), unit = unit(dst);
        final java.nio.ByteBuffer pixels = bytesOf(dst, bytes, unit);
        nativeReadPixels(mNativePtr, pixels.array(), mPixelFormat);
        if (dst instanceof java.nio.ByteBuffer) ((java.nio.ByteBuffer) dst).put(pixels);
        else if (dst instanceof java.nio.ShortBuffer) ((java.nio.ShortBuffer) dst).put(pixels.asShortBuffer());
        else ((java.nio.IntBuffer) dst).put(pixels.asIntBuffer());
        dst.position(start + bytes / unit);
    }

    public void copyPixelsFromBuffer(java.nio.Buffer src) {
        checkHardware("unable to copyPixelsFromBuffer, Config#HARDWARE bitmaps are immutable");
        int bytes = pixelBytes(src, "copyPixelsFromBuffer");
        if (copyPixels(src, bytes, true)) return;
        final int unit = unit(src);
        nativeWritePixels(mNativePtr, bytesOf(src, bytes, unit).array(), mPixelFormat);
        src.position(src.position() + bytes / unit);
    }

    /** The bytes of an element of the buffer. */
    private static int unit(java.nio.Buffer buffer) {
        return buffer instanceof java.nio.ByteBuffer ? 1 : buffer instanceof java.nio.ShortBuffer ? 2 : 4;
    }

    /** What is in the buffer, in whole elements: the pixels may end within one. The buffer's position stays. */
    private static java.nio.ByteBuffer bytesOf(java.nio.Buffer buffer, int bytes, int unit) {
        final int start = buffer.position(), count = (bytes + unit - 1) / unit;
        final java.nio.ByteBuffer all = java.nio.ByteBuffer.allocate(count * unit).order(java.nio.ByteOrder.nativeOrder());
        if (unit == 1) {
            ((java.nio.ByteBuffer) buffer).get(all.array());
        } else if (unit == 2) {
            final short[] units = new short[count];
            ((java.nio.ShortBuffer) buffer).get(units);
            all.asShortBuffer().put(units);
        } else {
            final int[] units = new int[count];
            ((java.nio.IntBuffer) buffer).get(units);
            all.asIntBuffer().put(units);
        }
        buffer.position(start);
        return all;
    }

    public final int getWidth() {
        return mWidth;
    }

    public final int getHeight() {
        return mHeight;
    }

    public final Config getConfig() {
        return mConfig;
    }

    public final boolean isMutable() {
        return mMutable;
    }

    public final boolean isRecycled() {
        return mRecycled;
    }

    public void recycle() {
        mRecycled = true;
        mCleanable.clean();
        synchronized (this) {
            if (mFiltered != null) mFiltered.recycle();
            mFiltered = null;
        }
    }

    public final boolean isPremultiplied() {
        return mPremultiplied && (mRecycled || hasAlpha());  // "always false if hasAlpha() is false"
    }

    public final void setPremultiplied(boolean premultiplied) {
        mPremultiplied = premultiplied;
    }

    public final boolean hasAlpha() {
        return nativeHasAlpha(mNativePtr);
    }

    public void setHasAlpha(boolean hasAlpha) {
        if (mConfig != Config.RGB_565) nativeSetHasAlpha(mNativePtr, hasAlpha);  // that one never has
    }

    public final boolean hasMipMap() {
        return false;
    }

    public final void setHasMipMap(boolean hasMipMap) {}

    public int getDensity() {
        return mDensity;
    }

    public void setDensity(int density) {
        mDensity = density;
    }

    public int getScaledWidth(Canvas canvas) {
        return scaleFromDensity(mWidth, mDensity, canvas.getDensity());
    }

    public int getScaledHeight(Canvas canvas) {
        return scaleFromDensity(mHeight, mDensity, canvas.getDensity());
    }

    public int getScaledWidth(DisplayMetrics metrics) {
        return scaleFromDensity(mWidth, mDensity, metrics.densityDpi);
    }

    public int getScaledHeight(DisplayMetrics metrics) {
        return scaleFromDensity(mHeight, mDensity, metrics.densityDpi);
    }

    public int getScaledWidth(int targetDensity) {
        return scaleFromDensity(mWidth, mDensity, targetDensity);
    }

    public int getScaledHeight(int targetDensity) {
        return scaleFromDensity(mHeight, mDensity, targetDensity);
    }

    static int scaleFromDensity(int size, int sdensity, int tdensity) {
        if (sdensity == DENSITY_NONE || tdensity == DENSITY_NONE || sdensity == tdensity) return size;
        return ((size * tdensity) + (sdensity >> 1)) / sdensity;
    }

    public final int getRowBytes() {
        return mWidth * pixelBytes(mConfig);
    }

    public final int getByteCount() {
        return getRowBytes() * mHeight;
    }

    public final int getAllocationByteCount() {
        return mAllocationBytes;
    }

    public int getGenerationId() {
        return (int) nativeGeneration(mNativePtr);
    }

    public byte[] getNinePatchChunk() {
        return mNinePatchChunk;
    }

    public void prepareToDraw() {}

    public boolean sameAs(Bitmap other) {
        if (this == other) return true;
        if (other == null || mWidth != other.mWidth || mHeight != other.mHeight || mConfig != other.mConfig) return false;
        int[] a = new int[mWidth * mHeight];
        int[] b = new int[mWidth * mHeight];
        read(a, 0, mWidth, 0, 0, mWidth, mHeight);
        other.read(b, 0, mWidth, 0, 0, mWidth, mHeight);
        return java.util.Arrays.equals(a, b);
    }

    // --- pixels ----------------------------------------------------------------------------

    private void checkPixelAccess(int x, int y) {
        if (x < 0 || x >= mWidth) throw new IllegalArgumentException("x must be >= 0 and < bitmap.width()");
        if (y < 0 || y >= mHeight) throw new IllegalArgumentException("y must be >= 0 and < bitmap.height()");
    }

    private void checkPixelsAccess(int x, int y, int width, int height, int offset, int stride, int[] pixels) {
        if (x < 0 || y < 0 || width < 0 || height < 0 || x + width > mWidth || y + height > mHeight) {
            throw new IllegalArgumentException("x + width must be <= bitmap.width() and y + height <= height()");
        }
        if (Math.abs(stride) < width) throw new IllegalArgumentException("abs(stride) must be >= width");
        if (width == 0 || height == 0) return;
        int lastScanline = offset + (height - 1) * stride;
        if (offset < 0 || offset + width > pixels.length || lastScanline < 0 || lastScanline + width > pixels.length) {
            throw new ArrayIndexOutOfBoundsException();
        }
    }

    public int getPixel(int x, int y) {
        checkRecycled("Can't call getPixel() on a recycled bitmap");
        checkHardware("unable to getPixel(), pixel access is not supported on Config#HARDWARE bitmaps");
        checkPixelAccess(x, y);
        int[] out = new int[1];
        nativeGetPixels(mNativePtr, out, 0, 1, x, y, 1, 1);
        asConfig(out, 0, 1, 1, 1);
        return out[0];
    }

    /** Leaves of the host's colours what the Config can hold: ALPHA_8 has none, RGB_565 fewer. */
    private void asConfig(int[] pixels, int offset, int stride, int width, int height) {
        if (mConfig != Config.ALPHA_8 && mConfig != Config.RGB_565) return;
        for (int y = 0; y < height; y++) {
            for (int i = offset + y * stride, end = i + width; i < end; i++) {
                final int p = pixels[i];
                pixels[i] = mConfig == Config.ALPHA_8 ? p & 0xff000000
                        : 0xff000000 | p & 0xf8fcf8 | p >> 5 & 0x070007 | p >> 6 & 0x000300;
            }
        }
    }

    public void getPixels(int[] pixels, int offset, int stride, int x, int y, int width, int height) {
        checkRecycled("Can't call getPixels() on a recycled bitmap");
        checkHardware("unable to getPixels(), pixel access is not supported on Config#HARDWARE bitmaps");
        if (width == 0 || height == 0) return;
        checkPixelsAccess(x, y, width, height, offset, stride, pixels);
        read(pixels, offset, stride, x, y, width, height);
    }

    private void read(int[] pixels, int offset, int stride, int x, int y, int width, int height) {
        nativeGetPixels(mNativePtr, pixels, offset, stride, x, y, width, height);
        asConfig(pixels, offset, stride, width, height);
    }

    public void setPixel(int x, int y, int color) {
        checkRecycled("Can't call setPixel() on a recycled bitmap");
        if (!mMutable) throw new IllegalStateException();
        checkPixelAccess(x, y);
        nativeSetPixels(mNativePtr, new int[] {color}, 0, 1, x, y, 1, 1);
    }

    public void setPixels(int[] pixels, int offset, int stride, int x, int y, int width, int height) {
        checkRecycled("Can't call setPixels() on a recycled bitmap");
        if (!mMutable) throw new IllegalStateException();
        if (width == 0 || height == 0) return;
        checkPixelsAccess(x, y, width, height, offset, stride, pixels);
        nativeSetPixels(mNativePtr, pixels, offset, stride, x, y, width, height);
    }

    public void eraseColor(int c) {
        checkRecycled("Can't erase a recycled bitmap");
        if (!mMutable) throw new IllegalStateException("cannot erase immutable bitmaps");
        nativeErase(mNativePtr, c);
    }

    public boolean compress(CompressFormat format, int quality, OutputStream stream) {
        checkRecycled("Can't compress a recycled bitmap");
        if (stream == null) throw new NullPointerException();
        if (quality < 0 || quality > 100) throw new IllegalArgumentException("quality must be 0..100");
        if (mConfig == Config.ALPHA_8) return false;  // as on Android: no format has only an alpha
        // WebP encoding is not available from WIC: PNG keeps the data lossless.
        int host = format == CompressFormat.JPEG ? 0 : 1;
        byte[] data = nativeCompress(mNativePtr, host, quality);
        if (data == null) return false;
        try {
            stream.write(data);
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    // --- in a Parcel -------------------------------------------------------------------------

    public static final Parcelable.Creator<Bitmap> CREATOR = new Parcelable.Creator<Bitmap>() {
        public Bitmap createFromParcel(Parcel p) {
            final boolean mutable = p.readBoolean(), alpha = p.readBoolean();
            final Config config = Config.valueOf(p.readString());
            final int width = p.readInt(), height = p.readInt(), density = p.readInt();
            final Bitmap b = createBitmap(width, height, config, alpha);
            b.copyPixelsFromBuffer(java.nio.ByteBuffer.wrap(p.readBlob()));
            b.mMutable = mutable;
            b.mDensity = density;
            return b;
        }

        public Bitmap[] newArray(int size) {
            return new Bitmap[size];
        }
    };

    public int describeContents() {
        return 0;
    }

    /** With its pixels, so that later changes stay out of the parcel. Of a HARDWARE bitmap comes an ARGB_8888 one. */
    public void writeToParcel(Parcel p, int flags) {
        checkRecycled("Can't parcel a recycled bitmap");
        final java.nio.ByteBuffer pixels = java.nio.ByteBuffer.allocate(getByteCount());
        copyTo(pixels);
        p.writeBoolean(mMutable);
        p.writeBoolean(hasAlpha());
        p.writeString((mConfig == Config.HARDWARE ? Config.ARGB_8888 : mConfig).name());
        p.writeInt(mWidth);
        p.writeInt(mHeight);
        p.writeInt(mDensity);
        p.writeBlob(pixels.array());
    }

    @Override
    public String toString() {
        return "Bitmap{" + mWidth + "x" + mHeight + " " + mConfig + "}";
    }

    static native long nativeCreate(int width, int height, boolean hasAlpha);

    static native long nativeCopy(long src, int x, int y, int width, int height, int dstWidth, int dstHeight,
            boolean filter);

    static native void nativeFree(long nativePtr);

    /** Another size, with new pixels, or only another alpha. */
    static native void nativeReconfigure(long ptr, int width, int height, boolean hasAlpha);

    /** Size, pixels and alpha of the other one, which is freed. */
    static native void nativeTake(long ptr, long other);

    /** The bytes that Android has in memory, row by row without padding; format as in mPixelFormat. */
    static native void nativeReadPixels(long ptr, byte[] out, int format);

    static native void nativeWritePixels(long ptr, byte[] in, int format);

    /** The same in one pass with a direct buffer or an array, from byte `start` of it; false if it was not done. */
    static native boolean nativeCopyPixels(long ptr, int width, int height, int format, Object memory, boolean array,
            long start, boolean toBitmap);

    /** A new ARGB_8888 bitmap of a part of this one: its alpha in one colour, or its pixels with that alpha; then filtered. */
    static native long nativeFiltered(long ptr, int x, int y, int width, int height, boolean mask, int color, int[] filter);

    /** Hidden: the host's handle, for Surface.unlockCanvasAndPost. */
    public long getNativeInstance() {
        return mNativePtr;
    }

    static native void nativeGetPixels(long ptr, int[] pixels, int offset, int stride, int x, int y, int width,
            int height);

    static native void nativeSetPixels(long ptr, int[] pixels, int offset, int stride, int x, int y, int width,
            int height);

    static native void nativeErase(long ptr, int color);

    /** Fills all of it with a SweepGradient, whose centre is where the first six of `matrix` lead to 0, 0. */
    static native void nativeSweep(long ptr, float[] matrix, int[] colors, float[] positions);

    static native boolean nativeHasAlpha(long ptr);

    static native void nativeSetHasAlpha(long ptr, boolean hasAlpha);

    static native long nativeGeneration(long ptr);

    static native byte[] nativeCompress(long ptr, int format, int quality);
}
