package android.media;

import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Handler;
import android.os.Looper;
import com.axrb.runtime.MediaHost;
import java.nio.ByteBuffer;
import java.util.Collections;
import java.util.List;

/** The PC's microphone (src/hle/media/pcm_recorder.h). As on a device, apps need to declare RECORD_AUDIO. */
public class AudioRecord implements AudioRouting {
    public static final int ERROR = -1;
    public static final int ERROR_BAD_VALUE = -2;
    public static final int ERROR_DEAD_OBJECT = -6;
    public static final int ERROR_INVALID_OPERATION = -3;
    public static final int READ_BLOCKING = 0;
    public static final int READ_NON_BLOCKING = 1;
    public static final int RECORDSTATE_RECORDING = 3;
    public static final int RECORDSTATE_STOPPED = 1;
    public static final int STATE_INITIALIZED = 1;
    public static final int STATE_UNINITIALIZED = 0;
    public static final int SUCCESS = 0;

    public interface OnRecordPositionUpdateListener {
        void onMarkerReached(AudioRecord recorder);

        void onPeriodicNotification(AudioRecord recorder);
    }

    private static int sNextSession = 1000;

    private final int mSource;
    private final int mRate;
    private final int mChannelMask;
    private final int mChannels;
    private final int mEncoding;
    private final int mFrameBytes;
    private final int mFrames;
    private final int mSession;
    private final AudioFormat mFormat;
    private long mRecorder;
    private volatile int mRecordState = RECORDSTATE_STOPPED;

    private OnRecordPositionUpdateListener mListener;
    private Handler mHandler;
    private int mMarker;
    private int mPeriod;
    private long mBase;
    private Thread mNotifier;

    public AudioRecord(int audioSource, int sampleRateInHz, int channelConfig, int audioFormat, int bufferSizeInBytes) {
        this(audioSource, new AudioFormat.Builder().setSampleRate(sampleRateInHz)
                .setEncoding(audioFormat == AudioFormat.ENCODING_DEFAULT ? AudioFormat.ENCODING_PCM_16BIT : audioFormat)
                .setChannelMask(mask(channelConfig)).build(), bufferSizeInBytes);
    }

    private AudioRecord(int source, AudioFormat format, int bytes) {
        mSource = source;
        mFormat = format;
        mRate = format.getSampleRate() == 0 ? 48000 : format.getSampleRate();
        mChannelMask = format.getChannelMask();
        mChannels = channels(format);
        mEncoding = format.getEncoding();
        if (AudioFormat.sampleBytes(mEncoding) == 0) throw new IllegalArgumentException("Unsupported encoding " + mEncoding);
        if (mRate < 4000 || mRate > 192000) throw new IllegalArgumentException(mRate + "Hz is not a supported sample rate.");
        mFrameBytes = AudioFormat.sampleBytes(mEncoding) * mChannels;
        if (bytes < 1 || bytes % mFrameBytes != 0) throw new IllegalArgumentException("Invalid audio buffer size " + bytes);
        mFrames = bytes / mFrameBytes;
        synchronized (AudioRecord.class) {
            mSession = sNextSession++;
        }
        if (allowed()) mRecorder = MediaHost.recordCreate(mRate, mChannels, mEncoding);
    }

    public static class Builder {
        private int mSource = MediaRecorder.AudioSource.DEFAULT;
        private AudioFormat mFormat;
        private int mBytes;

        public Builder setAudioSource(int source) {
            mSource = source;
            return this;
        }

        public Builder setContext(Context context) {
            return this;
        }

        public Builder setAudioFormat(AudioFormat format) {
            if (format == null) throw new IllegalArgumentException("Illegal null AudioFormat argument");
            mFormat = format;
            return this;
        }

        public Builder setBufferSizeInBytes(int bufferSizeInBytes) {
            if (bufferSizeInBytes <= 0) throw new IllegalArgumentException("Invalid buffer size " + bufferSizeInBytes);
            mBytes = bufferSizeInBytes;
            return this;
        }

