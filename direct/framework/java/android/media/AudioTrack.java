package android.media;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.PersistableBundle;
import com.axrb.runtime.MediaHost;
import java.nio.ByteBuffer;
import java.util.concurrent.Executor;

/** PCM sound on the PC's output device (src/hle/media/pcm_track.h). Compressed formats are not passed through. */
public class AudioTrack implements AudioRouting {
    public static final int DUAL_MONO_MODE_LL = 2;
    public static final int DUAL_MONO_MODE_LR = 1;
    public static final int DUAL_MONO_MODE_OFF = 0;
    public static final int DUAL_MONO_MODE_RR = 3;
    public static final int ENCAPSULATION_METADATA_TYPE_DVB_AD_DESCRIPTOR = 2;
    public static final int ENCAPSULATION_METADATA_TYPE_FRAMEWORK_TUNER = 1;
    public static final int ENCAPSULATION_METADATA_TYPE_SUPPLEMENTARY_AUDIO_PLACEMENT = 3;
    public static final int ENCAPSULATION_MODE_ELEMENTARY_STREAM = 1;
    public static final int ENCAPSULATION_MODE_NONE = 0;
    public static final int ERROR = -1;
    public static final int ERROR_BAD_VALUE = -2;
    public static final int ERROR_DEAD_OBJECT = -6;
    public static final int ERROR_INVALID_OPERATION = -3;
    public static final int MODE_STATIC = 0;
    public static final int MODE_STREAM = 1;
    public static final int PERFORMANCE_MODE_LOW_LATENCY = 1;
    public static final int PERFORMANCE_MODE_NONE = 0;
    public static final int PERFORMANCE_MODE_POWER_SAVING = 2;
    public static final int PLAYSTATE_PAUSED = 2;
    public static final int PLAYSTATE_PLAYING = 3;
    public static final int PLAYSTATE_STOPPED = 1;
    public static final int STATE_INITIALIZED = 1;
    public static final int STATE_NO_STATIC_DATA = 2;
    public static final int STATE_UNINITIALIZED = 0;
    public static final int SUCCESS = 0;
    public static final int SUPPLEMENTARY_AUDIO_PLACEMENT_LEFT = 1;
    public static final int SUPPLEMENTARY_AUDIO_PLACEMENT_NORMAL = 0;
    public static final int SUPPLEMENTARY_AUDIO_PLACEMENT_RIGHT = 2;
    public static final int WRITE_BLOCKING = 0;
    public static final int WRITE_NON_BLOCKING = 1;

    public interface OnPlaybackPositionUpdateListener {
        void onMarkerReached(AudioTrack track);

        void onPeriodicNotification(AudioTrack track);
    }

    public abstract static class StreamEventCallback {
        public void onTearDown(AudioTrack track) {}

        public void onPresentationEnded(AudioTrack track) {}

        public void onDataRequest(AudioTrack track, int sizeInFrames) {}
    }

    private static int sNextSession = 100;

    private final AudioAttributes mAttributes;
    private final int mEncoding;
    private final int mChannelMask;
    private final int mChannels;
    private final int mFrameBytes;
    private final int mRate;
    private final int mMode;
    private final int mSession;
    private final int mFrames;
    private final int mPerformance;
    private final long[] mTime = new long[1];
    private long mTrack;
    private int mState;
    private int mPlayState = PLAYSTATE_STOPPED;
    private int mPlaybackRate;
    private PlaybackParams mParams = new PlaybackParams().allowDefaults();

    public AudioTrack(int streamType, int sampleRateInHz, int channelConfig, int audioFormat, int bufferSizeInBytes,
            int mode) {
        this(streamType, sampleRateInHz, channelConfig, audioFormat, bufferSizeInBytes, mode, 0);
    }

    public AudioTrack(int streamType, int sampleRateInHz, int channelConfig, int audioFormat, int bufferSizeInBytes,
            int mode, int sessionId) {
        this(new AudioAttributes.Builder().setLegacyStreamType(streamType).build(),
                new AudioFormat.Builder().setChannelMask(channelConfig).setEncoding(audioFormat)
                        .setSampleRate(sampleRateInHz).build(),
                bufferSizeInBytes, mode, sessionId);
    }

    public AudioTrack(AudioAttributes attributes, AudioFormat format, int bufferSizeInBytes, int mode, int sessionId) {
        this(attributes, format, bufferSizeInBytes, mode, sessionId, PERFORMANCE_MODE_NONE);
    }

