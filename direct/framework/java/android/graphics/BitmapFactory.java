package android.graphics;

import android.content.res.AssetManager;
import android.content.res.Resources;
import android.util.DisplayMetrics;
import android.util.Log;
import android.util.TypedValue;
import java.io.ByteArrayOutputStream;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * Decodes images with the host's codecs (WIC: PNG, JPEG, GIF, BMP, ICO, TIFF,
 * and WebP where the Windows codec is installed), applying resource density
 * scaling like Android.
 */
public class BitmapFactory {
    public static class Options {
        public Bitmap inBitmap;
        public boolean inMutable;
        public boolean inJustDecodeBounds;
        public int inSampleSize;
        public Bitmap.Config inPreferredConfig = Bitmap.Config.ARGB_8888;
        public boolean inPremultiplied = true;
        public boolean inDither;
        public int inDensity;
        public int inTargetDensity;
        public int inScreenDensity;
        public boolean inScaled = true;
        public boolean inPurgeable;
        public boolean inInputShareable;
        public boolean inPreferQualityOverSpeed;
        public int outWidth;
        public int outHeight;
        public String outMimeType;
        public Bitmap.Config outConfig;
        public byte[] inTempStorage;
        public boolean mCancel;

        public void requestCancelDecode() {
            mCancel = true;
        }

        static void validate(Options opts) {
            if (opts == null) return;
            if (opts.inBitmap != null) {
                if (opts.inBitmap.getConfig() == Bitmap.Config.HARDWARE) {
                    throw new IllegalArgumentException("Bitmaps with Config.HARDWARE are always immutable");
                }
                if (opts.inBitmap.isRecycled()) throw new IllegalArgumentException("Cannot reuse a recycled Bitmap");
            }
            if (opts.inMutable && opts.inPreferredConfig == Bitmap.Config.HARDWARE) {
                throw new IllegalArgumentException("Bitmaps with Config.HARDWARE cannot be decoded into - they are immutable");
            }
        }
    }

    public static Bitmap decodeResource(Resources res, int id, Options opts) {
        Options.validate(opts);
        TypedValue value = new TypedValue();
        try (InputStream is = res.openRawResource(id, value)) {
            return decodeResourceStream(res, value, is, null, opts);
        } catch (IOException e) {
            return null;
        } catch (Resources.NotFoundException e) {
            return null;
        }
    }

    public static Bitmap decodeResource(Resources res, int id) {
        return decodeResource(res, id, null);
    }

    public static Bitmap decodeResourceStream(Resources res, TypedValue value, InputStream is, Rect pad, Options opts) {
        Options.validate(opts);
        if (opts == null) opts = new Options();
        if (opts.inDensity == 0 && value != null) {
            final int density = value.density;
            if (density == TypedValue.DENSITY_DEFAULT) {
                opts.inDensity = DisplayMetrics.DENSITY_DEFAULT;
            } else if (density != TypedValue.DENSITY_NONE) {
                opts.inDensity = density;
            }
        }
        if (opts.inTargetDensity == 0 && res != null) opts.inTargetDensity = res.getDisplayMetrics().densityDpi;
        return decodeStream(is, pad, opts);
    }

    public static Bitmap decodeByteArray(byte[] data, int offset, int length, Options opts) {
        if ((offset | length) < 0 || data.length < offset + length) throw new ArrayIndexOutOfBoundsException();
        return decode(data, offset, length, null, opts);
    }

    public static Bitmap decodeByteArray(byte[] data, int offset, int length) {
        return decodeByteArray(data, offset, length, null);
    }

    public static Bitmap decodeStream(InputStream is, Rect outPadding, Options opts) {
        if (is == null) return null;
        byte[] data;
        try {
            data = readAll(is);
        } catch (IOException e) {
            data = new byte[0];  // no image
        }
        return decode(data, 0, data.length, outPadding, opts);
    }

    public static Bitmap decodeStream(InputStream is) {
        return decodeStream(is, null, null);
    }

    public static Bitmap decodeFile(String pathName, Options opts) {
        Options.validate(opts);
        try (FileInputStream in = new FileInputStream(pathName)) {
            return decodeStream(in, null, opts);
        } catch (Exception e) {  // as on Android, also what inBitmap is too small for
            Log.e("BitmapFactory", "Unable to decode file: " + e);
            return null;
        }
    }

