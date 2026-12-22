package android.media;

import android.graphics.ImageFormat;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import com.axrb.runtime.MediaHost;
import java.nio.ByteBuffer;

/** Hidden: a picture of the host as an Image (MediaCodec.getOutputImage, ImageReader). */
final class HostImage extends Image {
    private long mPicture;
    private final int mFormat;
    private final int mWidth;
    private final int mHeight;
    private final boolean mYuv;
    private final long[] mInfo = new long[9];
    private long mTimestamp;
    private Plane[] mPlanes;
    private Runnable mClosed;

    /** Takes the picture. `closed` runs once, when the image is given back. */
    HostImage(long picture, int format, Runnable closed) {
        mPicture = picture;
        mClosed = closed;
        MediaHost.pictureInfo(picture, mInfo);
        mYuv = format != PixelFormat.RGBA_8888 && format != PixelFormat.RGBX_8888 && mInfo[8] != 0;
        mFormat = format;
        mWidth = (int) (mYuv ? mInfo[0] : mInfo[4]);
        mHeight = (int) (mYuv ? mInfo[1] : mInfo[5]);
        // What was drawn to show at a time carries that time, other pictures the stream's.
        mTimestamp = mInfo[7] != 0 ? mInfo[7] : mInfo[6] * 1000;
        if (mYuv) setCropRect(new Rect((int) mInfo[2], (int) mInfo[3], (int) (mInfo[2] + mInfo[4]), (int) (mInfo[3] + mInfo[5])));
    }

    private void check() {
        if (mPicture == 0) throw new IllegalStateException("Image is already closed");
    }

    long picture() {
        check();
        return mPicture;
    }

    @Override
    public int getFormat() {
        check();
        return mFormat;
    }

    @Override
    public int getWidth() {
        check();
        return mWidth;
    }

    @Override
    public int getHeight() {
        check();
        return mHeight;
    }

    @Override
    public long getTimestamp() {
        check();
        return mTimestamp;
    }

    @Override
    public void setTimestamp(long timestamp) {
        check();
        mTimestamp = timestamp;
    }

    private static final class HostPlane extends Plane {
        private final ByteBuffer mBuffer;
        private final int mRow;
        private final int mPixel;

        HostPlane(ByteBuffer bytes, int offset, int size, int row, int pixel) {
            bytes.limit(offset + size).position(offset);
            mBuffer = MediaHost.nativeOrder(bytes.slice());
            bytes.clear();
            mRow = row;
            mPixel = pixel;
        }

        @Override
        public int getRowStride() {
            return mRow;
        }

        @Override
        public int getPixelStride() {
            return mPixel;
        }

        @Override
        public ByteBuffer getBuffer() {
            return mBuffer;
        }
    }

    @Override
    public synchronized Plane[] getPlanes() {
        check();
        if (mPlanes != null) return mPlanes;
        if (mFormat == ImageFormat.PRIVATE) return mPlanes = new Plane[0];
        if (!mYuv) {
            final ByteBuffer rgba = MediaHost.pictureBytes(mPicture, true);
            return mPlanes = new Plane[] {new HostPlane(rgba, 0, rgba.capacity(), 4 * mWidth, 4)};
        }
        final ByteBuffer b = MediaHost.pictureBytes(mPicture, false);
        final int luma = mWidth * mHeight;
        final int row = (mWidth + 1) / 2 * 2;
        final int chroma = row * ((mHeight + 1) / 2);
        return mPlanes = new Plane[] {new HostPlane(b, 0, luma, mWidth, 1), new HostPlane(b, luma, chroma - 1, row, 2),
                       new HostPlane(b, luma + 1, chroma - 1, row, 2)};
    }

    private android.hardware.HardwareBuffer mHardware;

    @Override
    public synchronized android.hardware.HardwareBuffer getHardwareBuffer() {
        check();
        if (mHardware == null) mHardware = android.hardware.HardwareBuffer.ofPicture(mPicture, mYuv);
        return mHardware;
    }

    @Override
    public void close() {
        final Runnable closed;
        synchronized (this) {
            if (mPicture == 0) return;
            MediaHost.pictureRelease(mPicture);
            mPicture = 0;
            mPlanes = null;
            closed = mClosed;
            mClosed = null;
        }
        if (closed != null) closed.run();
    }
}