    private AudioTrack(AudioAttributes attributes, AudioFormat format, int bytes, int mode, int session, int performance) {
        if (attributes == null) throw new IllegalArgumentException("Illegal null AudioAttributes");
        if (format == null) throw new IllegalArgumentException("Illegal null AudioFormat");
        if (mode != MODE_STREAM && mode != MODE_STATIC) throw new IllegalArgumentException("Invalid mode.");
        mAttributes = attributes;
        mEncoding = format.getEncoding();
        mChannels = format.getChannelCount();
        mChannelMask = format.getChannelMask();
        mRate = format.getSampleRate() == 0 ? 48000 : format.getSampleRate();
        if (AudioFormat.sampleBytes(mEncoding) == 0) throw new IllegalArgumentException("Unsupported encoding " + mEncoding);
        if (mChannels < 1 || mChannels > 8) throw new IllegalArgumentException("Unsupported channel configuration.");
        mFrameBytes = AudioFormat.sampleBytes(mEncoding) * mChannels;
        if (bytes < 1 || (mode == MODE_STATIC && bytes % mFrameBytes != 0)) {
            throw new IllegalArgumentException("Invalid audio buffer size.");
        }
        mMode = mode;
        mPerformance = performance;
        mPlaybackRate = mRate;
        // A stream's buffer is at least what getMinBufferSize says.
        mFrames = Math.max(bytes / mFrameBytes, mode == MODE_STATIC ? 1 : minFrames(mRate));
        synchronized (AudioTrack.class) {
            mSession = session > 0 ? session : sNextSession++;
        }
        mTrack = MediaHost.trackCreate(mRate, mChannels, mEncoding, mFrames * mFrameBytes, mode == MODE_STATIC);
        mState = mTrack == 0 ? STATE_UNINITIALIZED : mode == MODE_STATIC ? STATE_NO_STATIC_DATA : STATE_INITIALIZED;
    }

    public static class Builder {
        private AudioAttributes mAttributes;
        private AudioFormat mFormat;
        private int mBytes;
        private int mMode = MODE_STREAM;
        private int mSession;
        private int mPerformance = PERFORMANCE_MODE_NONE;

        public Builder setContext(Context context) {
            return this;
        }

        public Builder setAudioAttributes(AudioAttributes attributes) {
            if (attributes == null) throw new IllegalArgumentException("Illegal null AudioAttributes argument");
            mAttributes = attributes;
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

        public Builder setEncapsulationMode(int encapsulationMode) {
            return this;
        }

        public Builder setTransferMode(int mode) {
            mMode = mode;
            return this;
        }

        public Builder setSessionId(int sessionId) {
            mSession = sessionId;
            return this;
        }

        public Builder setPerformanceMode(int performanceMode) {
            mPerformance = performanceMode;
            return this;
        }

        public Builder setOffloadedPlayback(boolean offload) {
            if (offload) throw new UnsupportedOperationException("offloaded playback is not supported");
            return this;
        }

        public AudioTrack build() {
            final AudioFormat format = mFormat != null ? mFormat
                    : new AudioFormat.Builder().setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).setSampleRate(48000).build();
            final int bytes = mBytes > 0 ? mBytes
                    : minFrames(format.getSampleRate() == 0 ? 48000 : format.getSampleRate()) * format.getFrameSizeInBytes();
            final AudioTrack track;
            try {
                track = new AudioTrack(mAttributes != null ? mAttributes : new AudioAttributes.Builder().build(), format,
                        bytes, mMode, mSession, mPerformance);
            } catch (IllegalArgumentException e) {
                throw new UnsupportedOperationException(e.getMessage());
            }
            if (track.getState() == STATE_UNINITIALIZED) throw new UnsupportedOperationException("Cannot create AudioTrack");
            return track;
        }
    }

    private static int minFrames(int rate) {
        return Math.max(1, rate / 25);  // 40 ms
    }

    public static int getMinBufferSize(int sampleRateInHz, int channelConfig, int audioFormat) {
        final int channels = AudioFormat.channels(channelConfig);
        final int bytes = AudioFormat.sampleBytes(audioFormat);
        if (channels < 1 || channels > 8 || bytes == 0 || sampleRateInHz < 4000 || sampleRateInHz > 768000) return ERROR_BAD_VALUE;
        return minFrames(sampleRateInHz) * channels * bytes;
    }