        public Builder setPrivacySensitive(boolean privacySensitive) {
            return this;
        }

        public Builder setMaxSharedAudioHistoryMillis(long maxSharedAudioHistoryMillis) {
            return this;
        }

        public AudioRecord build() {
            AudioFormat.Builder format = mFormat == null ? new AudioFormat.Builder() : new AudioFormat.Builder(mFormat);
            if (mFormat == null || mFormat.getEncoding() == AudioFormat.ENCODING_INVALID
                    || mFormat.getEncoding() == AudioFormat.ENCODING_DEFAULT) {
                format.setEncoding(AudioFormat.ENCODING_PCM_16BIT);
            }
            if (mFormat == null || (mFormat.getChannelMask() == 0 && mFormat.getChannelIndexMask() == 0)) {
                format.setChannelMask(AudioFormat.CHANNEL_IN_MONO);
            }
            AudioFormat f = format.build();
            int rate = f.getSampleRate() == 0 ? 48000 : f.getSampleRate();
            int bytes = mBytes != 0 ? mBytes : rate / 10 * channels(f) * AudioFormat.sampleBytes(f.getEncoding());
            AudioRecord record = new AudioRecord(mSource, f, bytes);
            if (record.getState() == STATE_UNINITIALIZED) {
                throw new UnsupportedOperationException("Cannot create AudioRecord");
            }
            return record;
        }
    }

    private static int mask(int config) {
        return config == AudioFormat.CHANNEL_IN_DEFAULT || config == 2 /* CHANNEL_CONFIGURATION_MONO */
                ? AudioFormat.CHANNEL_IN_MONO : config == 3 ? AudioFormat.CHANNEL_IN_STEREO : config;
    }

    private static int channels(AudioFormat format) {
        int mask = format.getChannelIndexMask() != 0 ? format.getChannelIndexMask() : format.getChannelMask();
        return Math.max(1, Math.min(8, Integer.bitCount(mask)));
    }

    private static boolean allowed() {
        Context app = android.app.ActivityThread.currentApplication();
        if (app == null) return true;
        try {
            String[] requested = app.getPackageManager()
                    .getPackageInfo(app.getPackageName(), PackageManager.GET_PERMISSIONS).requestedPermissions;
            for (String name : requested == null ? new String[0] : requested) {
                if (name.equals("android.permission.RECORD_AUDIO")) return true;
            }
        } catch (PackageManager.NameNotFoundException e) {
            return true;
        }
        android.util.Log.e("AudioRecord", "the app does not declare RECORD_AUDIO");
        return false;
    }

    public static int getMinBufferSize(int sampleRateInHz, int channelConfig, int audioFormat) {
        int bytes = AudioFormat.sampleBytes(audioFormat == AudioFormat.ENCODING_DEFAULT ? AudioFormat.ENCODING_PCM_16BIT : audioFormat);
        int channels = Integer.bitCount(mask(channelConfig));
        if (bytes == 0 || channels == 0 || channels > 8 || sampleRateInHz < 4000 || sampleRateInHz > 192000) return ERROR_BAD_VALUE;
        return (sampleRateInHz / 25 + 1) * channels * bytes; // 40 ms
    }

    public int getState() {
        return mRecorder == 0 ? STATE_UNINITIALIZED : STATE_INITIALIZED;
    }

    public int getRecordingState() {
        return mRecordState;
    }

    public int getAudioSource() {
        return mSource;
    }

    public int getSampleRate() {
        return mRate;
    }

    public int getAudioFormat() {
        return mEncoding;
    }

    public int getChannelConfiguration() {
        return mChannelMask;
    }

    public int getChannelCount() {
        return mChannels;
    }

    public AudioFormat getFormat() {
        return mFormat;
    }

    public int getBufferSizeInFrames() {
        return mFrames;
    }

    public int getAudioSessionId() {
        return mSession;
    }

    public boolean isPrivacySensitive() {
        return false;
    }

