package android.opengl;

import android.content.Context;
import android.util.AttributeSet;
import android.util.Log;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import java.util.ArrayDeque;
import javax.microedition.khronos.egl.EGL10;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.egl.EGLContext;
import javax.microedition.khronos.egl.EGLDisplay;
import javax.microedition.khronos.egl.EGLSurface;
import javax.microedition.khronos.opengles.GL;
import javax.microedition.khronos.opengles.GL10;

/**
 * A surface a Renderer draws on with OpenGL ES, on a thread of its own. That
 * thread holds the context and the window surface; what the UI thread wants
 * of it is in the fields guarded by mLock.
 */
public class GLSurfaceView extends SurfaceView implements SurfaceHolder.Callback2 {
    private static final String TAG = "GLSurfaceView";

    public static final int RENDERMODE_WHEN_DIRTY = 0;
    public static final int RENDERMODE_CONTINUOUSLY = 1;
    public static final int DEBUG_CHECK_GL_ERROR = 1;
    public static final int DEBUG_LOG_GL_CALLS = 2;

    public interface GLWrapper {
        GL wrap(GL gl);
    }

    public interface Renderer {
        void onSurfaceCreated(GL10 gl, EGLConfig config);

        void onSurfaceChanged(GL10 gl, int width, int height);

        void onDrawFrame(GL10 gl);
    }

    public interface EGLContextFactory {
        EGLContext createContext(EGL10 egl, EGLDisplay display, EGLConfig eglConfig);

        void destroyContext(EGL10 egl, EGLDisplay display, EGLContext context);
    }

    public interface EGLWindowSurfaceFactory {
        EGLSurface createWindowSurface(EGL10 egl, EGLDisplay display, EGLConfig config, Object nativeWindow);

        void destroySurface(EGL10 egl, EGLDisplay display, EGLSurface surface);
    }

    public interface EGLConfigChooser {
        EGLConfig chooseConfig(EGL10 egl, EGLDisplay display);
    }

    private final Object mLock = new Object();
    private Renderer mRenderer;
    private GLThread mThread;
    private boolean mDetached;
    private EGLConfigChooser mConfigChooser;
    private EGLContextFactory mContextFactory;
    private EGLWindowSurfaceFactory mWindowSurfaceFactory;
    private GLWrapper mWrapper;
    private int mDebugFlags;
    private int mClientVersion;
    private boolean mPreserveContext;

    // Guarded by mLock.
    private int mRenderMode = RENDERMODE_CONTINUOUSLY;
    private boolean mPaused;
    private boolean mHasSurface;
    private int mWidth;
    private int mHeight;

    public GLSurfaceView(Context context) {
        this(context, null);
    }

    public GLSurfaceView(Context context, AttributeSet attrs) {
        super(context, attrs);
        getHolder().addCallback(this);
    }

    public void setGLWrapper(GLWrapper glWrapper) {
        mWrapper = glWrapper;
    }

    public void setDebugFlags(int debugFlags) {
        mDebugFlags = debugFlags;
    }

    public int getDebugFlags() {
        return mDebugFlags;
    }

    public void setPreserveEGLContextOnPause(boolean preserveOnPause) {
        mPreserveContext = preserveOnPause;
    }

    public boolean getPreserveEGLContextOnPause() {
        return mPreserveContext;
    }

    private void checkNotStarted() {
        if (mThread != null) throw new IllegalStateException("setRenderer has already been called for this instance.");
    }

    public void setRenderer(Renderer renderer) {
        checkNotStarted();
        if (mConfigChooser == null) mConfigChooser = new SizeChooser(8, 8, 8, 0, 16, 0, true);
        if (mContextFactory == null) mContextFactory = new DefaultContextFactory();
        if (mWindowSurfaceFactory == null) mWindowSurfaceFactory = new DefaultWindowSurfaceFactory();
        mRenderer = renderer;
        mThread = new GLThread();
        mThread.start();
    }

    public void setEGLContextFactory(EGLContextFactory factory) {
        checkNotStarted();
        mContextFactory = factory;
    }

    public void setEGLWindowSurfaceFactory(EGLWindowSurfaceFactory factory) {
        checkNotStarted();
        mWindowSurfaceFactory = factory;
    }

    public void setEGLConfigChooser(EGLConfigChooser configChooser) {
        checkNotStarted();
        mConfigChooser = configChooser;
    }

    public void setEGLConfigChooser(boolean needDepth) {
        setEGLConfigChooser(new SizeChooser(8, 8, 8, 0, needDepth ? 16 : 0, 0, true));
    }

