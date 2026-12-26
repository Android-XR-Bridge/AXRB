package android.media;

import android.graphics.ImageFormat;
import android.os.Handler;
import android.os.Looper;
import android.view.Surface;
import com.axrb.runtime.MediaHost;

/** Takes the pictures drawn to its surface: by a decoder, a canvas or a player. */
public class ImageReader implements AutoCloseable {
    public interface OnImageAvailableListener {
        void onImageAvailable(ImageReader reader);
    }

    private final int mWidth;
    private final int mHeight;
    private final int mFormat;
    private final int mMaxImages;
    private final long mUsage;
    private final Surface mSurface;
    private final MediaHost.Queue mQueue;
    private int mHeld;
    private OnImageAvailableListener mListener;
    private Handler mHandler;

    private ImageReader(int width, int height, int format, int maxImages, long usage) {
        if (width < 1 || height < 1) throw new IllegalArgumentException("The image dimensions must be positive");
        if (maxImages < 1) throw new IllegalArgumentException("Maximum outstanding image count must be at least 1");
        if (format == ImageFormat.NV21) throw new IllegalArgumentException("NV21 format is not supported");
        mWidth = width;
        mHeight = height;
        mFormat = format;
        mMaxImages = maxImages;
        mUsage = usage;
        mSurface = Surface.forConsumer("ImageReader", width, height);
        mQueue = new MediaHost.Queue(mSurface, maxImages, false, new Runnable() {
            @Override
            public void run() {
                arrived();
            }
        });
    }

    public static ImageReader newInstance(int width, int height, int format, int maxImages) {
        return new ImageReader(width, height, format, maxImages, 0);
    }

    public static ImageReader newInstance(int width, int height, int format, int maxImages, long usage) {
        return new ImageReader(width, height, format, maxImages, usage);
    }

    public static final class Builder {
        private final int mWidth;
        private final int mHeight;
        private int mMaxImages = 1;
        private int mFormat = ImageFormat.UNKNOWN;
        private long mUsage;

        public Builder(int width, int height) {
            mWidth = width;
            mHeight = height;
        }

        public Builder setMaxImages(int maxImages) {
            mMaxImages = maxImages;
            return this;
        }

        public Builder setUsage(long usage) {
            mUsage = usage;
            return this;
        }

        public Builder setImageFormat(int imageFormat) {
            mFormat = imageFormat;
            return this;
        }

        /** The formats of HardwareBuffer that images can have are those of PixelFormat, with the same values. */
        public Builder setDefaultHardwareBufferFormat(int hardwareBufferFormat) {
            mFormat = hardwareBufferFormat;
            return this;
        }

        public Builder setDefaultDataSpace(int dataSpace) {
            return this;
        }

        public ImageReader build() {
            return new ImageReader(mWidth, mHeight, mFormat == ImageFormat.UNKNOWN ? 1 : mFormat, mMaxImages, mUsage);
        }
    }

    private void arrived() {
        final OnImageAvailableListener listener;
        final Handler handler;
        synchronized (this) {
            listener = mListener;
            handler = mHandler;
        }
        if (listener == null) return;
        handler.post(new Runnable() {
            @Override
            public void run() {
                synchronized (ImageReader.this) {
                    if (listener != mListener) return;
                }
                listener.onImageAvailable(ImageReader.this);
            }
        });
    }

    public int getWidth() {
        return mWidth;
    }

    public int getHeight() {
        return mHeight;
    }

    public int getImageFormat() {
        return mFormat;
    }

    public int getHardwareBufferFormat() {
        return mFormat;
    }

    public int getDataSpace() {
        return 0;
    }

    public int getMaxImages() {
        return mMaxImages;
    }

    public long getUsage() {
        return mUsage;
    }

    public Surface getSurface() {
        return mSurface;
    }

    private Image acquire(boolean latest) {
        synchronized (this) {
            if (mHeld >= mMaxImages) {
                throw new IllegalStateException("maxImages (" + mMaxImages
                        + ") has already been acquired, call #close before acquiring more.");
            }
            mHeld++;
        }
        final long picture = mQueue.next(latest);
        if (picture == 0) {
            returned();
            return null;
        }
        return new HostImage(picture, mFormat, new Runnable() {
            @Override
            public void run() {
                returned();
            }
        });
    }

    private synchronized void returned() {
        mHeld--;
    }

    public Image acquireLatestImage() {
        return acquire(true);
    }

    public Image acquireNextImage() {
        return acquire(false);
    }

    public synchronized void setOnImageAvailableListener(OnImageAvailableListener listener, Handler handler) {
        if (listener != null) {
            final Looper own = handler != null ? handler.getLooper() : Looper.myLooper();
            if (own == null) throw new IllegalArgumentException("handler is null but the current thread is not a looper");
            mHandler = handler != null ? handler : new Handler(own);
        }
        mListener = listener;
    }

    public void discardFreeBuffers() {}

    public void close() {
        setOnImageAvailableListener(null, null);
        mQueue.close();
        mSurface.release();
    }
}