    public void startRecording() {
        if (mRecorder == 0) throw new IllegalStateException("startRecording() called on an uninitialized AudioRecord.");
        synchronized (this) {
            mRecordState = RECORDSTATE_RECORDING;
            mBase = MediaHost.recordPosition(mRecorder, null);
            MediaHost.recordRun(mRecorder, true);
            startNotifier();
        }
    }

    public void startRecording(android.media.MediaSyncEvent syncEvent) {
        startRecording();
    }

    public void stop() {
        if (mRecorder == 0) throw new IllegalStateException("stop() called on an uninitialized AudioRecord.");
        synchronized (this) {
            mRecordState = RECORDSTATE_STOPPED;
            MediaHost.recordRun(mRecorder, false);
        }
    }

    public void release() {
        synchronized (this) {
            mRecordState = RECORDSTATE_STOPPED;
            if (mRecorder != 0) MediaHost.recordRelease(mRecorder);
            mRecorder = 0;
        }
    }

    @Override
    protected void finalize() {
        release();
    }

    private int read(ByteBuffer direct, Object array, int offset, int size, int mode, int unit) {
        if (mRecorder == 0) return ERROR_INVALID_OPERATION;
        if (mode != READ_BLOCKING && mode != READ_NON_BLOCKING) return ERROR_BAD_VALUE;
        int got = MediaHost.recordRead(mRecorder, direct, array, offset * unit, size * unit / mFrameBytes * mFrameBytes,
                mode == READ_BLOCKING);
        return got < 0 ? got : got / unit;
    }

    public int read(byte[] audioData, int offsetInBytes, int sizeInBytes) {
        return read(audioData, offsetInBytes, sizeInBytes, READ_BLOCKING);
    }

    public int read(byte[] audioData, int offsetInBytes, int sizeInBytes, int readMode) {
        if (mEncoding == AudioFormat.ENCODING_PCM_FLOAT) return ERROR_INVALID_OPERATION;
        if (bad(audioData == null ? -1 : audioData.length, offsetInBytes, sizeInBytes)) return ERROR_BAD_VALUE;
        return read(null, audioData, offsetInBytes, sizeInBytes, readMode, 1);
    }

    public int read(short[] audioData, int offsetInShorts, int sizeInShorts) {
        return read(audioData, offsetInShorts, sizeInShorts, READ_BLOCKING);
    }

    public int read(short[] audioData, int offsetInShorts, int sizeInShorts, int readMode) {
        if (mEncoding != AudioFormat.ENCODING_PCM_16BIT) return ERROR_INVALID_OPERATION;
        if (bad(audioData == null ? -1 : audioData.length, offsetInShorts, sizeInShorts)) return ERROR_BAD_VALUE;
        return read(null, audioData, offsetInShorts, sizeInShorts, readMode, 2);
    }

    public int read(float[] audioData, int offsetInFloats, int sizeInFloats, int readMode) {
        if (mEncoding != AudioFormat.ENCODING_PCM_FLOAT) return ERROR_INVALID_OPERATION;
        if (bad(audioData == null ? -1 : audioData.length, offsetInFloats, sizeInFloats)) return ERROR_BAD_VALUE;
        return read(null, audioData, offsetInFloats, sizeInFloats, readMode, 4);
    }

    public int read(ByteBuffer audioBuffer, int sizeInBytes) {
        return read(audioBuffer, sizeInBytes, READ_BLOCKING);
    }

    /** From the buffer's start, whatever its position is, as Android does. */
    public int read(ByteBuffer audioBuffer, int sizeInBytes, int readMode) {
        if (audioBuffer == null || sizeInBytes < 0 || !audioBuffer.isDirect()) return ERROR_BAD_VALUE;
        return read(audioBuffer, null, 0, Math.min(sizeInBytes, audioBuffer.capacity()), readMode, 1);
    }

    private static boolean bad(int length, int offset, int size) {
        return offset < 0 || size < 0 || offset > length - size;
    }

