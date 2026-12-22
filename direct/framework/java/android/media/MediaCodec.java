package android.media;

import android.hardware.HardwareBuffer;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PersistableBundle;
import android.view.Surface;
import com.axrb.runtime.MediaHost;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/** Decoders on the host's Media Foundation (src/hle/media/codec_session.h). There are no encoders and no DRM. */
public final class MediaCodec {
    public static final int BUFFER_FLAG_SYNC_FRAME = 1;
    public static final int BUFFER_FLAG_KEY_FRAME = 1;
    public static final int BUFFER_FLAG_CODEC_CONFIG = 2;
    public static final int BUFFER_FLAG_END_OF_STREAM = 4;
    public static final int BUFFER_FLAG_PARTIAL_FRAME = 8;
    public static final int BUFFER_FLAG_DECODE_ONLY = 32;
    public static final int CONFIGURE_FLAG_ENCODE = 1;
    public static final int CONFIGURE_FLAG_USE_BLOCK_MODEL = 2;
    public static final int CONFIGURE_FLAG_USE_CRYPTO_ASYNC = 4;
    public static final int CRYPTO_MODE_UNENCRYPTED = 0;
    public static final int CRYPTO_MODE_AES_CTR = 1;
    public static final int CRYPTO_MODE_AES_CBC = 2;
    public static final int INFO_TRY_AGAIN_LATER = -1;
    public static final int INFO_OUTPUT_FORMAT_CHANGED = -2;
    public static final int INFO_OUTPUT_BUFFERS_CHANGED = -3;
    public static final int VIDEO_SCALING_MODE_SCALE_TO_FIT = 1;
    public static final int VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING = 2;
    public static final String PARAMETER_KEY_HDR10_PLUS_INFO = "hdr10-plus-info";
    public static final String PARAMETER_KEY_LOW_LATENCY = "low-latency";
    public static final String PARAMETER_KEY_OFFSET_TIME = "time-offset-us";
    public static final String PARAMETER_KEY_REQUEST_SYNC_FRAME = "request-sync";
    public static final String PARAMETER_KEY_SUSPEND = "drop-input-frames";
    public static final String PARAMETER_KEY_SUSPEND_TIME = "drop-start-time-us";
    public static final String PARAMETER_KEY_TUNNEL_PEEK = "tunnel-peek";
    public static final String PARAMETER_KEY_VIDEO_BITRATE = "video-bitrate";

    public static final class BufferInfo {
        public int offset;
        public int size;
        public long presentationTimeUs;
        public int flags;

        public void set(int newOffset, int newSize, long newTimeUs, int newFlags) {
            offset = newOffset;
            size = newSize;
            presentationTimeUs = newTimeUs;
            flags = newFlags;
        }
    }

    public abstract static class Callback {
        public abstract void onInputBufferAvailable(MediaCodec codec, int index);

        public abstract void onOutputBufferAvailable(MediaCodec codec, int index, BufferInfo info);

        public abstract void onError(MediaCodec codec, CodecException e);

        public void onCryptoError(MediaCodec codec, CryptoException e) {
            throw new IllegalStateException("Client must override onCryptoError", e);
        }

        public abstract void onOutputFormatChanged(MediaCodec codec, MediaFormat format);
    }

    public interface OnFrameRenderedListener {
        void onFrameRendered(MediaCodec codec, long presentationTimeUs, long nanoTime);
    }

    public static final class CodecException extends IllegalStateException {
        public static final int ERROR_INSUFFICIENT_RESOURCE = 1100;
        public static final int ERROR_RECLAIMED = 1101;

        CodecException(String message) {
            super(message);
        }

        public boolean isTransient() {
            return false;
        }

        public boolean isRecoverable() {
            return true;
        }

        public int getErrorCode() {
            return 0x80000000;
        }

        public String getDiagnosticInfo() {
            return "android.media.MediaCodec.error_neg_2147483648";
        }
    }

