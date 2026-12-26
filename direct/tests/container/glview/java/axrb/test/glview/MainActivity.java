package axrb.test.glview;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.opengl.GLSurfaceView;
import android.opengl.GLUtils;
import android.opengl.Matrix;
import android.os.Bundle;
import android.util.Log;
import android.view.MotionEvent;
import android.widget.LinearLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import javax.microedition.khronos.opengles.GL10;

/**
 * Java only, no native code. Left: OpenGL ES 2 on demand, a textured
 * rectangle whose left half is red and right half green until a tap turns it
 * by 180 degrees. Right: OpenGL ES 1 through GL10, continuously.
 */
public class MainActivity extends Activity {
    static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    static FloatBuffer floats(float... values) {
        final FloatBuffer b = ByteBuffer.allocateDirect(4 * values.length).order(ByteOrder.nativeOrder()).asFloatBuffer();
        b.put(values).position(0);
        return b;
    }

    private GLSurfaceView mLeft;
    private GLSurfaceView mRight;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final LinearLayout row = new LinearLayout(this);
        final Turning turning = new Turning();
        mLeft = new GLSurfaceView(this) {
            @Override
            public boolean onTouchEvent(MotionEvent event) {
                if (event.getAction() == MotionEvent.ACTION_DOWN) {
                    queueEvent(new Runnable() {
                        @Override
                        public void run() {
                            turning.angle += 180;
                            report("turn_thread", Thread.currentThread().getName().startsWith("GLThread"));
                        }
                    });
                    requestRender();
                }
                return true;
            }
        };
        mLeft.setEGLContextClientVersion(2);
        mLeft.setPreserveEGLContextOnPause(true);
        mLeft.setRenderer(turning);
        mLeft.setRenderMode(GLSurfaceView.RENDERMODE_WHEN_DIRTY);
        mRight = new GLSurfaceView(this);
        mRight.setRenderer(new Fixed());
        row.addView(mLeft, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1));
        row.addView(mRight, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1));
        setContentView(row);
        new Thread("offscreen") {
            @Override
            public void run() {
                offscreen();
            }
        }.start();
    }

    @Override
    protected void onResume() {
        super.onResume();
        mLeft.onResume();
        mRight.onResume();
    }

    @Override
    protected void onPause() {
        mLeft.onPause();
        mRight.onPause();
        report("paused", true);
        super.onPause();
    }

    /** EGL14 without a window. */
    static void offscreen() {
        final EGLDisplay display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        final int[] version = new int[2], count = new int[1];
        EGL14.eglInitialize(display, version, 0, version, 1);
        final EGLConfig[] configs = new EGLConfig[1];
        EGL14.eglChooseConfig(display, new int[] {EGL14.EGL_RED_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8, EGL14.EGL_RENDERABLE_TYPE,
                EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE}, 0, configs, 0, 1, count, 0);
        final EGLContext context = EGL14.eglCreateContext(display, configs[0], EGL14.EGL_NO_CONTEXT,
                new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
        final EGLSurface surface = EGL14.eglCreatePbufferSurface(display, configs[0],
                new int[] {EGL14.EGL_WIDTH, 16, EGL14.EGL_HEIGHT, 16, EGL14.EGL_NONE}, 0);
        EGL14.eglMakeCurrent(display, surface, surface, context);
        report("current", context.equals(EGL14.eglGetCurrentContext()));
        GLES20.glClearColor(1, 0.5f, 0, 1);
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        final ByteBuffer pixel = ByteBuffer.allocate(4);  // on the heap
        GLES20.glReadPixels(3, 3, 1, 1, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, pixel);
        report("offscreen", (pixel.get(0) & 255) + "," + (pixel.get(1) & 255) + "," + (pixel.get(2) & 255) + "," + (pixel.get(3) & 255));
        if (System.getenv("AXRB_DIRECT_QUICK_PIXELS") != null) report("bitmap_textures", BitmapTextures.result());
        EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(display, surface);
        EGL14.eglDestroyContext(display, context);
        report("config_textures", ConfigTextures.result(display));
        report("egl", version[0] + "/" + (EGL14.eglGetError() == EGL14.EGL_SUCCESS));
    }

    static class Turning implements GLSurfaceView.Renderer {
        float angle;
        private int mProgram;
        private int mFrames;
        private final FloatBuffer mCorners = floats(-1, -1, 1, -1, -1, 1, 1, 1);

        static int shader(int type, String source) {
            final int shader = GLES20.glCreateShader(type);
            GLES20.glShaderSource(shader, source);
            GLES20.glCompileShader(shader);
            final int[] ok = new int[1];
            GLES20.glGetShaderiv(shader, GLES20.GL_COMPILE_STATUS, ok, 0);
            if (ok[0] == 0) report("shader", GLES20.glGetShaderInfoLog(shader));
            return shader;
        }

        @Override
        public void onSurfaceCreated(GL10 gl, javax.microedition.khronos.egl.EGLConfig config) {
            report("version", GLES20.glGetString(GLES20.GL_VERSION));
            final int broken = GLES20.glCreateShader(GLES20.GL_FRAGMENT_SHADER);
            GLES20.glShaderSource(broken, "void main() { nonsense; }");
            GLES20.glCompileShader(broken);
            report("log", GLES20.glGetShaderInfoLog(broken).contains("nonsense"));
            GLES20.glDeleteShader(broken);

            mProgram = GLES20.glCreateProgram();
            GLES20.glAttachShader(mProgram, shader(GLES20.GL_VERTEX_SHADER, "attribute vec2 corner; uniform mat4 turn; varying vec2 at;"
                    + "void main() { at = corner * 0.5 + 0.5; gl_Position = turn * vec4(corner, 0.0, 1.0); }"));
            GLES20.glAttachShader(mProgram, shader(GLES20.GL_FRAGMENT_SHADER, "precision mediump float; varying vec2 at;"
                    + "uniform sampler2D image; uniform vec4 factor; void main() { gl_FragColor = texture2D(image, at) * factor; }"));
            GLES20.glLinkProgram(mProgram);
            final int[] value = new int[1];
            GLES20.glGetProgramiv(mProgram, GLES20.GL_LINK_STATUS, value, 0);
            report("linked", value[0]);
            final int[] size = new int[1], type = new int[1];
            GLES20.glGetProgramiv(mProgram, GLES20.GL_ACTIVE_ATTRIBUTES, value, 0);
            report("attribute", value[0] + " " + GLES20.glGetActiveAttrib(mProgram, 0, size, 0, type, 0) + " "
                    + (type[0] == GLES20.GL_FLOAT_VEC2));

            final Bitmap image = Bitmap.createBitmap(new int[] {Color.RED, Color.GREEN}, 2, 1, Bitmap.Config.ARGB_8888);
            GLES20.glGenTextures(1, value, 0);
            GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, value[0]);
            GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, image, 0);
            GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_NEAREST);
            GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_NEAREST);
            GLES20.glTexParameterf(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE);
            GLES20.glTexParameterf(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE);
        }

        @Override
        public void onSurfaceChanged(GL10 gl, int width, int height) {
            report("left", width + "x" + height);
            GLES20.glViewport(0, 0, width, height);
        }

        @Override
        public void onDrawFrame(GL10 gl) {
            final float[] turn = new float[17];
            Matrix.setRotateM(turn, 1, angle, 0, 0, 1);  // not at the array's start
            GLES20.glClearColor(0, 0, 0, 1);
            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
            GLES20.glUseProgram(mProgram);
            GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(mProgram, "turn"), 1, false, turn, 1);
            GLES20.glUniform1i(GLES20.glGetUniformLocation(mProgram, "image"), 0);
            GLES20.glUniform4f(GLES20.glGetUniformLocation(mProgram, "factor"), 1, 0.5f, 1, 1);
            final int corner = GLES20.glGetAttribLocation(mProgram, "corner");
            GLES20.glEnableVertexAttribArray(corner);
            GLES20.glVertexAttribPointer(corner, 2, GLES20.GL_FLOAT, false, 0, mCorners);
            GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);
            report("left_frame", ++mFrames + "/" + GLES20.glGetError());
        }
    }

    static class Fixed implements GLSurfaceView.Renderer {
        private final FloatBuffer mCorners = floats(0, 0, 1, 0, 0, 1, 1, 1);
        private long mStart;
        private int mFrames;

        @Override
        public void onSurfaceCreated(GL10 gl, javax.microedition.khronos.egl.EGLConfig config) {
            gl.glClearColor(0, 0, 1, 1);
        }

        @Override
        public void onSurfaceChanged(GL10 gl, int width, int height) {
            report("right", width + "x" + height);
            gl.glViewport(0, 0, width, height);
            gl.glMatrixMode(GL10.GL_PROJECTION);
            gl.glLoadIdentity();
            gl.glOrthof(0, 2, 2, 0, -1, 1);  // the top left quarter is 0..1
            gl.glMatrixMode(GL10.GL_MODELVIEW);
            gl.glLoadIdentity();
        }

        @Override
        public void onDrawFrame(GL10 gl) {
            gl.glClear(GL10.GL_COLOR_BUFFER_BIT);
            gl.glEnableClientState(GL10.GL_VERTEX_ARRAY);
            gl.glVertexPointer(2, GL10.GL_FLOAT, 0, mCorners);
            gl.glColor4f(1, 1, 0, 1);
            gl.glDrawArrays(GL10.GL_TRIANGLE_STRIP, 0, 4);
            final long now = System.nanoTime();
            if (mFrames++ == 0) mStart = now;
            if (mFrames == 61) report("right_fps", Math.round(60e9 / (now - mStart)) + "/" + gl.glGetError());
        }
    }
}