    public void setEGLConfigChooser(int redSize, int greenSize, int blueSize, int alphaSize, int depthSize, int stencilSize) {
        setEGLConfigChooser(new SizeChooser(redSize, greenSize, blueSize, alphaSize, depthSize, stencilSize, false));
    }

    public void setEGLContextClientVersion(int version) {
        checkNotStarted();
        mClientVersion = version;
    }

    private GLThread thread() {
        if (mThread == null) throw new IllegalStateException("setRenderer has not been called");
        return mThread;
    }

    public void setRenderMode(int renderMode) {
        if (renderMode != RENDERMODE_WHEN_DIRTY && renderMode != RENDERMODE_CONTINUOUSLY) {
            throw new IllegalArgumentException("renderMode");
        }
        thread();
        synchronized (mLock) {
            mRenderMode = renderMode;
            mLock.notifyAll();
        }
    }

    public int getRenderMode() {
        thread();
        synchronized (mLock) {
            return mRenderMode;
        }
    }

    public void requestRender() {
        final GLThread thread = thread();
        synchronized (mLock) {
            thread.mRequested = true;
            mLock.notifyAll();
        }
    }

    public void queueEvent(Runnable r) {
        if (r == null) throw new IllegalArgumentException("r must not be null");
        final GLThread thread = thread();
        synchronized (mLock) {
            thread.mEvents.add(r);
            mLock.notifyAll();
        }
    }

    public void onPause() {
        thread();
        setPaused(true);
    }

    public void onResume() {
        thread();
        setPaused(false);
    }

    private void setPaused(boolean paused) {
        synchronized (mLock) {
            mPaused = paused;
            if (!paused) mThread.mRequested = true;
            mLock.notifyAll();
            // No frame is drawn after onPause returns.
            mThread.await(() -> !mPaused || mThread.mIdle);
        }
    }

    // --- the surface -----------------------------------------------------------

    public void surfaceCreated(SurfaceHolder holder) {
        synchronized (mLock) {
            mHasSurface = true;
            mWidth = mHeight = 0;  // surfaceChanged follows
            mLock.notifyAll();
        }
    }

    public void surfaceDestroyed(SurfaceHolder holder) {
        synchronized (mLock) {
            mHasSurface = false;
            mLock.notifyAll();
            // The surface must not be in use when this returns.
            if (mThread != null) mThread.await(() -> !mThread.mDrawsOnSurface);
        }
    }

