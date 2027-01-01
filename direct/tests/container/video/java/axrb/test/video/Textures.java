package axrb.test.video;

import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.graphics.SurfaceTexture;
import android.media.MediaCodec;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES11Ext;
import android.opengl.GLES20;
import android.opengl.GLES30;
import android.util.Log;
import android.view.Surface;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.Random;
import java.util.zip.CRC32;

/**
 * Two clips as external textures, in contexts whose state changes at random, one picture after the
 * other: a line of the log for the pixels of each, and one for whatever updateTexImage left different.
 */
final class Textures {
    private static final int EXTERNAL = GLES11Ext.GL_TEXTURE_EXTERNAL_OES;
    private static final int WIDTH = 320, HEIGHT = 240;

    private final AssetManager assets;
    private final Random random;
    private EGLDisplay display;
    private EGLContext context;
    private EGLSurface surface;
    private int version, program, frame, other, buffer;
    private FloatBuffer corners;  // kept: OpenGL ES reads it for every draw
    private final ByteBuffer pixels = ByteBuffer.allocateDirect(WIDTH * HEIGHT * 4);

    Textures(AssetManager assets, long seed) {
        this.assets = assets;
        random = new Random(seed);
    }

    /** A decoder, the SurfaceTexture it draws to, and the texture that is. */
    private final class Clip {
        final String file;
        MediaExtractor extractor;
        MediaCodec codec;
        SurfaceTexture texture;
        Surface producer;
        int name;
        boolean fed, ended;

        Clip(String file) {
            this.file = file;
        }

        void open() throws Exception {
            extractor = new MediaExtractor();
            try (AssetFileDescriptor fd = assets.openFd(file)) {
                extractor.setDataSource(fd.getFileDescriptor(), fd.getStartOffset(), fd.getLength());
            }
            int track = 0;
            while (!extractor.getTrackFormat(track).getString(MediaFormat.KEY_MIME).startsWith("video/")) track++;
            extractor.selectTrack(track);
            if (texture == null) {
                name = external();
                texture = new SurfaceTexture(name);
                producer = new Surface(texture);
            }
            codec = MediaCodec.createDecoderByType("video/avc");
            codec.configure(extractor.getTrackFormat(track), producer, null, 0);
            codec.start();
            fed = ended = false;
        }

