package axrb.test.glview;

import android.graphics.Bitmap;
import android.opengl.GLES20;
import android.opengl.GLUtils;
import java.nio.ByteBuffer;
import java.nio.FloatBuffer;
import java.util.Random;

/**
 * Bitmaps of every kind as textures of every format, drawn pixel by pixel into another texture and read back. The result
 * is a digest: it is the same whichever way the runtime copies the bitmap (AXRB_DIRECT_QUICK_PIXELS).
 */
final class BitmapTextures {
    private static final int SIDE = 64;

    private BitmapTextures() {}

    private static Bitmap bitmap(Random random, int i) {
        final Bitmap.Config[] configs = {Bitmap.Config.ARGB_8888, Bitmap.Config.ARGB_8888, Bitmap.Config.RGB_565,
                Bitmap.Config.ALPHA_8, Bitmap.Config.ARGB_4444};
        final int width = i == 0 ? 1 : 1 + random.nextInt(SIDE), height = i == 1 ? 1 : 1 + random.nextInt(SIDE);
        final Bitmap b = Bitmap.createBitmap(width, height, configs[i % configs.length]);
        final int[] pixels = new int[width * height];
        for (int p = 0; p < pixels.length; p++) pixels[p] = random.nextInt() | (i % 3 == 0 ? 0xff000000 : 0);
        b.setPixels(pixels, 0, width, 0, 0, width, height);
        if (i % 4 == 1) b.setPremultiplied(false);
        if (i % 7 == 3) b.setHasAlpha(false);
        return b;
    }