    public static int getNativeOutputSampleRate(int streamType) {
        return 48000;
    }

    public static float getMinVolume() {
        return 0;
    }

    public static float getMaxVolume() {
        return 1;
    }

    public static boolean isDirectPlaybackSupported(AudioFormat format, AudioAttributes attributes) {
        return false;
    }

    public static boolean isOffloadedPlaybackSupported(AudioFormat format, AudioAttributes attributes) {
        return false;
    }

    // --- state ---

    public int getState() {
        return mState;
    }

    protected void setState(int state) {
        mState = state;
    }

    public int getPlayState() {
        return mPlayState;
    }

    public int getSampleRate() {
        return mRate;
    }

    public int getAudioFormat() {
        return mEncoding;
    }

    public AudioFormat getFormat() {
        return new AudioFormat.Builder().setEncoding(mEncoding).setSampleRate(mRate).setChannelMask(mChannelMask).build();
    }

    public AudioAttributes getAudioAttributes() {
        return mAttributes;
    }

    public int getStreamType() {
        return AudioManager.STREAM_MUSIC;
    }

    public int getChannelConfiguration() {
        return mChannelMask;
    }

    public int getChannelCount() {
        return mChannels;
    }

    public int getBufferSizeInFrames() {
        return mFrames;
    }

    public int setBufferSizeInFrames(int bufferSizeInFrames) {
        return bufferSizeInFrames < 0 ? ERROR_BAD_VALUE : mFrames;
    }

    public int getBufferCapacityInFrames() {
        return mFrames;
    }

    public int getStartThresholdInFrames() {
        return 1;
    }

    public int setStartThresholdInFrames(int startThresholdInFrames) {
        return 1;
    }

    public int getUnderrunCount() {
        return 0;
    }

    public int getPerformanceMode() {
        return mPerformance;
    }

    public int getAudioSessionId() {
        return mSession;
    }

    public boolean isOffloadedPlayback() {
        return false;
    }

    public PersistableBundle getMetrics() {
        return new PersistableBundle();
    }

    // --- playing ---

    private void needInitialized(String what) {
        if (mState != STATE_INITIALIZED) throw new IllegalStateException(what + " called on uninitialized AudioTrack.");
    }

    public synchronized void play() {
        needInitialized("play()");
        // A stream that was stopped starts over at frame 0.
        MediaHost.trackCommand(mTrack, MediaHost.TRACK_PLAY);
        mPlayState = PLAYSTATE_PLAYING;
    }

    public synchronized void pause() {
        needInitialized("pause()");
        MediaHost.trackCommand(mTrack, MediaHost.TRACK_PAUSE);
        mPlayState = PLAYSTATE_PAUSED;
    }

    public synchronized void stop() {
        needInitialized("stop()");
        MediaHost.trackCommand(mTrack, MediaHost.TRACK_STOP);
        mPlayState = PLAYSTATE_STOPPED;
    }

    public synchronized void flush() {
        if (mState == STATE_INITIALIZED && mPlayState != PLAYSTATE_PLAYING) {
            MediaHost.trackCommand(mTrack, MediaHost.TRACK_FLUSH);
        }
    }

    public void release() {
        final long track;
        synchronized (this) {
            track = mTrack;
            mTrack = 0;
            mState = STATE_UNINITIALIZED;
            mPlayState = PLAYSTATE_STOPPED;
        }
        MediaHost.trackRelease(track);
        stopNotifications();
    }

    @Override
    protected void finalize() {
        MediaHost.trackRelease(mTrack);
    }

    /** `offset` and `size` in elements of `unit` bytes; the elements taken, or an ERROR_*. */
    private int write(Object array, int length, int unit, int offset, int size, boolean blocking) {
        if (mState == STATE_UNINITIALIZED) return ERROR_INVALID_OPERATION;
        if (array == null || offset < 0 || size < 0 || offset + size < 0 || offset + size > length) return ERROR_BAD_VALUE;
        return wrote(MediaHost.trackWrite(mTrack, null, array, offset * unit, size * unit, blocking), unit);
    }

    private int wrote(int bytes, int unit) {
        if (bytes < 0) return bytes;
        if (bytes > 0 && mState == STATE_NO_STATIC_DATA) mState = STATE_INITIALIZED;
        return bytes / unit;
    }

