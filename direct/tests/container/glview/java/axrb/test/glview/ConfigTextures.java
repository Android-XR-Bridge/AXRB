package axrb.test.glview;

import android.graphics.Bitmap;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLExt;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.opengl.GLES30;
import android.opengl.GLUtils;
import java.nio.ByteBuffer;

/** A bitmap of every Bitmap.Config as a texture, with the formats that AOSP's core/jni/android/opengl/util.cpp gives it. */
final class ConfigTextures {
    private static final int SIDE = 64;

    private ConfigTextures() {}

    /** The formats and the first pixel shown, for each config; and what an ill-matched call does. */
    static String result(EGLDisplay display) {
        final EGLConfig[] configs = new EGLConfig[1];
        EGL14.eglChooseConfig(display, new int[] {EGL14.EGL_RED_SIZE, 8, EGL14.EGL_RENDERABLE_TYPE, EGLExt.EGL_OPENGL_ES3_BIT_KHR,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE}, 0, configs, 0, 1, new int[1], 0);
        final EGLContext context = EGL14.eglCreateContext(display, configs[0], EGL14.EGL_NO_CONTEXT,
                new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE}, 0);
        final EGLSurface surface = EGL14.eglCreatePbufferSurface(display, configs[0],
                new int[] {EGL14.EGL_WIDTH, 16, EGL14.EGL_HEIGHT, 16, EGL14.EGL_NONE}, 0);
        EGL14.eglMakeCurrent(display, surface, surface, context);
        final int[] target = BitmapTextures.target();
        final ByteBuffer read = ByteBuffer.allocateDirect(4 * SIDE * SIDE);
        final StringBuilder result = new StringBuilder();
        for (Bitmap.Config config : new Bitmap.Config[] {Bitmap.Config.ALPHA_8, Bitmap.Config.RGB_565, Bitmap.Config.ARGB_4444,
                Bitmap.Config.ARGB_8888, Bitmap.Config.RGBA_F16}) {
            final Bitmap b = Bitmap.createBitmap(5, 7, config);
            b.eraseColor(config == Bitmap.Config.RGB_565 ? 0xff800000 : 0x80ff0000);
            result.append(config).append(':');
            try {
                final int format = GLUtils.getInternalFormat(b);
                result.append(Integer.toHexString(format)).append(',').append(Integer.toHexString(GLUtils.getType(b)));
                final int texture = BitmapTextures.texture(1);
                GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, b, 0);
                b.setPixel(4, 6, 0xffffffff);
                GLUtils.texSubImage2D(GLES20.GL_TEXTURE_2D, 0, 0, 0, b);
                BitmapTextures.draw(texture, 5, 7, read);
                result.append(',').append(Integer.toHexString(read.getInt(4 * SIDE + 4)));
                result.append(',').append(Integer.toHexString(read.getInt(4 * (6 * SIDE + 4))));
                GLES20.glDeleteTextures(1, new int[] {texture}, 0);
                if (config == Bitmap.Config.RGBA_F16) GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGBA, b, 0);
                if (config == Bitmap.Config.ARGB_8888) {
                    GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, GLES30.GL_RGBA16F, b, GLES30.GL_HALF_FLOAT, 0);
                }
            } catch (IllegalArgumentException e) {
                result.append(',').append(e.getMessage());
            }
            result.append(' ');
        }
        BitmapTextures.delete(target);
        result.append(GLES20.glGetError());
        EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(display, surface);
        EGL14.eglDestroyContext(display, context);
        return result.toString();
    }
}