    static int texture(int unit) {
        final int[] name = new int[1];
        GLES20.glGenTextures(1, name, 0);
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0 + unit);
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, name[0]);
        for (int filter : new int[] {GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_TEXTURE_MAG_FILTER}) {
            GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, filter, GLES20.GL_NEAREST);
        }
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE);
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE);
        return name[0];
    }

    static void draw(int texture, int width, int height, ByteBuffer read) {
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, texture);
        GLES20.glViewport(0, 0, Math.min(width, SIDE), Math.min(height, SIDE));
        GLES20.glClearColor(0, 0, 0, 0);
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);
        read.clear();
        GLES20.glReadPixels(0, 0, SIDE, SIDE, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, read);
    }

    /** How many channels are not those of getPixel, multiplied by alpha if the bitmap's are. */
    private static int wrong(Bitmap b, ByteBuffer read) {
        final boolean multiplied = b.hasAlpha() && b.isPremultiplied();
        final int width = b.getWidth();
        int wrong = 0;
        for (int p = 0; p < width * b.getHeight(); p++) {
            final int c = b.getPixel(p % width, p / width), a = c >>> 24, at = 4 * (p / width * SIDE + p % width);
            for (int channel = 0; channel < 3; channel++) {
                final int v = c >> 16 - 8 * channel & 255;
                if ((read.get(at + channel) & 255) != (multiplied ? (v * a + 127) / 255 : v)) wrong++;
            }
            if ((read.get(at + 3) & 255) != a) wrong++;
        }
        return wrong;
    }

    /** Lets draw() show the texture of unit 1 in another one: that program, texture and framebuffer. */
    static int[] target() {
        final int program = GLES20.glCreateProgram();
        GLES20.glAttachShader(program, MainActivity.Turning.shader(GLES20.GL_VERTEX_SHADER, "attribute vec2 corner; varying vec2 at;"
                + "void main() { at = corner * 0.5 + 0.5; gl_Position = vec4(corner, 0.0, 1.0); }"));
        GLES20.glAttachShader(program, MainActivity.Turning.shader(GLES20.GL_FRAGMENT_SHADER, "precision highp float; varying vec2 at;"
                + "uniform sampler2D image; void main() { gl_FragColor = texture2D(image, at); }"));
        GLES20.glLinkProgram(program);
        GLES20.glUseProgram(program);
        GLES20.glUniform1i(GLES20.glGetUniformLocation(program, "image"), 1);
        final int corner = GLES20.glGetAttribLocation(program, "corner");
        final FloatBuffer corners = MainActivity.floats(-1, -1, 1, -1, -1, 1, 1, 1);
        GLES20.glEnableVertexAttribArray(corner);
        GLES20.glVertexAttribPointer(corner, 2, GLES20.GL_FLOAT, false, 0, corners);
        final int shown = texture(0);
        GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGBA, SIDE, SIDE, 0, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, null);
        final int[] frame = new int[1];
        GLES20.glGenFramebuffers(1, frame, 0);
        GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, frame[0]);
        GLES20.glFramebufferTexture2D(GLES20.GL_FRAMEBUFFER, GLES20.GL_COLOR_ATTACHMENT0, GLES20.GL_TEXTURE_2D, shown, 0);
        return new int[] {program, shown, frame[0]};
    }

    static void delete(int[] target) {
        GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, 0);
        GLES20.glDeleteFramebuffers(1, target, 2);
        GLES20.glDeleteTextures(1, target, 1);
        GLES20.glDeleteProgram(target[0]);
    }

    /** With a context of OpenGL ES 2 that is current. "digest/GL error/wrong unpack alignments/wrong pixels". */
    static String result() {
        final int[] target = target();
        final Random random = new Random(11);
        final ByteBuffer read = ByteBuffer.allocateDirect(4 * SIDE * SIDE);
        final int[] value = new int[1];
        long digest = 0;
        int alignments = 0, wrong = 0;
        // Ten at a time before any is drawn: a later one must not change what an earlier one shows.
        final Bitmap[] bitmaps = new Bitmap[10];
        final int[] textures = new int[10];
        for (int i = 0; i < 140; i++) {
            final int kind = i % 10, alignment = 1 << i % 4;
            final Bitmap b = bitmaps[kind] = bitmap(random, i);
            textures[kind] = texture(1);
            GLES20.glPixelStorei(GLES20.GL_UNPACK_ALIGNMENT, alignment);
            if (kind >= 7) {  // into the corner of a larger one
                final int width = b.getWidth() + 3, height = b.getHeight() + 2;
                final int format = GLUtils.getInternalFormat(b), type = GLUtils.getType(b);
                GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, format, width, height, 0, format, type,
                        ByteBuffer.allocateDirect(4 * (width + 7) * height));
                GLUtils.texSubImage2D(GLES20.GL_TEXTURE_2D, 0, 3, 2, b);
            } else if (kind >= 4 && GLUtils.getInternalFormat(b) == GLES20.GL_RGBA) {
                GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGB, b, 0);
            } else {
                GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, b, 0);
            }
            GLES20.glGetIntegerv(GLES20.GL_UNPACK_ALIGNMENT, value, 0);
            if (value[0] != alignment) alignments++;
            for (int k = 0; kind == 9 && k < 10; k++) {
                draw(textures[k], bitmaps[k].getWidth() + (k >= 7 ? 3 : 0), bitmaps[k].getHeight() + (k >= 7 ? 2 : 0), read);
                for (int at = 0; at < read.capacity(); at++) digest = digest * 1000003 + read.get(at);
                if (k < 4 && GLUtils.getInternalFormat(bitmaps[k]) == GLES20.GL_RGBA) wrong += wrong(bitmaps[k], read);
                bitmaps[k].recycle();
            }
            if (kind == 9) GLES20.glDeleteTextures(10, textures, 0);
        }
        // Large ones, which drivers may take in another way.
        for (int i = 0; i < 6; i++) {
            textures[i] = texture(1);
            final Bitmap b = Bitmap.createBitmap(1500, 1100, Bitmap.Config.ARGB_8888);
            b.eraseColor(0xff000000 | 0x123456 * (i + 1));
            GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, b, 0);
            b.recycle();
        }
        for (int i = 0; i < 6; i++) {
            draw(textures[i], SIDE, SIDE, read);
            for (int at = 0; at < SIDE * SIDE; at++) {
                if (read.getInt(4 * at) != (0x123456 * (i + 1) << 8 | 255)) wrong++;
            }
        }
        GLES20.glDeleteTextures(6, textures, 0);
        final int error = GLES20.glGetError();
        delete(target);
        return Long.toHexString(digest) + "/" + error + "/" + alignments + "/" + wrong;
    }
}