    public static Bitmap decodeFile(String pathName) {
        return decodeFile(pathName, null);
    }

    /** From the descriptor's position, which is the same afterwards. */
    public static Bitmap decodeFileDescriptor(FileDescriptor fd, Rect outPadding, Options opts) {
        final FileInputStream in = new FileInputStream(fd);  // not closed, as that would close the descriptor
        long start = -1;
        try {
            start = in.getChannel().position();
        } catch (IOException e) {
            // a pipe
        }
        try {
            return decodeStream(in, outPadding, opts);
        } finally {
            try {
                if (start >= 0) in.getChannel().position(start);
            } catch (IOException e) {
                Log.w("BitmapFactory", "the descriptor's position is lost", e);
            }
        }
    }

    public static Bitmap decodeFileDescriptor(FileDescriptor fd) {
        return decodeFileDescriptor(fd, null, null);
    }

    static byte[] readAll(InputStream is) throws IOException {
        if (is instanceof AssetManager.AssetInputStream) {
            byte[] data = new byte[is.available()];
            int n = 0;
            while (n < data.length) {
                int r = is.read(data, n, data.length - n);
                if (r < 0) break;
                n += r;
            }
            return data;
        }
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        int r;
        while ((r = is.read(buf)) > 0) out.write(buf, 0, r);
        return out.toByteArray();
    }

    private static String mimeType(byte[] d, int off, int len) {
        if (len >= 8 && (d[off] & 0xff) == 0x89 && d[off + 1] == 'P' && d[off + 2] == 'N' && d[off + 3] == 'G') {
            return "image/png";
        }
        if (len >= 3 && (d[off] & 0xff) == 0xFF && (d[off + 1] & 0xff) == 0xD8) return "image/jpeg";
        if (len >= 6 && d[off] == 'G' && d[off + 1] == 'I' && d[off + 2] == 'F') return "image/gif";
        if (len >= 2 && d[off] == 'B' && d[off + 1] == 'M') return "image/bmp";
        if (len >= 12 && d[off] == 'R' && d[off + 1] == 'I' && d[off + 2] == 'F' && d[off + 3] == 'F'
                && d[off + 8] == 'W' && d[off + 9] == 'E' && d[off + 10] == 'B' && d[off + 11] == 'P') {
            return "image/webp";
        }
        return null;
    }

    /** Whether the image's format, not its pixels, says that nothing is transparent. */
    private static boolean opaque(byte[] d, int off, int len, String type) {
        if ("image/jpeg".equals(type)) return true;
        if ("image/bmp".equals(type)) return len > 28 && d[off + 28] != 32;
        if ("image/webp".equals(type)) {
            if (len <= 24) return false;
            final char kind = (char) d[off + 15];  // "VP8 ", "VP8L" or "VP8X"
            return kind == ' ' || kind == 'L' && (d[off + 24] & 0x10) == 0 || kind == 'X' && (d[off + 20] & 0x10) == 0;
        }
        if (!"image/png".equals(type) || len <= 25 || (d[off + 25] & 4) != 0) return false;
        for (long at = 8; at + 8 <= len;) {
            final int i = off + (int) at;
            if (d[i + 4] == 't' && d[i + 5] == 'R' && d[i + 6] == 'N' && d[i + 7] == 'S') return false;
            if (d[i + 4] == 'I' && d[i + 5] == 'D' && d[i + 6] == 'A' && d[i + 7] == 'T') break;
            at += 12 + ((d[i] & 255L) << 24 | (d[i + 1] & 255) << 16 | (d[i + 2] & 255) << 8 | d[i + 3] & 255);
        }
        return true;
    }

    /** What the image becomes, as SkAndroidCodec::computeOutputColorType has it: inPreferredConfig is only a wish. */
    private static Bitmap.Config config(Options opts, boolean opaque, boolean ninePatch) {
        if (opts.inPreferredConfig == Bitmap.Config.RGB_565 && opaque && !ninePatch
                || opts.inPreferredConfig == Bitmap.Config.RGBA_F16 || opts.inPreferredConfig == Bitmap.Config.HARDWARE) {
            return opts.inPreferredConfig;
        }
        return Bitmap.Config.ARGB_8888;
    }

