package android.hardware;

import android.os.Parcel;
import android.os.Parcelable;

/** An AHardwareBuffer of the host (src/hle/media/hardware_buffer.h). */
public final class HardwareBuffer implements Parcelable, AutoCloseable {
    public static final int BLOB = 33;
    public static final int DS_24UI8 = 50;
    public static final int DS_FP32UI8 = 52;
    public static final int D_16 = 48;
    public static final int D_24 = 49;
    public static final int D_FP32 = 51;
    public static final int RGBA_10101010 = 59;
    public static final int RGBA_1010102 = 43;
    public static final int RGBA_8888 = 1;
    public static final int RGBA_FP16 = 22;
    public static final int RGBX_8888 = 2;
    public static final int RGB_565 = 4;
    public static final int RGB_888 = 3;
    public static final int RG_1616 = 58;
    public static final int R_16 = 57;
    public static final int R_8 = 56;
    public static final int S_UI8 = 53;
    public static final long USAGE_COMPOSER_OVERLAY = 2048L;
    public static final long USAGE_CPU_READ_OFTEN = 3L;
    public static final long USAGE_CPU_READ_RARELY = 2L;
    public static final long USAGE_CPU_WRITE_OFTEN = 48L;
    public static final long USAGE_CPU_WRITE_RARELY = 32L;
    public static final long USAGE_FRONT_BUFFER = 4294967296L;
    public static final long USAGE_GPU_COLOR_OUTPUT = 512L;
    public static final long USAGE_GPU_CUBE_MAP = 33554432L;
    public static final long USAGE_GPU_DATA_BUFFER = 16777216L;
    public static final long USAGE_GPU_MIPMAP_COMPLETE = 67108864L;
    public static final long USAGE_GPU_SAMPLED_IMAGE = 256L;
    public static final long USAGE_PROTECTED_CONTENT = 16384L;
    public static final long USAGE_SENSOR_DIRECT_DATA = 8388608L;
    public static final long USAGE_VIDEO_ENCODE = 65536L;
    public static final int YCBCR_420_888 = 35;
    public static final int YCBCR_P010 = 54;
    public static final int YCBCR_P210 = 60;

    public static final Parcelable.Creator<HardwareBuffer> CREATOR = null;

    private long mNativeObject;  // AHardwareBuffer*, one reference
    private final int[] mInfo = new int[4];
    private final long mUsage;

    private HardwareBuffer(long buffer) {
        mNativeObject = buffer;
        mUsage = nativeInfo(buffer, mInfo);
    }

    public static HardwareBuffer create(int width, int height, int format, int layers, long usage) {
        if (width <= 0 || height <= 0 || layers <= 0) throw new IllegalArgumentException("Invalid size");
        final long buffer = nativeCreate(width, height, format, layers, usage);
        if (buffer == 0) throw new IllegalArgumentException("Failed to create a HardwareBuffer: format " + format);
        return new HardwareBuffer(buffer);
    }

    public static boolean isSupported(int width, int height, int format, int layers, long usage) {
        return width > 0 && height > 0 && layers > 0 && nativeIsSupported(format, layers);
    }

    /** Hidden: a buffer with a picture's pixels (com.axrb.runtime.MediaHost). */
    public static HardwareBuffer ofPicture(long picture, boolean yuv) {
        final long buffer = nativeOfPicture(picture, yuv);
        return buffer == 0 ? null : new HardwareBuffer(buffer);
    }

    /** Hidden: AHardwareBuffer_toHardwareBuffer. Takes a reference of its own. */
    static HardwareBuffer ofNative(long buffer) {
        nativeAcquire(buffer);
        return new HardwareBuffer(buffer);
    }

    private static native long nativeCreate(int width, int height, int format, int layers, long usage);

    private static native boolean nativeIsSupported(int format, int layers);

    private static native long nativeOfPicture(long picture, boolean yuv);

    private static native void nativeAcquire(long buffer);

    private static native void nativeRelease(long buffer);

    /** Width, height, format, layers; returns the usage. */
    private static native long nativeInfo(long buffer, int[] out);

    private int info(int index) {
        if (mNativeObject == 0) throw new IllegalStateException("This HardwareBuffer has been closed");
        return mInfo[index];
    }

    public int getWidth() {
        return info(0);
    }

    public int getHeight() {
        return info(1);
    }

    public int getFormat() {
        return info(2);
    }

    public int getLayers() {
        return info(3);
    }

    public long getUsage() {
        info(0);
        return mUsage;
    }

    public long getId() {
        info(0);
        return mNativeObject;
    }

    @Override
    public synchronized void close() {
        if (mNativeObject != 0) nativeRelease(mNativeObject);
        mNativeObject = 0;
    }

    public boolean isClosed() {
        return mNativeObject == 0;
    }

    @Override
    protected void finalize() {
        close();
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel dest, int flags) {
        throw new UnsupportedOperationException();
    }
}
