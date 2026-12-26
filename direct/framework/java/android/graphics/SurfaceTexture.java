package android.graphics;

import android.os.Handler;
import android.os.Looper;
import android.view.Surface;
import com.axrb.runtime.MediaHost;

/** The pictures drawn to a surface (Surface(SurfaceTexture)) as an external OpenGL ES texture. */
public class SurfaceTexture {
    public interface OnFrameAvailableListener {
        void onFrameAvailable(SurfaceTexture surfaceTexture);
    }

    public static class OutOfResourcesException extends Exception {
        public OutOfResourcesException() {}

        public OutOfResourcesException(String name) {
            super(name);
        }
    }

    /** Pictures have their first row at the top, texture coordinates theirs at the bottom. */
    private static final float[] TRANSFORM = {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1};

    private int mTexName;
    private boolean mAttached;
    public int mWidth = 1;
    public int mHeight = 1;
    private final Looper mCreator = Looper.myLooper();
    private final Surface mProducer;
    private final MediaHost.Queue mQueue;
    private volatile OnFrameAvailableListener mListener;
    private volatile Handler mHandler;
    private volatile boolean mReleased;
    private long mTimestamp;
    private final long[] mInfo = new long[9];
    private final int[] mUpload = new int[4];  // of the host (libgles.cpp)

    public SurfaceTexture(int texName) {
        this(texName, true);
    }

    public SurfaceTexture(int texName, boolean singleBufferMode) {
        this(texName, true, false);
    }

    /** Not attached to a context. */
    public SurfaceTexture(boolean singleBufferMode) {
        this(0, false, false);
    }

    private SurfaceTexture(int texName, boolean attached, boolean unused) {
        mTexName = texName;
        mAttached = attached;
        mProducer = Surface.forConsumer("SurfaceTexture", 1, 1);
        mQueue = new MediaHost.Queue(mProducer, 3, true, new Runnable() {
            @Override
            public void run() {
                arrived();
            }
        });
    }

    /** Hidden: what every Surface of this texture draws to. */
    public long getSurfaceHandle() {
        return mProducer.getNativeHandle();
    }

    private void arrived() {
        final OnFrameAvailableListener listener = mListener;
        final Handler handler = mHandler;
        if (listener == null) return;
        handler.post(new Runnable() {
            @Override
            public void run() {
                if (listener == mListener && !mReleased) listener.onFrameAvailable(SurfaceTexture.this);
            }
        });
    }

    public void setOnFrameAvailableListener(OnFrameAvailableListener listener) {
        setOnFrameAvailableListener(listener, null);
    }

    public void setOnFrameAvailableListener(OnFrameAvailableListener listener, Handler handler) {
        mHandler = handler != null ? handler : new Handler(mCreator != null ? mCreator : Looper.getMainLooper());
        mListener = listener;
    }

    public void setDefaultBufferSize(int width, int height) {
        mWidth = width;
        mHeight = height;
        mProducer.setBufferSize(width, height);
    }

    public void updateTexImage() {
        if (mReleased || !mAttached) throw new IllegalStateException("Unable to update texture contents");
        final long picture = mQueue.next(true);
        if (picture == 0) {
            MediaHost.textureShow(0, mTexName, mUpload);  // still binds the texture
            return;
        }
        MediaHost.pictureInfo(picture, mInfo);
        mTimestamp = mInfo[7] != 0 ? mInfo[7] : mInfo[6] * 1000;
        final boolean shown = MediaHost.textureShow(picture, mTexName, mUpload);
        MediaHost.pictureRelease(picture);
        if (!shown) throw new IllegalStateException("Unable to update texture contents (see log)");
    }

    public void releaseTexImage() {}

    public void getTransformMatrix(float[] mtx) {
        if (mtx.length != 16) throw new IllegalArgumentException();
        System.arraycopy(TRANSFORM, 0, mtx, 0, 16);
    }

    public long getTimestamp() {
        return mTimestamp;
    }

    public int getDataSpace() {
        return 0;
    }

    public void attachToGLContext(int texName) {
        if (mAttached) throw new RuntimeException("Error during attachToGLContext (see logcat for details)");
        mTexName = texName;
        mAttached = true;
    }

    public void detachFromGLContext() {
        if (!mAttached) throw new RuntimeException("Error during detachFromGLContext (see logcat for details)");
        MediaHost.textureForget(mTexName, mUpload);
        mAttached = false;
        mTexName = 0;
    }

    public void release() {
        if (mReleased) return;
        mReleased = true;
        mListener = null;
        mQueue.close();
        mProducer.release();
    }

    public boolean isReleased() {
        return mReleased;
    }
}
