package android.opengl;

import android.graphics.Bitmap;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** Bitmaps as textures. */
public final class GLUtils {
    private GLUtils() {}

    private static Bitmap checked(Bitmap bitmap) {
        if (bitmap == null) throw new NullPointerException("called with a null bitmap");
        if (bitmap.isRecycled()) throw new IllegalArgumentException("bitmap is recycled");
        return bitmap;
    }

    public static int getInternalFormat(Bitmap bitmap) {
        switch (checked(bitmap).getConfig()) {
            case ALPHA_8:
                return GLES20.GL_ALPHA;
            case RGB_565:
                return GLES20.GL_RGB;
            case ARGB_4444:
            case ARGB_8888:
                return GLES20.GL_RGBA;
            case RGBA_F16:
                return GLES30.GL_RGBA16F;
            default:
                throw new IllegalArgumentException("Unknown internalformat");
        }
    }

    public static int getType(Bitmap bitmap) {
        switch (checked(bitmap).getConfig()) {
            case RGB_565:
                return GLES20.GL_UNSIGNED_SHORT_5_6_5;
            case ALPHA_8:
            case ARGB_4444:
            case ARGB_8888:
                return GLES20.GL_UNSIGNED_BYTE;
            case RGBA_F16:
                return GLES30.GL_HALF_FLOAT;
            default:
                throw new IllegalArgumentException("Unknown type");
        }
    }

    /** RGBA_F16 goes with its own formats and no others, as on Android; the other configs are converted to what is asked for. */
    private static void checkFormat(Bitmap bitmap, int internalformat, int type) {
        final boolean floats = bitmap.getConfig() == Bitmap.Config.RGBA_F16;
        if (floats != (type == GLES30.GL_HALF_FLOAT) || floats && internalformat != GLES30.GL_RGBA16F) {
            throw new IllegalArgumentException("invalid Bitmap format");
        }
    }

    /** What pixels() gives, in memory for nativeDone(). Null if it has to be done here. */
    private static native ByteBuffer nativePixels(long bitmap, int width, int height, int size, boolean premultiplied);

    /** Takes that memory back; any other buffer is left alone. */
    private static native void nativeDone(ByteBuffer pixels);

    /** The rows in the format's layout, bottom of the buffer last. */
    private static ByteBuffer pixels(Bitmap bitmap, int format, int type) {
        final int width = bitmap.getWidth(), height = bitmap.getHeight();
        if (type == GLES30.GL_HALF_FLOAT) {
            final ByteBuffer floats = ByteBuffer.allocateDirect(bitmap.getByteCount()).order(ByteOrder.nativeOrder());
            bitmap.copyPixelsToBuffer(floats);
            floats.flip();
            return floats;
        }
        final boolean packed = type == GLES20.GL_UNSIGNED_SHORT_5_6_5;
        final int size = packed ? 2 : format == GLES20.GL_ALPHA ? 1 : format == GLES20.GL_RGB ? 3 : 4;
        final ByteBuffer quick = nativePixels(bitmap.getNativeInstance(), width, height, size, bitmap.isPremultiplied());
        if (quick != null) return quick;
        final int[] argb = new int[width * height];
        // Textures have premultiplied colours, as Android's bitmaps do in memory.
        bitmap.getPixels(argb, 0, width, 0, 0, width, height);
        final ByteBuffer out = ByteBuffer.allocateDirect(width * height * size).order(ByteOrder.nativeOrder());
        final boolean opaque = !bitmap.hasAlpha() || !bitmap.isPremultiplied();
        for (int p : argb) {
            final int a = p >>> 24;
            int r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
            if (size == 1) {
                out.put((byte) a);
                continue;
            }
            if (packed) {
                out.putShort((short) (r >> 3 << 11 | g >> 2 << 5 | b >> 3));
                continue;
            }
            if (!opaque && a != 255) {
                r = (r * a + 127) / 255;
                g = (g * a + 127) / 255;
                b = (b * a + 127) / 255;
            }
            out.put((byte) r).put((byte) g).put((byte) b);
            if (size == 4) out.put((byte) a);
        }
        out.flip();
        return out;
    }

