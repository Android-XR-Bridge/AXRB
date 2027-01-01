package android.media;

import android.graphics.Rect;
import android.hardware.HardwareBuffer;
import java.nio.ByteBuffer;

public abstract class Image implements AutoCloseable {
    public abstract static class Plane {
        protected Plane() {}

        public abstract int getRowStride();

        public abstract int getPixelStride();

        public abstract ByteBuffer getBuffer();
    }

    private Rect mCrop;

    protected Image() {}

    public abstract int getFormat();

    public abstract int getWidth();

    public abstract int getHeight();

    public abstract long getTimestamp();

    public void setTimestamp(long timestamp) {}

    public int getDataSpace() {
        return 0;
    }

    public void setDataSpace(int dataSpace) {}

    /** The image's pixels as a buffer for the GPU, null when it has none. */
    public HardwareBuffer getHardwareBuffer() {
        return null;
    }

    public Rect getCropRect() {
        return mCrop == null ? new Rect(0, 0, getWidth(), getHeight()) : new Rect(mCrop);
    }

    public void setCropRect(Rect cropRect) {
        mCrop = cropRect == null ? null : new Rect(cropRect);
    }

    public abstract Plane[] getPlanes();

    public abstract void close();
}
