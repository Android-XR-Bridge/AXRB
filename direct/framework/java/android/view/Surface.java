package android.view;

import android.graphics.SurfaceTexture;

/**
 * A producer endpoint for pixels. Surfaces here are handles (mNativeObject)
 * into the host's window table: ANativeWindow_fromSurface hands native code a
 * window for the handle, and Vulkan/EGL surfaces created on it present to the
 * host (or nowhere, for surfaces nobody shows).
 */
public class Surface implements android.os.Parcelable {
    public static final int ROTATION_0 = 0;
    public static final int ROTATION_90 = 1;
    public static final int ROTATION_180 = 2;
    public static final int ROTATION_270 = 3;

    private static long sNextHandle = 1;

    /** Host window handle; 0 once released. Read by libandroid through JNI. */
    long mNativeObject;
    private final String mName;
    private boolean mShared;  // the handle is a SurfaceTexture's
    int mWidth;
    int mHeight;

    public static final android.os.Parcelable.Creator<Surface> CREATOR = null;

    Surface(String name, int width, int height) {
        mName = name;
        mWidth = width;
        mHeight = height;
        mNativeObject = nativeCreate(name, width, height);
    }

    /** Each surface of a texture is a producer for the same queue. */
    public Surface(SurfaceTexture surfaceTexture) {
        if (surfaceTexture == null) throw new IllegalArgumentException("surfaceTexture must not be null");
        mName = "SurfaceTexture";
        mWidth = surfaceTexture.mWidth;
        mHeight = surfaceTexture.mHeight;
        mNativeObject = surfaceTexture.getSurfaceHandle();
        mShared = true;
        setSize(mWidth, mHeight);
    }

    /** Hidden: a surface whose pictures an object of the framework takes (com.axrb.runtime.MediaHost.Queue). */
    public static Surface forConsumer(String name, int width, int height) {
        final Surface s = new Surface(name, width, height);
        s.setSize(width, height);
        return s;
    }

    /** Hidden: SurfaceTexture.setDefaultBufferSize. */
    public void setBufferSize(int width, int height) {
        setSize(width, height);
    }

    /** Hidden: creates a surface not attached to anything visible. */
    public Surface() {
        this("Surface", 0, 0);
    }

    private static long nativeCreate(String name, int width, int height) {
        synchronized (Surface.class) {
            return sNextHandle++;
        }
    }

    void setSize(int width, int height) {
        mWidth = width;
        mHeight = height;
        if (mNativeObject != 0) nativeSetSize(mNativeObject, width, height);
    }

    private static native void nativeSetSize(long handle, int width, int height);

    public boolean isValid() {
        return mNativeObject != 0;
    }

    /** Frame rate hints have no effect on the host. */
    public void setFrameRate(float frameRate, int compatibility) {}

    public void setFrameRate(float frameRate, int compatibility, int changeFrameRateStrategy) {}

    public void release() {
        if (mNativeObject != 0 && !mShared) nativeRelease(mNativeObject);
        mNativeObject = 0;
    }

    /** Hidden: the host handle that producers (MediaPlayer) draw into. */
    public long getNativeHandle() {
        return mNativeObject;
    }

    /**
     * Hidden (AXRB): copies the newest produced frame, scaled to width x height
     * RGBA, to native memory at dst when it is newer than serial. Returns the
     * serial of the newest frame.
     */
    public long readFrame(long dst, int width, int height, long serial) {
        return mNativeObject != 0 ? nativeReadFrame(mNativeObject, dst, width, height, serial) : serial;
    }

    private static native long nativeReadFrame(long handle, long dst, int width, int height, long serial);

    private static native void nativeRelease(long handle);

    /** Where the host shows the surface on the display (SurfaceView). */
    static native void nativeSetGeometry(long handle, int x, int y, int width, int height, boolean visible,
            boolean onTop);

    private static native void nativePostBitmap(long handle, long bitmap);

    // Software drawing: one buffer, kept between frames (content outside the
    // dirty rectangle stays, as on Android).
    private android.graphics.Bitmap mBuffer;
    private android.graphics.Canvas mLocked;

    public android.graphics.Canvas lockCanvas(android.graphics.Rect inOutDirty) {
        if (mNativeObject == 0) throw new IllegalStateException("Surface has already been released.");
        if (mLocked != null) throw new IllegalArgumentException("the surface is locked already");
        if (mWidth <= 0 || mHeight <= 0) throw new IllegalArgumentException("the surface has no size");
        if (mBuffer == null || mBuffer.getWidth() != mWidth || mBuffer.getHeight() != mHeight) {
            if (mBuffer != null) mBuffer.recycle();
            mBuffer = android.graphics.Bitmap.createBitmap(mWidth, mHeight, android.graphics.Bitmap.Config.ARGB_8888);
            if (inOutDirty != null) inOutDirty.set(0, 0, mWidth, mHeight);
        }
        mLocked = new android.graphics.Canvas(mBuffer);
        if (inOutDirty != null) mLocked.clipRect(inOutDirty);
        return mLocked;
    }

    /** The host draws on the CPU either way. */
    public android.graphics.Canvas lockHardwareCanvas() {
        return lockCanvas(null);
    }

    public void unlockCanvasAndPost(android.graphics.Canvas canvas) {
        if (canvas == null || canvas != mLocked) throw new IllegalArgumentException("canvas object must be the one locked");
        mLocked = null;
        if (mNativeObject != 0) nativePostBitmap(mNativeObject, mBuffer.getNativeInstance());
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(android.os.Parcel dest, int flags) {}

    public String toString() {
        return "Surface(name=" + mName + ")/@0x" + Long.toHexString(mNativeObject);
    }
}