    public static final class CryptoException extends RuntimeException {
        public static final int ERROR_NO_KEY = 1;
        public static final int ERROR_KEY_EXPIRED = 2;
        public static final int ERROR_RESOURCE_BUSY = 3;
        public static final int ERROR_INSUFFICIENT_OUTPUT_PROTECTION = 4;
        public static final int ERROR_SESSION_NOT_OPENED = 5;
        public static final int ERROR_UNSUPPORTED_OPERATION = 6;
        public static final int ERROR_INSUFFICIENT_SECURITY = 7;
        public static final int ERROR_FRAME_TOO_LARGE = 8;
        public static final int ERROR_LOST_STATE = 9;
        private final int mCode;

        public CryptoException(int errorCode, String detailMessage) {
            super(detailMessage);
            mCode = errorCode;
        }

        public int getErrorCode() {
            return mCode;
        }
    }

    public static final class CryptoInfo {
        public int numSubSamples;
        public int[] numBytesOfClearData;
        public int[] numBytesOfEncryptedData;
        public byte[] key;
        public byte[] iv;
        public int mode;
        private Pattern mPattern = new Pattern(0, 0);

        public static final class Pattern {
            private int mEncrypt;
            private int mSkip;

            public Pattern(int blocksToEncrypt, int blocksToSkip) {
                set(blocksToEncrypt, blocksToSkip);
            }

            public void set(int blocksToEncrypt, int blocksToSkip) {
                mEncrypt = blocksToEncrypt;
                mSkip = blocksToSkip;
            }

            public int getEncryptBlocks() {
                return mEncrypt;
            }

            public int getSkipBlocks() {
                return mSkip;
            }
        }

        public void set(int newNumSubSamples, int[] newNumBytesOfClearData, int[] newNumBytesOfEncryptedData,
                byte[] newKey, byte[] newIV, int newMode) {
            numSubSamples = newNumSubSamples;
            numBytesOfClearData = newNumBytesOfClearData;
            numBytesOfEncryptedData = newNumBytesOfEncryptedData;
            key = newKey;
            iv = newIV;
            mode = newMode;
            mPattern = new Pattern(0, 0);
        }

        public Pattern getPattern() {
            return new Pattern(mPattern.mEncrypt, mPattern.mSkip);
        }

        public void setPattern(Pattern newPattern) {
            mPattern = newPattern == null ? new Pattern(0, 0) : newPattern;
        }
    }

    private final MediaCodecInfo mInfo;
    private final String mMime;
    private long mCodec;
    private boolean mSurface;
    private boolean mRunning;
    private MediaFormat mInput;

    private Callback mCallback;
    private Handler mHandler;
    private Thread mEvents;
    // Counts flush, stop and release: callbacks of before are not delivered.
    private volatile int mGeneration;

    private OnFrameRenderedListener mRendered;
    private Handler mRenderedHandler;
    private final long[] mTimes = new long[64];  // of the buffers the app holds

    // getInputBuffers() and getOutputBuffers(): filled as buffers are dequeued.
    private ByteBuffer[] mInputBuffers;
    private ByteBuffer[] mOutputBuffers;

    private MediaCodec(MediaCodecInfo info) throws IOException {
        mInfo = info;
        mMime = info.getSupportedTypes()[0];
        mCodec = MediaHost.codecCreate(mMime);
        if (mCodec == 0) throw new IOException("Failed to initialize " + mMime);
    }

    public static MediaCodec createDecoderByType(String type) throws IOException {
        for (MediaCodecInfo info : MediaCodecList.all()) {
            if (info.getSupportedTypes()[0].equalsIgnoreCase(type)) return new MediaCodec(info);
        }
        throw new IllegalArgumentException("Failed to initialize " + type + ", error 0xfffffffe");
    }

    public static MediaCodec createEncoderByType(String type) throws IOException {
        throw new IllegalArgumentException("Failed to initialize " + type + ", error 0xfffffffe");
    }

    public static MediaCodec createByCodecName(String name) throws IOException {
        for (MediaCodecInfo info : MediaCodecList.all()) {
            if (info.getName().equals(name)) return new MediaCodec(info);
        }
        throw new IllegalArgumentException("Failed to initialize " + name + ", error 0xfffffffe");
    }