    private static Bitmap decode(byte[] data, int offset, int length, Rect outPadding, Options opts) {
        Options.validate(opts);
        final Bitmap bm = decodeImage(data, offset, length, outPadding, opts);
        if (bm == null && opts != null && opts.inBitmap != null) {
            throw new IllegalArgumentException("Problem decoding into existing bitmap");
        }
        return bm;
    }

    private static Bitmap decodeImage(byte[] data, int offset, int length, Rect outPadding, Options opts) {
        int[] size = new int[2];
        if (!nativeDecodeBounds(data, offset, length, size)) {
            if (opts != null) {
                opts.outWidth = -1;
                opts.outHeight = -1;
                opts.outMimeType = null;
                opts.outConfig = null;
            }
            return null;
        }
        int width = size[0], height = size[1];
        final int decodedWidth = width, decodedHeight = height;
        int sample = opts != null && opts.inSampleSize > 1 ? Integer.highestOneBit(opts.inSampleSize) : 1;
        width = Math.max(1, width / sample);
        height = Math.max(1, height / sample);
        byte[] chunk = NinePatch.findChunk(data, offset, length);
        Bitmap.Config config = Bitmap.Config.ARGB_8888;
        if (opts != null) {
            opts.outMimeType = mimeType(data, offset, length);
            config = config(opts, opaque(data, offset, length, opts.outMimeType), chunk != null);
            opts.outConfig = config;
            opts.outWidth = width;
            opts.outHeight = height;
            if (opts.inJustDecodeBounds) return null;  // "without any accounting for scaling"
            final int density = opts.inDensity, target = opts.inTargetDensity;
            if (opts.inScaled && density != 0 && target != 0 && density != target && density != opts.inScreenDensity) {
                width = Math.max(1, (int) (width * (float) target / density + 0.5f));
                height = Math.max(1, (int) (height * (float) target / density + 0.5f));
                opts.outWidth = width;
                opts.outHeight = height;
            }
        }
        Bitmap bm = opts != null ? opts.inBitmap : null;
        if (bm != null && !bm.isMutable()) {
            Log.w("BitmapFactory", "Unable to reuse an immutable bitmap as an image decoder target.");
            bm = null;
        }
        if (bm != null) {
            if (config == Bitmap.Config.HARDWARE) config = Bitmap.Config.ARGB_8888;  // which this one cannot be
            if (!bm.fits(width, height, config)) {
                Log.w("BitmapFactory", "bitmap marked for reuse (" + bm.getAllocationByteCount() + " bytes) can't fit new bitmap ("
                        + width + "x" + height + " " + config + ")");
                return null;
            }
        }
        long ptr = nativeDecode(data, offset, length, width, height);
        if (ptr == 0) return null;
        if (chunk != null && (width != decodedWidth || height != decodedHeight)) {
            chunk = NinePatch.scaleChunk(chunk, width / (float) decodedWidth, height / (float) decodedHeight);
        }
        if (config == Bitmap.Config.RGB_565) Bitmap.nativeSetHasAlpha(ptr, false);
        if (bm != null) {
            bm.take(ptr, width, height, config);
        } else {
            bm = new Bitmap(ptr, width, height, config, opts != null && opts.inMutable);
            bm.mNinePatchChunk = chunk;
        }
        if (chunk != null && outPadding != null) NinePatch.readPadding(chunk, outPadding);
        if (opts != null) {
            bm.setPremultiplied(opts.inPremultiplied);
            setDensity(bm, opts);
        }
        return bm;
    }

    /** As BitmapFactory.setDensityFromOptions has it. */
    private static void setDensity(Bitmap bm, Options opts) {
        final int density = opts.inDensity, target = opts.inTargetDensity;
        if (density != 0) {
            final boolean scaled = target != 0 && density != opts.inScreenDensity && (opts.inScaled || bm.mNinePatchChunk != null);
            bm.setDensity(scaled ? target : density);
        } else if (opts.inBitmap != null) {
            bm.setDensity(Bitmap.sDefaultDensity());
        }
    }

    static native boolean nativeDecodeBounds(byte[] data, int offset, int length, int[] outSize);

    /** A handle to the decoded image scaled to exactly width x height, or 0. */
    static native long nativeDecode(byte[] data, int offset, int length, int width, int height);
}