    private static int format(int internalformat) {
        switch (internalformat) {
            case GLES30.GL_RGBA8:
            case GLES30.GL_SRGB8_ALPHA8:
            case GLES30.GL_RGBA16F:
                return GLES20.GL_RGBA;
            case GLES30.GL_RGB8:
            case GLES30.GL_SRGB8:
            case GLES20.GL_RGB565:
                return GLES20.GL_RGB;
            default:
                return internalformat;
        }
    }

    public static void texImage2D(int target, int level, int internalformat, Bitmap bitmap, int border) {
        texImage2D(target, level, internalformat, bitmap, getType(bitmap), border);
    }

    public static void texImage2D(int target, int level, int internalformat, Bitmap bitmap, int type, int border) {
        checkFormat(checked(bitmap), internalformat, type);
        final int format = format(internalformat);
        final int[] alignment = new int[1];
        GLES20.glGetIntegerv(GLES20.GL_UNPACK_ALIGNMENT, alignment, 0);
        GLES20.glPixelStorei(GLES20.GL_UNPACK_ALIGNMENT, 1);
        final ByteBuffer pixels = pixels(bitmap, format, type);
        GLES20.glTexImage2D(target, level, internalformat, bitmap.getWidth(), bitmap.getHeight(), border, format, type,
                pixels);
        nativeDone(pixels);
        GLES20.glPixelStorei(GLES20.GL_UNPACK_ALIGNMENT, alignment[0]);
    }

    public static void texImage2D(int target, int level, Bitmap bitmap, int border) {
        texImage2D(target, level, getInternalFormat(bitmap), bitmap, getType(bitmap), border);
    }

    public static void texSubImage2D(int target, int level, int xoffset, int yoffset, Bitmap bitmap) {
        texSubImage2D(target, level, xoffset, yoffset, bitmap, format(getInternalFormat(bitmap)), getType(bitmap));
    }

    public static void texSubImage2D(int target, int level, int xoffset, int yoffset, Bitmap bitmap, int format, int type) {
        checkFormat(checked(bitmap), GLES30.GL_RGBA16F, type);
        final int[] alignment = new int[1];
        GLES20.glGetIntegerv(GLES20.GL_UNPACK_ALIGNMENT, alignment, 0);
        GLES20.glPixelStorei(GLES20.GL_UNPACK_ALIGNMENT, 1);
        final ByteBuffer pixels = pixels(bitmap, format, type);
        GLES20.glTexSubImage2D(target, level, xoffset, yoffset, bitmap.getWidth(), bitmap.getHeight(), format, type,
                pixels);
        nativeDone(pixels);
        GLES20.glPixelStorei(GLES20.GL_UNPACK_ALIGNMENT, alignment[0]);
    }

    public static String getEGLErrorString(int error) {
        switch (error) {
            case EGL14.EGL_SUCCESS:
                return "EGL_SUCCESS";
            case EGL14.EGL_NOT_INITIALIZED:
                return "EGL_NOT_INITIALIZED";
            case EGL14.EGL_BAD_ACCESS:
                return "EGL_BAD_ACCESS";
            case EGL14.EGL_BAD_ALLOC:
                return "EGL_BAD_ALLOC";
            case EGL14.EGL_BAD_ATTRIBUTE:
                return "EGL_BAD_ATTRIBUTE";
            case EGL14.EGL_BAD_CONFIG:
                return "EGL_BAD_CONFIG";
            case EGL14.EGL_BAD_CONTEXT:
                return "EGL_BAD_CONTEXT";
            case EGL14.EGL_BAD_CURRENT_SURFACE:
                return "EGL_BAD_CURRENT_SURFACE";
            case EGL14.EGL_BAD_DISPLAY:
                return "EGL_BAD_DISPLAY";
            case EGL14.EGL_BAD_MATCH:
                return "EGL_BAD_MATCH";
            case EGL14.EGL_BAD_NATIVE_PIXMAP:
                return "EGL_BAD_NATIVE_PIXMAP";
            case EGL14.EGL_BAD_NATIVE_WINDOW:
                return "EGL_BAD_NATIVE_WINDOW";
            case EGL14.EGL_BAD_PARAMETER:
                return "EGL_BAD_PARAMETER";
            case EGL14.EGL_BAD_SURFACE:
                return "EGL_BAD_SURFACE";
            case EGL14.EGL_CONTEXT_LOST:
                return "EGL_CONTEXT_LOST";
            default:
                return "0x" + Integer.toHexString(error);
        }
    }
}