    public int write(byte[] audioData, int offsetInBytes, int sizeInBytes) {
        return write(audioData, offsetInBytes, sizeInBytes, WRITE_BLOCKING);
    }

    public int write(byte[] audioData, int offsetInBytes, int sizeInBytes, int writeMode) {
        return write(audioData, audioData == null ? 0 : audioData.length, 1, offsetInBytes, sizeInBytes, writeMode == WRITE_BLOCKING);
    }

    public int write(short[] audioData, int offsetInShorts, int sizeInShorts) {
        return write(audioData, offsetInShorts, sizeInShorts, WRITE_BLOCKING);
    }

    public int write(short[] audioData, int offsetInShorts, int sizeInShorts, int writeMode) {
        if (mEncoding == AudioFormat.ENCODING_PCM_FLOAT) return ERROR_INVALID_OPERATION;
        return write(audioData, audioData == null ? 0 : audioData.length, 2, offsetInShorts, sizeInShorts, writeMode == WRITE_BLOCKING);
    }

    public int write(float[] audioData, int offsetInFloats, int sizeInFloats, int writeMode) {
        if (mEncoding != AudioFormat.ENCODING_PCM_FLOAT) return ERROR_INVALID_OPERATION;
        return write(audioData, audioData == null ? 0 : audioData.length, 4, offsetInFloats, sizeInFloats, writeMode == WRITE_BLOCKING);
    }

    public int write(ByteBuffer audioData, int sizeInBytes, int writeMode) {
        if (mState == STATE_UNINITIALIZED) return ERROR_INVALID_OPERATION;
        if (audioData == null || sizeInBytes < 0 || sizeInBytes > audioData.remaining()) return ERROR_BAD_VALUE;
        final boolean blocking = writeMode == WRITE_BLOCKING;
        final int n = audioData.isDirect()
                ? wrote(MediaHost.trackWrite(mTrack, audioData, null, audioData.position(), sizeInBytes, blocking), 1)
                : write(audioData.array(), audioData.array().length, 1, audioData.arrayOffset() + audioData.position(), sizeInBytes, blocking);
        if (n > 0) audioData.position(audioData.position() + n);
        return n;
    }

    /** With the time each buffer belongs to, which only tunneled video needs. */
    public int write(ByteBuffer audioData, int sizeInBytes, int writeMode, long timestamp) {
        return write(audioData, sizeInBytes, writeMode);
    }

    public int reloadStaticData() {
        return mMode == MODE_STATIC && MediaHost.trackSeek(mTrack, 0) ? SUCCESS : ERROR_INVALID_OPERATION;
    }

    // --- position ---

    public int getPlaybackHeadPosition() {
        return (int) MediaHost.trackPosition(mTrack, null);
    }

    public boolean getTimestamp(AudioTimestamp timestamp) {
        if (timestamp == null) throw new IllegalArgumentException();
        synchronized (mTime) {
            mTime[0] = 0;
            final long frames = MediaHost.trackPosition(mTrack, mTime);
            if (frames <= 0 || mTime[0] == 0) return false;
            timestamp.framePosition = frames;
            timestamp.nanoTime = mTime[0];
        }
        return true;
    }

    public int setPlaybackHeadPosition(int positionInFrames) {
        if (mMode != MODE_STATIC || mPlayState == PLAYSTATE_PLAYING) return ERROR_INVALID_OPERATION;
        return MediaHost.trackSeek(mTrack, positionInFrames) ? SUCCESS : ERROR_BAD_VALUE;
    }

    public int setLoopPoints(int startInFrames, int endInFrames, int loopCount) {
        if (mMode != MODE_STATIC || mPlayState == PLAYSTATE_PLAYING) return ERROR_INVALID_OPERATION;
        if (loopCount != 0 && (startInFrames < 0 || startInFrames >= endInFrames || endInFrames > mFrames)) return ERROR_BAD_VALUE;
        MediaHost.trackLoop(mTrack, startInFrames, endInFrames, loopCount);
        return SUCCESS;
    }

    // --- volume and speed ---

    public int setStereoVolume(float leftGain, float rightGain) {
        if (mState == STATE_UNINITIALIZED) return ERROR_INVALID_OPERATION;
        MediaHost.trackVolume(mTrack, clamp(leftGain), clamp(rightGain));
        return SUCCESS;
    }

    private static float clamp(float gain) {
        return gain >= 0 ? Math.min(gain, 1) : 0;
    }

