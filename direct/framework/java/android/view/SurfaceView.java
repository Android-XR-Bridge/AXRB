package android.view;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.PixelFormat;
import android.graphics.PorterDuff;
import android.graphics.Rect;
import android.util.AttributeSet;
import java.util.ArrayList;
import java.util.concurrent.locks.ReentrantLock;

/**
 * A view owning a Surface. The surface exists while the view is attached and
 * visible; holders get surfaceCreated / surfaceChanged / surfaceDestroyed on
 * the UI thread, as on Android. The host shows its content beneath the
 * window's views, seen through the transparent rectangle this view draws, or
 * above them (setZOrderOnTop).
 */
public class SurfaceView extends View {
    private final ArrayList<SurfaceHolder.Callback> mCallbacks = new ArrayList<SurfaceHolder.Callback>();
    private final Surface mSurface = new Surface("SurfaceView", 0, 0);
    private boolean mSurfaceCreated;
    private boolean mCreating;
    /** The view was not laid out in time; its surface gets the display's size until it is. */
    private boolean mLayoutOverdue;
    private int mFormat = PixelFormat.RGB_565;
    private int mRequestedWidth = -1;
    private int mRequestedHeight = -1;
    private int mSurfaceWidth = -1;
    private int mSurfaceHeight = -1;
    private int mReportedFormat = -1;
    private final Rect mSurfaceFrame = new Rect();
    /** Held while a canvas is out and while the surface changes. */
    private final ReentrantLock mSurfaceLock = new ReentrantLock();
    private boolean mOnTop;
    private final int[] mLocation = new int[2];
    private final ViewTreeObserver.OnPreDrawListener mGeometryListener = new ViewTreeObserver.OnPreDrawListener() {
        public boolean onPreDraw() {
            updateGeometry();
            return true;
        }
    };

    public SurfaceView(Context context) {
        this(context, null);
    }

    public SurfaceView(Context context, AttributeSet attrs) {
        this(context, attrs, 0);
    }

    public SurfaceView(Context context, AttributeSet attrs, int defStyleAttr) {
        this(context, attrs, defStyleAttr, 0);
    }

    public SurfaceView(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        super(context, attrs, defStyleAttr, defStyleRes);
        mSurface.release();
    }

    public SurfaceHolder getHolder() {
        return mHolder;
    }

    public void setZOrderOnTop(boolean onTop) {
        mOnTop = onTop;
        updateGeometry();
        invalidate();
    }

    public void setZOrderMediaOverlay(boolean isMediaOverlay) {}

    public void setSecure(boolean isSecure) {}