        /** Decodes the next picture to the texture; false at the end. */
        boolean next() throws Exception {
            final MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            while (!ended) {
                final int in = fed ? -1 : codec.dequeueInputBuffer(0);
                if (in >= 0) {
                    final int n = extractor.readSampleData(codec.getInputBuffer(in), 0);
                    fed = n < 0;
                    codec.queueInputBuffer(in, 0, Math.max(n, 0), Math.max(0, extractor.getSampleTime()), fed ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                    extractor.advance();
                }
                final int out = codec.dequeueOutputBuffer(info, 1000);
                if (out < 0) continue;
                ended = (info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                codec.releaseOutputBuffer(out, info.size > 0);
                if (info.size > 0) return true;
            }
            return false;
        }

        void close() {
            codec.release();
            extractor.release();
        }

        void forget() {
            producer.release();
            texture.release();
            texture = null;
        }
    }

    private static int external() {
        final int[] name = new int[1];
        GLES20.glGenTextures(1, name, 0);
        GLES20.glBindTexture(EXTERNAL, name[0]);
        GLES20.glTexParameteri(EXTERNAL, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR);
        GLES20.glTexParameteri(EXTERNAL, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR);
        return name[0];
    }

    private static void shader(int program, int type, String source) {
        final int s = GLES20.glCreateShader(type);
        GLES20.glShaderSource(s, source);
        GLES20.glCompileShader(s);
        GLES20.glAttachShader(program, s);
    }

    private void open() {
        version = 2 + random.nextInt(2);
        display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        EGL14.eglInitialize(display, new int[1], 0, new int[1], 0);
        final EGLConfig[] config = new EGLConfig[1];
        EGL14.eglChooseConfig(display, new int[] {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_RED_SIZE, 8,
                EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8, EGL14.EGL_NONE}, 0, config, 0, 1, new int[1], 0);
        context = EGL14.eglCreateContext(display, config[0], EGL14.EGL_NO_CONTEXT, new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, version, EGL14.EGL_NONE}, 0);
        surface = EGL14.eglCreatePbufferSurface(display, config[0], new int[] {EGL14.EGL_WIDTH, WIDTH, EGL14.EGL_HEIGHT, HEIGHT, EGL14.EGL_NONE}, 0);
        EGL14.eglMakeCurrent(display, surface, surface, context);
        program = GLES20.glCreateProgram();
        shader(program, GLES20.GL_VERTEX_SHADER, "attribute vec4 position; uniform mat4 transform; varying vec2 uv;\n"
                + "void main() { gl_Position = position; uv = (transform * vec4(position.xy * 0.5 + 0.5, 0.0, 1.0)).xy; }");
        shader(program, GLES20.GL_FRAGMENT_SHADER, "#extension GL_OES_EGL_image_external : require\n"
                + "precision mediump float; uniform samplerExternalOES picture; varying vec2 uv;\n"
                + "void main() { gl_FragColor = texture2D(picture, uv); }");
        GLES20.glLinkProgram(program);
        GLES20.glUseProgram(program);
        corners = ByteBuffer.allocateDirect(32).order(ByteOrder.nativeOrder()).asFloatBuffer();
        corners.put(new float[] {-1, -1, 1, -1, -1, 1, 1, 1}).position(0);
        final int position = GLES20.glGetAttribLocation(program, "position");
        GLES20.glEnableVertexAttribArray(position);
        GLES20.glVertexAttribPointer(position, 2, GLES20.GL_FLOAT, false, 0, corners);
        final int[] made = new int[1];
        GLES20.glGenTextures(1, made, 0);
        other = made[0];
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, other);
        GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGBA, 64, 64, 0, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, null);
        GLES20.glGenFramebuffers(1, made, 0);
        frame = made[0];
        GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, frame);
        GLES20.glFramebufferTexture2D(GLES20.GL_FRAMEBUFFER, GLES20.GL_COLOR_ATTACHMENT0, GLES20.GL_TEXTURE_2D, other, 0);
        GLES20.glGenBuffers(1, made, 0);
        buffer = made[0];
    }

    private void close(boolean terminate) {
        EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(display, surface);
        EGL14.eglDestroyContext(display, context);
        if (terminate) EGL14.eglTerminate(display);
    }

    /** What an app may have set, and finds as it was. */
    private void change() {
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0 + random.nextInt(3));
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, random.nextBoolean() ? other : 0);
        GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, random.nextBoolean() ? frame : 0);
        if (random.nextBoolean()) GLES20.glEnable(GLES20.GL_SCISSOR_TEST);
        else GLES20.glDisable(GLES20.GL_SCISSOR_TEST);
        GLES20.glScissor(random.nextInt(9), random.nextInt(9), random.nextInt(50), random.nextInt(50));
        GLES20.glColorMask(random.nextBoolean(), random.nextBoolean(), true, random.nextBoolean());
        GLES20.glPixelStorei(GLES20.GL_PACK_ALIGNMENT, 1 << random.nextInt(4));
        GLES20.glPixelStorei(GLES20.GL_UNPACK_ALIGNMENT, 1 << random.nextInt(4));
        if (version < 3) return;
        GLES20.glBindFramebuffer(GLES30.GL_READ_FRAMEBUFFER, random.nextBoolean() ? frame : 0);
        GLES20.glPixelStorei(GLES30.GL_PACK_ROW_LENGTH, random.nextInt(3) * 400);
        GLES20.glPixelStorei(GLES30.GL_UNPACK_ROW_LENGTH, random.nextInt(3) * 400);
        GLES20.glBindBuffer(GLES30.GL_PIXEL_PACK_BUFFER, random.nextBoolean() ? buffer : 0);
        GLES20.glBindBuffer(GLES30.GL_PIXEL_UNPACK_BUFFER, random.nextBoolean() ? buffer : 0);
    }

    private String state() {
        final StringBuilder out = new StringBuilder();
        final int[] two = {GLES20.GL_ACTIVE_TEXTURE, GLES20.GL_TEXTURE_BINDING_2D, GLES11Ext.GL_TEXTURE_BINDING_EXTERNAL_OES, GLES20.GL_FRAMEBUFFER_BINDING,
                GLES20.GL_PACK_ALIGNMENT, GLES20.GL_UNPACK_ALIGNMENT, GLES20.GL_CURRENT_PROGRAM, GLES20.GL_SCISSOR_BOX, GLES20.GL_COLOR_WRITEMASK, GLES20.GL_SCISSOR_TEST};
        final int[] three = {GLES30.GL_READ_FRAMEBUFFER_BINDING, GLES30.GL_PACK_ROW_LENGTH, GLES30.GL_UNPACK_ROW_LENGTH, GLES30.GL_PIXEL_PACK_BUFFER_BINDING,
                GLES30.GL_PIXEL_UNPACK_BUFFER_BINDING};
        for (int[] names : new int[][] {two, version < 3 ? new int[0] : three}) {
            for (int name : names) {
                final int[] values = new int[4];
                GLES20.glGetIntegerv(name, values, 0);
                for (int v : values) out.append(v).append(' ');
            }
        }
        return out.append(GLES20.glGetError()).toString();
    }

    private long draw(Clip clip) {
        GLES20.glDisable(GLES20.GL_SCISSOR_TEST);
        GLES20.glColorMask(true, true, true, true);
        GLES20.glPixelStorei(GLES20.GL_PACK_ALIGNMENT, 4);
        if (version > 2) {
            GLES20.glPixelStorei(GLES30.GL_PACK_ROW_LENGTH, 0);
            GLES20.glBindBuffer(GLES30.GL_PIXEL_PACK_BUFFER, 0);
        }
        GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, 0);
        GLES20.glViewport(0, 0, WIDTH, HEIGHT);
        final float[] transform = new float[16];
        clip.texture.getTransformMatrix(transform);
        GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(program, "transform"), 1, false, transform, 0);
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0);
        GLES20.glBindTexture(EXTERNAL, clip.name);
        GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);
        pixels.clear();
        GLES20.glReadPixels(0, 0, WIDTH, HEIGHT, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, pixels);
        final CRC32 sum = new CRC32();
        sum.update(pixels);
        return sum.getValue();
    }

    void run(int pictures) throws Exception {
        final Clip[] clips = {new Clip("clip.mp4"), new Clip("moving.mp4")};
        open();
        for (Clip c : clips) c.open();
        for (int i = 0; i < pictures; i++) {
            final Clip clip = clips[random.nextInt(2)];
            final int what = random.nextInt(40);
            if (what == 0) {  // another context, and at times another device
                final boolean terminate = random.nextBoolean();
                for (Clip c : clips) {
                    c.close();
                    c.forget();
                }
                close(terminate);
                open();
                for (Clip c : clips) c.open();
            } else if (what == 1) {
                clip.texture.detachFromGLContext();
                clip.name = external();
                clip.texture.attachToGLContext(clip.name);
            } else if (what == 2) {  // from the start
                clip.close();
                clip.open();
            }
            final int ahead = 1 + random.nextInt(3) / 2;  // the older one is not shown
            for (int n = 0; n < ahead; n++) {
                if (clip.next()) continue;
                clip.close();
                clip.open();
                clip.next();
            }
            change();
            GLES20.glBindTexture(EXTERNAL, clip.name);
            final String before = state();
            clip.texture.updateTexImage();
            if (random.nextInt(8) == 0) clip.texture.updateTexImage();
            final String after = state();
            if (!before.equals(after)) MainActivity.report("texture_state", i + ": " + before + " became " + after);
            MainActivity.report("texture", i + " " + clip.texture.getTimestamp() / 1000 + " " + Long.toHexString(draw(clip)) + " " + Long.toHexString(draw(clips[random.nextInt(2)])));
        }
        for (Clip c : clips) {
            c.close();
            c.forget();
        }
        close(true);
        Log.i("Test", "textures done");
    }
}