    public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
        synchronized (mLock) {
            mWidth = w;
            mHeight = h;
            if (mThread != null) mThread.mRequested = true;
            mLock.notifyAll();
        }
    }

    public void surfaceRedrawNeeded(SurfaceHolder holder) {
        if (mThread != null) requestRender();
    }

    public void surfaceRedrawNeededAsync(SurfaceHolder holder, Runnable finishDrawing) {
        surfaceRedrawNeeded(holder);
        finishDrawing.run();
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        if (mDetached && mRenderer != null) {
            mThread = new GLThread();
            mThread.start();
        }
        mDetached = false;
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();  // destroys the surface
        if (mThread != null) mThread.quit();
        mDetached = true;
    }

    // --- the thread --------------------------------------------------------------

    private interface Condition {
        boolean holds();
    }

    private final class GLThread extends Thread {
        // Guarded by mLock.
        final ArrayDeque<Runnable> mEvents = new ArrayDeque<Runnable>();
        boolean mRequested = true;
        boolean mQuit;
        boolean mIdle;  // draws nothing until woken
        boolean mDrawsOnSurface;
        boolean mEnded;

        // Of this thread.
        private final EGL10 mEgl = (EGL10) EGLContext.getEGL();
        private EGLDisplay mDisplay;
        private EGLConfig mConfig;
        private EGLContext mContext;
        private EGLSurface mSurface;
        private GL10 mGl;

        GLThread() {
            super("GLThread");
        }

        /** With mLock held, by another thread. */
        void await(Condition condition) {
            if (Thread.currentThread() == this) return;
            boolean interrupted = false;
            while (!mEnded && !condition.holds()) {
                try {
                    mLock.wait();
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted) Thread.currentThread().interrupt();
        }

        void quit() {
            synchronized (mLock) {
                mQuit = true;
                mLock.notifyAll();
                await(() -> false);
            }
        }

        @Override
        public void run() {
            try {
                loop();
            } catch (InterruptedException e) {
                // ends as on Android
            } finally {
                destroySurface();
                destroyContext();
                synchronized (mLock) {
                    mEnded = true;
                    mDrawsOnSurface = false;
                    mLock.notifyAll();
                }
            }
        }

        private void loop() throws InterruptedException {
            boolean tellCreated = false;
            int width = -1, height = -1;
            while (true) {
                Runnable event = null;
                boolean draw = false, pause = false;
                int newWidth, newHeight;
                synchronized (mLock) {
                    while (true) {
                        if (mQuit) return;
                        event = mEvents.poll();
                        if (event != null) break;
                        pause = mPaused;
                        if ((mPaused || !mHasSurface) && (mSurface != null || pause && mContext != null && !mPreserveContext)) {
                            break;
                        }
                        if (!mPaused && mHasSurface && mWidth > 0 && mHeight > 0
                                && (mRequested || mRenderMode == RENDERMODE_CONTINUOUSLY)) {
                            draw = true;
                            mRequested = false;
                            mDrawsOnSurface = true;
                            break;
                        }
                        if (mSurface == null) mDrawsOnSurface = false;  // a failed frame gave it up
                        mIdle = true;
                        mLock.notifyAll();
                        mLock.wait();
                        mIdle = false;
                    }
                    newWidth = mWidth;
                    newHeight = mHeight;
                }
                if (event != null) {
                    event.run();
                    continue;
                }
                if (!draw) {
                    destroySurface();
                    if (pause && !mPreserveContext) destroyContext();
                    synchronized (mLock) {
                        mDrawsOnSurface = false;
                        mLock.notifyAll();
                    }
                    continue;
                }
                if (mContext == null) {
                    createContext();
                    tellCreated = true;
                }
                if (mSurface == null) {
                    if (!createSurface()) {
                        synchronized (mLock) {
                            mDrawsOnSurface = false;
                            mRequested = true;
                            mLock.notifyAll();
                            if (!mQuit) mLock.wait(100);  // the surface may be on its way out
                        }
                        continue;
                    }
                    width = height = -1;
                }
                if (tellCreated) {
                    tellCreated = false;
                    mRenderer.onSurfaceCreated(mGl, mConfig);
                }
                if (width != newWidth || height != newHeight) {
                    width = newWidth;
                    height = newHeight;
                    mRenderer.onSurfaceChanged(mGl, width, height);
                }
                mRenderer.onDrawFrame(mGl);
                if (!mEgl.eglSwapBuffers(mDisplay, mSurface)) {
                    final int error = mEgl.eglGetError();
                    Log.w(TAG, "eglSwapBuffers: " + GLUtils.getEGLErrorString(error));
                    destroySurface();
                    if (error == EGL11_CONTEXT_LOST) destroyContext();
                }
            }
        }

        private void createContext() {
            mDisplay = mEgl.eglGetDisplay(EGL10.EGL_DEFAULT_DISPLAY);
            if (mDisplay == EGL10.EGL_NO_DISPLAY) throw new RuntimeException("eglGetDisplay failed");
            if (!mEgl.eglInitialize(mDisplay, new int[2])) throw new RuntimeException("eglInitialize failed");
            mConfig = mConfigChooser.chooseConfig(mEgl, mDisplay);
            mContext = mContextFactory.createContext(mEgl, mDisplay, mConfig);
            if (mContext == null || mContext == EGL10.EGL_NO_CONTEXT) {
                mContext = null;
                throw new RuntimeException("createContext failed: " + GLUtils.getEGLErrorString(mEgl.eglGetError()));
            }
        }

        private boolean createSurface() {
            EGLSurface surface = null;
            try {
                surface = mWindowSurfaceFactory.createWindowSurface(mEgl, mDisplay, mConfig, getHolder());
            } catch (IllegalArgumentException e) {
                Log.e(TAG, "eglCreateWindowSurface", e);
            }
            if (surface == null || surface == EGL10.EGL_NO_SURFACE) {
                Log.e(TAG, "createWindowSurface: " + GLUtils.getEGLErrorString(mEgl.eglGetError()));
                return false;
            }
            mSurface = surface;
            if (!mEgl.eglMakeCurrent(mDisplay, surface, surface, mContext)) {
                Log.w(TAG, "eglMakeCurrent: " + GLUtils.getEGLErrorString(mEgl.eglGetError()));
                destroySurface();
                return false;
            }
            GL gl = mContext.getGL();
            if (mWrapper != null) gl = mWrapper.wrap(gl);
            mGl = (GL10) gl;
            return true;
        }

        private void destroySurface() {
            if (mSurface == null) return;
            mEgl.eglMakeCurrent(mDisplay, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_CONTEXT);
            mWindowSurfaceFactory.destroySurface(mEgl, mDisplay, mSurface);
            mSurface = null;
        }

        private void destroyContext() {
            if (mContext == null) return;
            mContextFactory.destroyContext(mEgl, mDisplay, mContext);
            mContext = null;
        }
    }

    private static final int EGL11_CONTEXT_LOST = 0x300E;

    // --- defaults ------------------------------------------------------------------

    private final class DefaultContextFactory implements EGLContextFactory {
        private static final int EGL_CONTEXT_CLIENT_VERSION = 0x3098;

        public EGLContext createContext(EGL10 egl, EGLDisplay display, EGLConfig config) {
            final int[] attributes = {EGL_CONTEXT_CLIENT_VERSION, mClientVersion, EGL10.EGL_NONE};
            return egl.eglCreateContext(display, config, EGL10.EGL_NO_CONTEXT, mClientVersion != 0 ? attributes : null);
        }

        public void destroyContext(EGL10 egl, EGLDisplay display, EGLContext context) {
            if (!egl.eglDestroyContext(display, context)) {
                Log.e(TAG, "eglDestroyContext: " + GLUtils.getEGLErrorString(egl.eglGetError()));
            }
        }
    }

    private static final class DefaultWindowSurfaceFactory implements EGLWindowSurfaceFactory {
        public EGLSurface createWindowSurface(EGL10 egl, EGLDisplay display, EGLConfig config, Object nativeWindow) {
            return egl.eglCreateWindowSurface(display, config, nativeWindow, null);
        }

        public void destroySurface(EGL10 egl, EGLDisplay display, EGLSurface surface) {
            egl.eglDestroySurface(display, surface);
        }
    }

    /** The config with exactly these colours and at least this depth and stencil. */
    private final class SizeChooser implements EGLConfigChooser {
        private final int[] mColours;
        private final int mDepth;
        private final int mStencil;
        private final boolean mAnyAlpha;

        SizeChooser(int red, int green, int blue, int alpha, int depth, int stencil, boolean anyAlpha) {
            mColours = new int[] {red, green, blue, alpha};
            mDepth = depth;
            mStencil = stencil;
            mAnyAlpha = anyAlpha;
        }

        private int attribute(EGL10 egl, EGLDisplay display, EGLConfig config, int name) {
            final int[] value = new int[1];
            return egl.eglGetConfigAttrib(display, config, name, value) ? value[0] : 0;
        }

        public EGLConfig chooseConfig(EGL10 egl, EGLDisplay display) {
            // The type of context the config must take: ES 1, 2 or 3.
            final int renderable = mClientVersion == 2 ? 4 : mClientVersion >= 3 ? 0x40 : 1;
            final int[] wanted = {EGL10.EGL_RED_SIZE, mColours[0], EGL10.EGL_GREEN_SIZE, mColours[1], EGL10.EGL_BLUE_SIZE,
                    mColours[2], EGL10.EGL_ALPHA_SIZE, mColours[3], EGL10.EGL_DEPTH_SIZE, mDepth, EGL10.EGL_STENCIL_SIZE,
                    mStencil, EGL10.EGL_RENDERABLE_TYPE, renderable, EGL10.EGL_NONE};
            final int[] count = new int[1];
            if (!egl.eglChooseConfig(display, wanted, null, 0, count)) throw new IllegalArgumentException("eglChooseConfig failed");
            if (count[0] <= 0) throw new IllegalArgumentException("No configs match configSpec");
            final EGLConfig[] configs = new EGLConfig[count[0]];
            if (!egl.eglChooseConfig(display, wanted, configs, configs.length, count)) {
                throw new IllegalArgumentException("eglChooseConfig#2 failed");
            }
            EGLConfig close = null;
            for (EGLConfig config : configs) {
                if (config == null || attribute(egl, display, config, EGL10.EGL_RED_SIZE) != mColours[0]
                        || attribute(egl, display, config, EGL10.EGL_GREEN_SIZE) != mColours[1]
                        || attribute(egl, display, config, EGL10.EGL_BLUE_SIZE) != mColours[2]) {
                    continue;
                }
                if (attribute(egl, display, config, EGL10.EGL_ALPHA_SIZE) == mColours[3]) return config;
                if (close == null) close = config;
            }
            if (close != null && mAnyAlpha) return close;
            // As Android fails here; the host has no config of 5 or 6 bits, whose
            // apps are as well served with more.
            Log.w(TAG, "no config of the exact size; using the closest");
            return close != null ? close : configs[0];
        }
    }
}