    /** Surfaces arrive a little after the window, as from SurfaceFlinger. */
    private static final long SURFACE_DELAY_MS = 50;

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        getViewTreeObserver().addOnPreDrawListener(mGeometryListener);
        postDelayed(new Runnable() {
            public void run() {
                mLayoutOverdue = true;
                updateSurface();
            }
        }, SURFACE_DELAY_MS);
    }

    @Override
    protected void onDetachedFromWindow() {
        getViewTreeObserver().removeOnPreDrawListener(mGeometryListener);
        destroySurface();
        super.onDetachedFromWindow();
    }

    @Override
    protected void onWindowVisibilityChanged(int visibility) {
        super.onWindowVisibilityChanged(visibility);
        if (visibility == VISIBLE) {
            updateSurface();
            updateGeometry();
        } else if (getViewRootImpl().isStopped()) {
            // Android takes the surface as well. Here it stays, out of sight:
            // a game that comes back need not set up its graphics again.
            updateGeometry();
        } else {
            destroySurface();
        }
    }

    @Override
    public void setVisibility(int visibility) {
        super.setVisibility(visibility);
        if (visibility == VISIBLE) {
            updateSurface();
        } else {
            destroySurface();
        }
    }

    /** Tells the host where the surface shows: it follows the view. */
    private void updateGeometry() {
        if (!mSurfaceCreated || mSurface.mNativeObject == 0) return;
        getLocationOnScreen(mLocation);
        Surface.nativeSetGeometry(mSurface.mNativeObject, mLocation[0], mLocation[1], getWidth(), getHeight(),
                isShown() && getWindowVisibility() == VISIBLE, mOnTop);
    }

    @Override
    public void draw(Canvas canvas) {
        if (mSurfaceCreated && !mOnTop) punchHole(canvas);
        super.draw(canvas);
    }

    @Override
    protected void dispatchDraw(Canvas canvas) {
        // Views that skip their own drawing come here directly.
        if (mSurfaceCreated && !mOnTop && skipsDraw()) punchHole(canvas);
        super.dispatchDraw(canvas);
    }

    private void punchHole(Canvas canvas) {
        final int save = canvas.save();
        canvas.clipRect(getScrollX(), getScrollY(), getScrollX() + getWidth(), getScrollY() + getHeight());
        canvas.drawColor(0, PorterDuff.Mode.CLEAR);
        canvas.restoreToCount(save);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        updateSurface();
    }

    @Override
    protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
        int width = mRequestedWidth >= 0
                ? resolveSizeAndState(mRequestedWidth, widthMeasureSpec, 0)
                : getDefaultSize(0, widthMeasureSpec);
        int height = mRequestedHeight >= 0
                ? resolveSizeAndState(mRequestedHeight, heightMeasureSpec, 0)
                : getDefaultSize(0, heightMeasureSpec);
        setMeasuredDimension(width, height);
    }

    private int surfaceWidth() {
        if (mRequestedWidth > 0) return mRequestedWidth;
        int w = getWidth();
        return w > 0 ? w : getResources().getDisplayMetrics().widthPixels;
    }

    private int surfaceHeight() {
        if (mRequestedHeight > 0) return mRequestedHeight;
        int h = getHeight();
        return h > 0 ? h : getResources().getDisplayMetrics().heightPixels;
    }

    private SurfaceHolder.Callback[] callbacks() {
        synchronized (mCallbacks) {
            return mCallbacks.toArray(new SurfaceHolder.Callback[mCallbacks.size()]);
        }
    }

    void updateSurface() {
        if (!isAttachedToWindow() || getWindowVisibility() != VISIBLE || getVisibility() != VISIBLE) return;
        if (getWidth() == 0 && mRequestedWidth <= 0 && !mLayoutOverdue) return;  // onSizeChanged comes back here
        int w = surfaceWidth();
        int h = surfaceHeight();
        boolean created = false;
        if (!mSurfaceCreated) {
            Surface fresh = new Surface("SurfaceView", w, h);
            mSurfaceLock.lock();
            try {
                mSurface.mNativeObject = fresh.mNativeObject;
                mSurface.setSize(w, h);
                mSurfaceCreated = true;
            } finally {
                mSurfaceLock.unlock();
            }
            updateGeometry();
            invalidate();
            created = true;
            android.util.Log.i("SurfaceView", "surface created " + w + "x" + h + " for " + mCallbacks.size() + " callbacks");
            mCreating = true;
            for (SurfaceHolder.Callback c : callbacks()) c.surfaceCreated(mHolder);
        }
        if (created || w != mSurfaceWidth || h != mSurfaceHeight || mFormat != mReportedFormat) {
            mSurfaceWidth = w;
            mSurfaceHeight = h;
            mReportedFormat = mFormat;
            mSurfaceLock.lock();
            try {
                mSurface.setSize(w, h);
            } finally {
                mSurfaceLock.unlock();
            }
            updateGeometry();
            mSurfaceFrame.set(0, 0, w, h);
            for (SurfaceHolder.Callback c : callbacks()) c.surfaceChanged(mHolder, mFormat, w, h);
            for (SurfaceHolder.Callback c : callbacks()) {
                if (c instanceof SurfaceHolder.Callback2) ((SurfaceHolder.Callback2) c).surfaceRedrawNeeded(mHolder);
            }
        }
        mCreating = false;
    }

    void destroySurface() {
        if (!mSurfaceCreated) return;
        for (SurfaceHolder.Callback c : callbacks()) c.surfaceDestroyed(mHolder);
        mSurfaceLock.lock();
        try {
            mSurfaceCreated = false;
            mSurface.release();
        } finally {
            mSurfaceLock.unlock();
        }
        invalidate();
        mSurfaceWidth = -1;
        mSurfaceHeight = -1;
    }

    private final SurfaceHolder mHolder = new SurfaceHolder() {
        public void addCallback(Callback callback) {
            synchronized (mCallbacks) {
                if (!mCallbacks.contains(callback)) mCallbacks.add(callback);
            }
        }

        public void removeCallback(Callback callback) {
            synchronized (mCallbacks) {
                mCallbacks.remove(callback);
            }
        }

        public boolean isCreating() {
            return mCreating;
        }

        public void setType(int type) {}

        public void setFixedSize(int width, int height) {
            if (mRequestedWidth != width || mRequestedHeight != height) {
                mRequestedWidth = width;
                mRequestedHeight = height;
                requestLayout();
                updateSurface();
            }
        }

        public void setSizeFromLayout() {
            if (mRequestedWidth != -1 || mRequestedHeight != -1) {
                mRequestedWidth = mRequestedHeight = -1;
                requestLayout();
                updateSurface();
            }
        }

        public void setFormat(int format) {
            if (format == PixelFormat.OPAQUE) format = PixelFormat.RGB_565;
            mFormat = format;
            if (mSurfaceCreated) updateSurface();
        }

        public void setKeepScreenOn(boolean screenOn) {}

        public Canvas lockCanvas() {
            return lockCanvas(null);
        }

        /** Null while there is no surface; the lock is held until unlockCanvasAndPost. */
        public Canvas lockCanvas(Rect dirty) {
            mSurfaceLock.lock();
            if (mSurfaceCreated && mSurface.isValid()) {
                try {
                    return mSurface.lockCanvas(dirty);
                } catch (IllegalArgumentException | IllegalStateException e) {
                    android.util.Log.e("SurfaceView", "lockCanvas failed", e);
                }
            }
            mSurfaceLock.unlock();
            // As Android: a drawing loop without a surface must not spin.
            android.os.SystemClock.sleep(mSurfaceCreated ? 0 : 16);
            return null;
        }

        public void unlockCanvasAndPost(Canvas canvas) {
            try {
                mSurface.unlockCanvasAndPost(canvas);
            } finally {
                mSurfaceLock.unlock();
            }
        }

        public Rect getSurfaceFrame() {
            return mSurfaceFrame;
        }

        public Surface getSurface() {
            return mSurface;
        }
    };
}