    private void check(boolean ok) {
        if (ok) return;
        if (mCodec == 0) throw new IllegalStateException("codec is released already");
        if (MediaHost.codecFailed(mCodec)) throw new CodecException("Error 0x80000000");
        throw new IllegalStateException("invalid state or buffer");
    }

    public void configure(MediaFormat format, Surface surface, MediaCrypto crypto, int flags) {
        if (crypto != null) throw new IllegalArgumentException("encrypted media is not supported");
        if ((flags & CONFIGURE_FLAG_ENCODE) != 0) throw new IllegalArgumentException("not an encoder");
        if (surface != null && !surface.isValid()) throw new IllegalArgumentException("The surface has been released");
        check(mCodec != 0 && !mRunning);
        final MediaFormat f = format == null ? new MediaFormat() : format;
        final int[] numbers = {f.getInteger(MediaFormat.KEY_WIDTH, 0), f.getInteger(MediaFormat.KEY_HEIGHT, 0),
                f.getInteger(MediaFormat.KEY_SAMPLE_RATE, 0), f.getInteger(MediaFormat.KEY_CHANNEL_COUNT, 0),
                f.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 0), f.getInteger(MediaFormat.KEY_IS_ADTS, 0)};
        final ArrayList<byte[]> csd = new ArrayList<byte[]>();
        for (int i = 0; f.getByteBuffer("csd-" + i) != null; i++) {
            final ByteBuffer b = f.getByteBuffer("csd-" + i).duplicate();
            b.rewind();
            final byte[] bytes = new byte[b.remaining()];
            b.get(bytes);
            csd.add(bytes);
        }
        if (!MediaHost.codecConfigure(mCodec, numbers, csd.toArray(new byte[0][]),
                    surface == null ? 0 : surface.getNativeHandle(), mCallback != null)) {
            throw new CodecException("cannot decode " + f);
        }
        mSurface = surface != null;
        mInput = new MediaFormat(f);
    }

    public void configure(MediaFormat format, Surface surface, int flags, MediaDescrambler descrambler) {
        if (descrambler != null) throw new IllegalArgumentException("encrypted media is not supported");
        configure(format, surface, (MediaCrypto) null, flags);
    }

    public void setOutputSurface(Surface surface) {
        if (surface == null || !surface.isValid()) throw new IllegalArgumentException("not a valid surface");
        check(MediaHost.codecSetSurface(mCodec, surface.getNativeHandle()));
    }

    public Surface createInputSurface() {
        throw new IllegalStateException("not an encoder");
    }

    public static Surface createPersistentInputSurface() {
        return new Surface();
    }

    public void setInputSurface(Surface surface) {
        throw new IllegalStateException("not an encoder");
    }

    public void signalEndOfInputStream() {
        throw new IllegalStateException("not an encoder");
    }

    public synchronized void start() {
        check(MediaHost.codecStart(mCodec));
        mRunning = true;
        if (mCallback != null && mEvents == null) {
            final long codec = mCodec;
            mEvents = new Thread("MediaCodec events") {
                @Override
                public void run() {
                    deliver(codec);
                }
            };
            mEvents.setDaemon(true);
            mEvents.start();
        }
    }

    private void deliver(long codec) {
        for (;;) {
            final long[] e = new long[5];
            final int generation = mGeneration;
            final int kind = MediaHost.codecNextEvent(codec, e);
            if (kind == MediaHost.EVENT_CLOSED) return;
            final MediaFormat format = kind == MediaHost.EVENT_FORMAT ? getOutputFormat() : null;
            mHandler.post(new Runnable() {
                @Override
                public void run() {
                    if (generation != mGeneration || mCallback == null) return;
                    final int index = (int) e[0];
                    switch (kind) {
                        case MediaHost.EVENT_INPUT:
                            mCallback.onInputBufferAvailable(MediaCodec.this, index);
                            break;
                        case MediaHost.EVENT_OUTPUT:
                            final BufferInfo info = new BufferInfo();
                            info.set((int) e[1], (int) e[2], e[3], (int) e[4]);
                            mTimes[index] = info.presentationTimeUs;
                            mCallback.onOutputBufferAvailable(MediaCodec.this, index, info);
                            break;
                        case MediaHost.EVENT_FORMAT:
                            mCallback.onOutputFormatChanged(MediaCodec.this, format);
                            break;
                        case MediaHost.EVENT_ERROR:
                            mCallback.onError(MediaCodec.this, new CodecException("Error 0x80000000"));
                            break;
                    }
                }
            });
        }
    }

    // The thread ends by itself with the codec's state; it may be the caller's.
    private void ended() {
        mGeneration++;
        mRunning = false;
        final Thread events = mEvents;
        mEvents = null;
        if (events != null && events != Thread.currentThread()) {
            try {
                events.join(1000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        mInputBuffers = null;
        mOutputBuffers = null;
    }

    public synchronized void stop() {
        check(MediaHost.codecStop(mCodec));
        ended();
    }

    public synchronized void flush() {
        // Twice: an event of before may be on its way to the handler.
        mGeneration++;
        check(MediaHost.codecFlush(mCodec));
        mGeneration++;
    }

    public synchronized void reset() {
        check(mCodec != 0);
        MediaHost.codecRelease(mCodec);
        ended();
        mCallback = null;
        mCodec = MediaHost.codecCreate(mMime);
    }

    public synchronized void release() {
        if (mCodec == 0) return;
        final long codec = mCodec;
        mCodec = 0;
        MediaHost.codecRelease(codec);
        ended();
    }

    // --- input ---

    public int dequeueInputBuffer(long timeoutUs) {
        check(mRunning && mCallback == null);
        final int index = MediaHost.codecDequeueInput(mCodec, timeoutUs);
        if (index < 0) check(!MediaHost.codecFailed(mCodec));
        if (index >= 0 && mInputBuffers != null) mInputBuffers[index] = getInputBuffer(index);
        return index;
    }

    public ByteBuffer getInputBuffer(int index) {
        check(mRunning);
        return MediaHost.nativeOrder(MediaHost.codecInputBuffer(mCodec, index));
    }

    public ByteBuffer[] getInputBuffers() {
        check(mRunning && mCallback == null);
        if (mInputBuffers == null) mInputBuffers = new ByteBuffer[8];
        return mInputBuffers;
    }

    public Image getInputImage(int index) {
        return null;
    }

    public void queueInputBuffer(int index, int offset, int size, long presentationTimeUs, int flags)
            throws CryptoException {
        check(MediaHost.codecQueueInput(mCodec, index, offset, size, presentationTimeUs, flags));
    }

    public void queueSecureInputBuffer(int index, int offset, CryptoInfo info, long presentationTimeUs, int flags)
            throws CryptoException {
        int size = 0;
        for (int i = 0; i < info.numSubSamples; i++) {
            if (info.numBytesOfClearData != null) size += info.numBytesOfClearData[i];
            if (info.numBytesOfEncryptedData != null) {
                if (info.numBytesOfEncryptedData[i] != 0 && info.mode != CRYPTO_MODE_UNENCRYPTED) {
                    throw new CryptoException(CryptoException.ERROR_NO_KEY, "Crypto key not available");
                }
                size += info.numBytesOfEncryptedData[i];
            }
        }
        queueInputBuffer(index, offset, size, presentationTimeUs, flags);
    }

    // --- output ---

    public int dequeueOutputBuffer(BufferInfo info, long timeoutUs) {
        check(mRunning && mCallback == null);
        final long[] b = new long[4];
        final int index = MediaHost.codecDequeueOutput(mCodec, b, timeoutUs);
        if (index == INFO_TRY_AGAIN_LATER) check(!MediaHost.codecFailed(mCodec));
        if (index >= 0) {
            info.set((int) b[0], (int) b[1], b[2], (int) b[3]);
            mTimes[index] = info.presentationTimeUs;
            if (mOutputBuffers != null) mOutputBuffers[index] = getOutputBuffer(index);
        }
        return index;
    }

    public ByteBuffer getOutputBuffer(int index) {
        check(mRunning);
        return mSurface ? null : MediaHost.nativeOrder(MediaHost.codecOutputBuffer(mCodec, index));
    }

    public ByteBuffer[] getOutputBuffers() {
        check(mRunning && mCallback == null);
        if (mOutputBuffers == null) mOutputBuffers = new ByteBuffer[16];
        return mOutputBuffers;
    }

    public Image getOutputImage(int index) {
        check(mRunning);
        final long picture = mSurface ? 0 : MediaHost.codecPicture(mCodec, index);
        return picture == 0 ? null : new HostImage(picture, android.graphics.ImageFormat.YUV_420_888, null);
    }

    public void releaseOutputBuffer(int index, boolean render) {
        releaseOutput(index, render, 0);
    }

    public void releaseOutputBuffer(int index, long renderTimestampNs) {
        releaseOutput(index, true, renderTimestampNs);
    }

    private void releaseOutput(int index, boolean render, final long showAtNs) {
        final long time = index >= 0 && index < mTimes.length ? mTimes[index] : 0;
        check(MediaHost.codecReleaseOutput(mCodec, index, render, showAtNs));
        final OnFrameRenderedListener listener = mRendered;
        if (!render || !mSurface || listener == null) return;
        final long now = System.nanoTime();
        final long shown = Math.max(now, showAtNs);
        mRenderedHandler.postDelayed(new Runnable() {
            @Override
            public void run() {
                listener.onFrameRendered(MediaCodec.this, time, shown);
            }
        }, Math.min(1000, (shown - now) / 1000000));
    }

    public MediaFormat getOutputFormat() {
        final int[] f = MediaHost.codecOutputFormat(mCodec);
        check(f != null);
        final MediaFormat out;
        if (mMime.startsWith("video/")) {
            out = MediaFormat.createVideoFormat("video/raw", f[0], f[1]);
            out.setInteger(MediaFormat.KEY_STRIDE, f[2]);
            out.setInteger(MediaFormat.KEY_SLICE_HEIGHT, f[3]);
            out.setInteger(MediaFormat.KEY_COLOR_FORMAT,
                    mSurface ? MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface : f[4]);
            out.setInteger("crop-left", f[5]);
            out.setInteger("crop-top", f[6]);
            out.setInteger("crop-right", f[7]);
            out.setInteger("crop-bottom", f[8]);
            if (mInput != null && mInput.containsKey(MediaFormat.KEY_ROTATION)) {
                out.setInteger(MediaFormat.KEY_ROTATION, mInput.getInteger(MediaFormat.KEY_ROTATION));
            }
        } else {
            out = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_RAW, f[9], f[10]);
            out.setInteger(MediaFormat.KEY_PCM_ENCODING, f[11]);
        }
        return out;
    }

    public MediaFormat getOutputFormat(int index) {
        return getOutputFormat();
    }

    public MediaFormat getInputFormat() {
        check(mInput != null);
        return new MediaFormat(mInput);
    }

    // --- the rest ---

    public void setCallback(Callback cb) {
        setCallback(cb, null);
    }

    public void setCallback(Callback cb, Handler handler) {
        check(mCodec != 0 && !mRunning);
        mCallback = cb;
        if (handler != null) {
            mHandler = handler;
        } else {
            final Looper own = Looper.myLooper();
            mHandler = new Handler(own != null ? own : Looper.getMainLooper());
        }
    }

    public void setOnFrameRenderedListener(OnFrameRenderedListener listener, Handler handler) {
        final Looper own = Looper.myLooper();
        mRenderedHandler = handler != null ? handler : new Handler(own != null ? own : Looper.getMainLooper());
        mRendered = listener;
    }

    public void setVideoScalingMode(int mode) {}

    public void setParameters(Bundle params) {}

    public String getName() {
        return mInfo.getName();
    }

    public String getCanonicalName() {
        return mInfo.getName();
    }

    public MediaCodecInfo getCodecInfo() {
        return mInfo;
    }

    public PersistableBundle getMetrics() {
        return new PersistableBundle();
    }

    public List<String> getSupportedVendorParameters() {
        return Collections.emptyList();
    }

    public static Image mapHardwareBuffer(HardwareBuffer hardwareBuffer) {
        throw new IllegalArgumentException("the buffer cannot be mapped");
    }
}