    public int getTimestamp(AudioTimestamp outTimestamp, int timebase) {
        if (outTimestamp == null || (timebase != AudioTimestamp.TIMEBASE_BOOTTIME && timebase != AudioTimestamp.TIMEBASE_MONOTONIC)) {
            throw new IllegalArgumentException();
        }
        if (mRecordState != RECORDSTATE_RECORDING) return ERROR_INVALID_OPERATION;
        long[] time = new long[1];
        outTimestamp.framePosition = MediaHost.recordPosition(mRecorder, time);
        outTimestamp.nanoTime = time[0];
        return SUCCESS;
    }

    // --- marks and periods ---

    public void setRecordPositionUpdateListener(OnRecordPositionUpdateListener listener) {
        setRecordPositionUpdateListener(listener, null);
    }

    public synchronized void setRecordPositionUpdateListener(OnRecordPositionUpdateListener listener, Handler handler) {
        mListener = listener;
        Looper looper = Looper.myLooper() != null ? Looper.myLooper() : Looper.getMainLooper();
        mHandler = listener == null ? null : handler != null ? handler : new Handler(looper);
        startNotifier();
    }

    public synchronized int setNotificationMarkerPosition(int markerInFrames) {
        if (mRecorder == 0) return ERROR_INVALID_OPERATION;
        mMarker = markerInFrames;
        startNotifier();
        return SUCCESS;
    }

    public synchronized int getNotificationMarkerPosition() {
        return mMarker;
    }

    public synchronized int setPositionNotificationPeriod(int periodInFrames) {
        if (mRecorder == 0) return ERROR_INVALID_OPERATION;
        mPeriod = periodInFrames;
        startNotifier();
        return SUCCESS;
    }

    public synchronized int getPositionNotificationPeriod() {
        return mPeriod;
    }

    private synchronized void startNotifier() {
        if (mNotifier != null || mListener == null || mRecordState != RECORDSTATE_RECORDING || (mMarker == 0 && mPeriod == 0)) return;
        mNotifier = new Thread(this::notifyPositions, "AudioRecord");
        mNotifier.setDaemon(true);
        mNotifier.start();
    }

    private void notifyPositions() {
        long seen = 0;
        while (true) {
            synchronized (this) {
                if (mListener == null || mRecordState != RECORDSTATE_RECORDING) {
                    mNotifier = null;
                    return;
                }
                long now = MediaHost.recordPosition(mRecorder, null) - mBase;
                OnRecordPositionUpdateListener listener = mListener;
                if (mMarker > 0 && seen < mMarker && now >= mMarker) mHandler.post(() -> listener.onMarkerReached(this));
                for (long n = mPeriod > 0 ? now / mPeriod - seen / mPeriod : 0; n > 0; n--) {
                    mHandler.post(() -> listener.onPeriodicNotification(this));
                }
                seen = now;
            }
            try {
                Thread.sleep(5);
            } catch (InterruptedException e) {
                return;
            }
        }
    }

    // --- where the sound comes from ---

    private AudioDeviceInfo mPreferred;

    @Override
    public boolean setPreferredDevice(AudioDeviceInfo deviceInfo) {
        if (deviceInfo != null && !deviceInfo.isSource()) return false;
        mPreferred = deviceInfo;
        return true;
    }

    @Override
    public AudioDeviceInfo getPreferredDevice() {
        return mPreferred;
    }

    @Override
    public AudioDeviceInfo getRoutedDevice() {
        return new AudioManager(null).getDevices(AudioManager.GET_DEVICES_INPUTS)[0];
    }

    @Override
    public void addOnRoutingChangedListener(AudioRouting.OnRoutingChangedListener listener, Handler handler) {}

    @Override
    public void removeOnRoutingChangedListener(AudioRouting.OnRoutingChangedListener listener) {}

    public List<MicrophoneInfo> getActiveMicrophones() {
        return Collections.emptyList();
    }

    public boolean setPreferredMicrophoneDirection(int direction) {
        return false;
    }

    public boolean setPreferredMicrophoneFieldDimension(float zoom) {
        return false;
    }
}