    public int setVolume(float gain) {
        return setStereoVolume(gain, gain);
    }

    private void updateRate() {
        MediaHost.trackRate(mTrack, (double) mPlaybackRate / mRate * mParams.getSpeed());
    }

    public int getPlaybackRate() {
        return mPlaybackRate;
    }

    public int setPlaybackRate(int sampleRateInHz) {
        if (sampleRateInHz <= 0) return ERROR_BAD_VALUE;
        mPlaybackRate = sampleRateInHz;
        updateRate();
        return SUCCESS;
    }

    public PlaybackParams getPlaybackParams() {
        return mParams.copy();
    }

    /** The speed changes the pitch with it. */
    public void setPlaybackParams(PlaybackParams params) {
        if (params == null) throw new IllegalArgumentException("params is null");
        mParams = params.copy().allowDefaults();
        updateRate();
    }

    // --- notifications: polled, a few milliseconds late at most ---

    private OnPlaybackPositionUpdateListener mListener;
    private Handler mHandler;
    private int mMarker;
    private int mPeriod;
    private boolean mMarkerTold = true;
    private long mPeriodic;
    private Runnable mPoll;

    public void setPlaybackPositionUpdateListener(OnPlaybackPositionUpdateListener listener) {
        setPlaybackPositionUpdateListener(listener, null);
    }

    public synchronized void setPlaybackPositionUpdateListener(OnPlaybackPositionUpdateListener listener, Handler handler) {
        stopNotifications();
        mListener = listener;
        if (listener == null) return;
        final Looper own = Looper.myLooper();
        mHandler = handler != null ? handler : new Handler(own != null ? own : Looper.getMainLooper());
        mPoll = new Runnable() {
            @Override
            public void run() {
                poll(this);
            }
        };
        mHandler.post(mPoll);
    }

    private synchronized void stopNotifications() {
        if (mPoll != null) mHandler.removeCallbacks(mPoll);
        mPoll = null;
    }

    private void poll(Runnable poll) {
        boolean marker = false;
        int periods = 0;
        synchronized (this) {
            if (poll != mPoll || mTrack == 0) return;
            final long at = MediaHost.trackPosition(mTrack, null);
            if (!mMarkerTold && mMarker > 0 && at >= mMarker) marker = mMarkerTold = true;
            if (mPeriod > 0) {
                if (at < mPeriodic) mPeriodic = 0;
                periods = (int) Math.min(8, (at - mPeriodic) / mPeriod);
                mPeriodic += (long) periods * mPeriod;
            }
            mHandler.postDelayed(poll, 5);
        }
        if (marker) mListener.onMarkerReached(this);
        for (int i = 0; i < periods; i++) mListener.onPeriodicNotification(this);
    }

    public synchronized int setNotificationMarkerPosition(int markerInFrames) {
        mMarker = markerInFrames;
        mMarkerTold = false;
        return SUCCESS;
    }

    public int getNotificationMarkerPosition() {
        return mMarker;
    }

    public synchronized int setPositionNotificationPeriod(int periodInFrames) {
        mPeriod = periodInFrames;
        mPeriodic = MediaHost.trackPosition(mTrack, null);
        return SUCCESS;
    }

    public int getPositionNotificationPeriod() {
        return mPeriod;
    }

    // --- without effect here ---

    public int attachAuxEffect(int effectId) {
        return SUCCESS;
    }

    public int setAuxEffectSendLevel(float level) {
        return SUCCESS;
    }

    public void setOffloadDelayPadding(int delayInFrames, int paddingInFrames) {}

    public void setOffloadEndOfStream() {}

    public void registerStreamEventCallback(Executor executor, StreamEventCallback eventCallback) {}

    public void unregisterStreamEventCallback(StreamEventCallback eventCallback) {}

    @Override
    public boolean setPreferredDevice(AudioDeviceInfo deviceInfo) {
        return true;
    }

    @Override
    public AudioDeviceInfo getPreferredDevice() {
        return null;
    }

    @Override
    public AudioDeviceInfo getRoutedDevice() {
        return new AudioDeviceInfo();
    }

    @Override
    public void addOnRoutingChangedListener(AudioRouting.OnRoutingChangedListener listener, Handler handler) {}

    @Override
    public void removeOnRoutingChangedListener(AudioRouting.OnRoutingChangedListener listener) {}
}
