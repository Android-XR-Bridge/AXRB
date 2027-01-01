package android.media;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.os.PersistableBundle;
import android.view.Surface;
import android.view.SurfaceHolder;
import com.axrb.runtime.MediaHost;
import java.io.FileDescriptor;
import java.io.IOException;
import java.net.HttpCookie;
import java.util.List;
import java.util.Map;

/** Plays files, streams and app data: MediaPlayback does the work, this class keeps the documented states. */
public class MediaPlayer implements AudioRouting {
    public static final int MEDIA_ERROR_UNKNOWN = 1;
    public static final int MEDIA_ERROR_SERVER_DIED = 100;
    public static final int MEDIA_ERROR_NOT_VALID_FOR_PROGRESSIVE_PLAYBACK = 200;
    public static final int MEDIA_ERROR_IO = -1004;
    public static final int MEDIA_ERROR_MALFORMED = -1007;
    public static final int MEDIA_ERROR_UNSUPPORTED = -1010;
    public static final int MEDIA_ERROR_TIMED_OUT = -110;
    public static final int MEDIA_INFO_UNKNOWN = 1;
    public static final int MEDIA_INFO_STARTED_AS_NEXT = 2;
    public static final int MEDIA_INFO_VIDEO_RENDERING_START = 3;
    public static final int MEDIA_INFO_VIDEO_TRACK_LAGGING = 700;
    public static final int MEDIA_INFO_BUFFERING_START = 701;
    public static final int MEDIA_INFO_BUFFERING_END = 702;
    public static final int MEDIA_INFO_BAD_INTERLEAVING = 800;
    public static final int MEDIA_INFO_NOT_SEEKABLE = 801;
    public static final int MEDIA_INFO_METADATA_UPDATE = 802;
    public static final int MEDIA_INFO_AUDIO_NOT_PLAYING = 804;
    public static final int MEDIA_INFO_VIDEO_NOT_PLAYING = 805;
    public static final int MEDIA_INFO_UNSUPPORTED_SUBTITLE = 901;
    public static final int MEDIA_INFO_SUBTITLE_TIMED_OUT = 902;
    public static final String MEDIA_MIMETYPE_TEXT_SUBRIP = "application/x-subrip";
    public static final int SEEK_PREVIOUS_SYNC = 0;
    public static final int SEEK_NEXT_SYNC = 1;
    public static final int SEEK_CLOSEST_SYNC = 2;
    public static final int SEEK_CLOSEST = 3;
    public static final int VIDEO_SCALING_MODE_SCALE_TO_FIT = 1;
    public static final int VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING = 2;

    public interface OnPreparedListener {
        void onPrepared(MediaPlayer mp);
    }

    public interface OnCompletionListener {
        void onCompletion(MediaPlayer mp);
    }

    public interface OnBufferingUpdateListener {
        void onBufferingUpdate(MediaPlayer mp, int percent);
    }

    public interface OnVideoSizeChangedListener {
        void onVideoSizeChanged(MediaPlayer mp, int width, int height);
    }

    public interface OnErrorListener {
        boolean onError(MediaPlayer mp, int what, int extra);
    }

    public interface OnInfoListener {
        boolean onInfo(MediaPlayer mp, int what, int extra);
    }

    public interface OnSeekCompleteListener {
        void onSeekComplete(MediaPlayer mp);
    }

    public interface OnMediaTimeDiscontinuityListener {
        void onMediaTimeDiscontinuity(MediaPlayer mp, MediaTimestamp mts);
    }

    private enum State { IDLE, INITIALIZED, PREPARING, PREPARED, STARTED, PAUSED, STOPPED, COMPLETED, ERROR, END }

    private final Handler mHandler;
    private State mState = State.IDLE;
    private long mExtractor;
    private MediaPlayback mPlayback;
    private Surface mSurface;
    private boolean mLooping;
    private float mLeft = 1;
    private float mRight = 1;
    private int mSession;
    private AudioAttributes mAttributes;
    private PlaybackParams mParams = new PlaybackParams().allowDefaults();
    private MediaPlayer mNext;

    private OnErrorListener mOnError;
    private OnCompletionListener mOnCompletion;
    private OnPreparedListener mOnPrepared;
    private OnVideoSizeChangedListener mOnVideoSize;
    private OnSeekCompleteListener mOnSeekComplete;
    private OnInfoListener mOnInfo;
    private OnBufferingUpdateListener mOnBuffering;

    public MediaPlayer() {
        final Looper own = Looper.myLooper();
        mHandler = new Handler(own != null ? own : Looper.getMainLooper());
    }

    public MediaPlayer(Context context) {
        this();
    }

    public static MediaPlayer create(Context context, Uri uri) {
        return create(context, uri, null);
    }

    public static MediaPlayer create(Context context, Uri uri, SurfaceHolder holder) {
        return create(context, uri, holder, null, 0);
    }

    public static MediaPlayer create(Context context, Uri uri, SurfaceHolder holder, AudioAttributes attributes, int session) {
        final MediaPlayer mp = new MediaPlayer();
        try {
            mp.setDataSource(context, uri);
            if (attributes != null) mp.setAudioAttributes(attributes);
            if (session > 0) mp.setAudioSessionId(session);
            if (holder != null) mp.setDisplay(holder);
            mp.prepare();
            return mp;
        } catch (IOException | RuntimeException e) {
            mp.release();
            return null;
        }
    }

    public static MediaPlayer create(Context context, int resid) {
        return create(context, resid, null, 0);
    }

    public static MediaPlayer create(Context context, int resid, AudioAttributes attributes, int session) {
        final MediaPlayer mp = new MediaPlayer();
        try (AssetFileDescriptor afd = context.getResources().openRawResourceFd(resid)) {
            if (afd == null) return null;
            mp.setDataSource(afd);
            if (attributes != null) mp.setAudioAttributes(attributes);
            if (session > 0) mp.setAudioSessionId(session);
            mp.prepare();
            return mp;
        } catch (IOException | RuntimeException e) {
            mp.release();
            return null;
        }
    }

    private void need(boolean ok, String what) {
        if (!ok) throw new IllegalStateException(what + " called in state " + mState);
    }

    private boolean prepared() {
        switch (mState) {
            case PREPARED:
            case STARTED:
            case PAUSED:
            case COMPLETED:
                return true;
            default:
                return false;
        }
    }

    // --- the source ---

    private synchronized void source(long extractor) {
        if (mState != State.IDLE) MediaHost.extractorRelease(extractor);
        need(mState == State.IDLE, "setDataSource");
        mExtractor = extractor;
        mState = State.INITIALIZED;
    }

    public void setDataSource(Context context, Uri uri) throws IOException {
        source(MediaSource.open(context, uri));
    }

    public void setDataSource(Context context, Uri uri, Map<String, String> headers) throws IOException {
        setDataSource(context, uri);
    }

    public void setDataSource(Context context, Uri uri, Map<String, String> headers, List<HttpCookie> cookies)
            throws IOException {
        setDataSource(context, uri);
    }

    // An address is opened by prepare(), which may take its time.
    private String mAddress;

    public void setDataSource(String path) throws IOException {
        if (path != null && path.startsWith("http")) {
            synchronized (this) {
                need(mState == State.IDLE, "setDataSource");
                mAddress = path;
                mState = State.INITIALIZED;
            }
            return;
        }
        source(MediaSource.open(path));
    }

    public void setDataSource(AssetFileDescriptor afd) throws IOException {
        source(MediaSource.open(afd));
    }

    public void setDataSource(FileDescriptor fd) throws IOException {
        source(MediaSource.open(fd, 0, -1));
    }

    public void setDataSource(FileDescriptor fd, long offset, long length) throws IOException {
        source(MediaSource.open(fd, offset, length));
    }

    public void setDataSource(MediaDataSource dataSource) {
        try {
            source(MediaSource.open(dataSource));
        } catch (IOException e) {
            throw new IllegalArgumentException(e);
        }
    }

    public void setDisplay(SurfaceHolder sh) {
        setSurface(sh != null ? sh.getSurface() : null);
    }

    public synchronized void setSurface(Surface surface) {
        mSurface = surface;
        if (mPlayback != null) mPlayback.setSurface(handle(surface));
    }

    private static long handle(Surface surface) {
        return surface != null ? surface.getNativeHandle() : 0;
    }

    // --- preparing ---

    /** Decoders and sound of the source, or null. */
    private MediaPlayback open() {
        final long extractor;
        final String address;
        synchronized (this) {
            extractor = mExtractor;
            address = mAddress;
            mExtractor = 0;
        }
        final long opened = extractor != 0 ? extractor : address != null ? MediaHost.extractorOpen(address) : 0;
        return opened == 0 ? null : MediaPlayback.open(this, opened);
    }

    /** False when the player was reset or released meanwhile, or the media cannot be played. */
    private synchronized boolean opened(MediaPlayback playback) {
        if (mState != State.PREPARING) {
            if (playback != null) playback.release();
            return false;
        }
        if (playback == null) {
            mState = State.ERROR;
            return false;
        }
        mPlayback = playback;
        playback.setSurface(handle(mSurface));
        playback.setVolume(mLeft, mRight);
        playback.setSpeed(mParams.getSpeed());
        playback.setLooping(mLooping);
        mState = State.PREPARED;
        return true;
    }

    private synchronized void preparing() {
        need(mState == State.INITIALIZED || mState == State.STOPPED, "prepare");
        if (mPlayback != null) {  // stopped: starts over
            final MediaPlayback again = mPlayback;
            again.seek(0, SEEK_PREVIOUS_SYNC, false);
        }
        mState = State.PREPARING;
    }

    private void prepareNow() throws IOException {
        final MediaPlayback had;
        synchronized (this) {
            had = mPlayback;
            if (had != null) mState = State.PREPARED;
        }
        if (had == null && !opened(open())) throw new IOException("Prepare failed.: status=0x1");
        final int width = getVideoWidth();
        if (width > 0) post(EVENT_SIZE, width, getVideoHeight());
    }

    public void prepare() throws IOException {
        preparing();
        prepareNow();
    }

    public void prepareAsync() {
        preparing();
        final Thread thread = new Thread("MediaPlayer prepare") {
            @Override
            public void run() {
                try {
                    prepareNow();
                    if (mAddress != null) post(EVENT_BUFFERING, 100, 0);
                    post(EVENT_PREPARED, 0, 0);
                } catch (IOException e) {
                    synchronized (MediaPlayer.this) {
                        if (mState != MediaPlayer.State.ERROR) return;
                    }
                    post(EVENT_ERROR, MEDIA_ERROR_UNKNOWN, MEDIA_ERROR_UNSUPPORTED);
                }
            }
        };
        thread.setDaemon(true);
        thread.start();
    }

    // --- playing ---

    public synchronized void start() {
        need(prepared(), "start");
        if (mState == State.COMPLETED) mPlayback.seek(0, SEEK_PREVIOUS_SYNC, false);
        mState = State.STARTED;
        mPlayback.play(true);
    }

    public synchronized void pause() {
        need(mState == State.STARTED || mState == State.PAUSED || mState == State.COMPLETED, "pause");
        if (mState != State.STARTED) return;
        mState = State.PAUSED;
        mPlayback.play(false);
    }

    public synchronized void stop() {
        need(prepared() || mState == State.STOPPED, "stop");
        mState = State.STOPPED;
        mPlayback.play(false);
    }

    public void reset() {
        final MediaPlayback playback;
        synchronized (this) {
            need(mState != State.END, "reset");
            playback = mPlayback;
            mPlayback = null;
            MediaHost.extractorRelease(mExtractor);
            mExtractor = 0;
            mAddress = null;
            mState = State.IDLE;
        }
        mHandler.removeCallbacksAndMessages(this);
        if (playback != null) playback.release();
    }

    public void release() {
        synchronized (this) {
            if (mState == State.END) return;
        }
        reset();
        synchronized (this) {
            mState = State.END;
            mSurface = null;
            mOnError = null;
            mOnCompletion = null;
            mOnPrepared = null;
            mOnVideoSize = null;
            mOnSeekComplete = null;
            mOnInfo = null;
            mOnBuffering = null;
        }
    }

    public void seekTo(int msec) {
        seekTo(msec, SEEK_PREVIOUS_SYNC);
    }

    public synchronized void seekTo(long msec, int mode) {
        if (mode < SEEK_PREVIOUS_SYNC || mode > SEEK_CLOSEST) throw new IllegalArgumentException("Illegal seek mode: " + mode);
        need(prepared(), "seekTo");
        if (mState == State.COMPLETED) mState = State.PAUSED;
        mPlayback.seek(Math.max(0, msec) * 1000, mode, true);
    }

    public synchronized boolean isPlaying() {
        need(mState != State.END, "isPlaying");
        return mState == State.STARTED;
    }

    public synchronized int getCurrentPosition() {
        need(mState != State.END, "getCurrentPosition");
        return mPlayback != null ? (int) (mPlayback.position() / 1000) : 0;
    }

    public synchronized MediaTimestamp getTimestamp() {
        if (mPlayback == null) return null;
        return new MediaTimestamp(mPlayback.position(), System.nanoTime(), mState == State.STARTED ? mParams.getSpeed() : 0);
    }

    public synchronized int getDuration() {
        need(mState != State.END, "getDuration");
        return mPlayback != null && mPlayback.duration() > 0 ? (int) (mPlayback.duration() / 1000) : -1;
    }

    public synchronized int getVideoWidth() {
        return mPlayback != null ? mPlayback.width() : 0;
    }

    public synchronized int getVideoHeight() {
        return mPlayback != null ? mPlayback.height() : 0;
    }

    public synchronized void setLooping(boolean looping) {
        mLooping = looping;
        if (mPlayback != null) mPlayback.setLooping(looping);
    }

    public boolean isLooping() {
        return mLooping;
    }

    public synchronized void setVolume(float leftVolume, float rightVolume) {
        mLeft = leftVolume;
        mRight = rightVolume;
        if (mPlayback != null) mPlayback.setVolume(leftVolume, rightVolume);
    }

    /** A speed other than 0 starts a player that is ready; 0 pauses it. The pitch changes with the speed. */
    public synchronized void setPlaybackParams(PlaybackParams params) {
        need(mState != State.IDLE && mState != State.STOPPED && mState != State.END, "setPlaybackParams");
        if (!params.hasSpeed()) return;
        final float speed = params.getSpeed();
        if (speed < 0) throw new IllegalArgumentException("speed must not be negative");
        if (speed == 0) {
            if (mState == State.STARTED) pause();
            return;
        }
        mParams = params.copy().allowDefaults();
        if (mPlayback != null) mPlayback.setSpeed(speed);
        if (mState == State.PREPARED || mState == State.PAUSED) start();
    }

    public synchronized PlaybackParams getPlaybackParams() {
        return mParams.copy();
    }

    public synchronized void setNextMediaPlayer(MediaPlayer next) {
        mNext = next;
    }

    // --- tracks ---

    public static class TrackInfo {
        public static final int MEDIA_TRACK_TYPE_UNKNOWN = 0;
        public static final int MEDIA_TRACK_TYPE_VIDEO = 1;
        public static final int MEDIA_TRACK_TYPE_AUDIO = 2;
        public static final int MEDIA_TRACK_TYPE_TIMEDTEXT = 3;
        public static final int MEDIA_TRACK_TYPE_SUBTITLE = 4;
        public static final int MEDIA_TRACK_TYPE_METADATA = 5;

        private final MediaFormat mFormat;

        TrackInfo(MediaFormat format) {
            mFormat = format;
        }

        public int getTrackType() {
            return mFormat.getString(MediaFormat.KEY_MIME).startsWith("video/") ? MEDIA_TRACK_TYPE_VIDEO : MEDIA_TRACK_TYPE_AUDIO;
        }

        public String getLanguage() {
            return mFormat.getString(MediaFormat.KEY_LANGUAGE, "und");
        }

        /** Null for sound and video, as documented. */
        public MediaFormat getFormat() {
            return null;
        }

        public boolean hasHapticChannels() {
            return false;
        }
    }

    public synchronized TrackInfo[] getTrackInfo() {
        need(prepared() || mState == State.STOPPED, "getTrackInfo");
        final MediaFormat[] formats = mPlayback.formats();
        final TrackInfo[] out = new TrackInfo[formats.length];
        for (int i = 0; i < out.length; i++) out[i] = new TrackInfo(formats[i]);
        return out;
    }

    public synchronized void selectTrack(int index) {
        need(prepared(), "selectTrack");
        mPlayback.select(index, true);
    }

    public synchronized void deselectTrack(int index) {
        need(prepared(), "deselectTrack");
        mPlayback.select(index, false);
    }

    public synchronized int getSelectedTrack(int trackType) {
        need(prepared() || mState == State.STOPPED, "getSelectedTrack");
        return mPlayback.selected(trackType == TrackInfo.MEDIA_TRACK_TYPE_VIDEO, trackType == TrackInfo.MEDIA_TRACK_TYPE_AUDIO);
    }

    // --- events ---

    static final int EVENT_PREPARED = 1, EVENT_COMPLETE = 2, EVENT_BUFFERING = 3, EVENT_SEEK = 4, EVENT_SIZE = 5,
            EVENT_ERROR = 100, EVENT_INFO = 200;

    /** From any thread, the playback's among them. */
    void post(final int event, final int a, final int b) {
        final android.os.Message m = android.os.Message.obtain(mHandler, new Runnable() {
            @Override
            public void run() {
                deliver(event, a, b);
            }
        });
        m.obj = this;
        mHandler.sendMessage(m);
    }

    /** The playback has come to its end. */
    void completed() {
        final MediaPlayer next;
        synchronized (this) {
            if (mState != State.STARTED) return;
            mState = State.COMPLETED;
            next = mNext;
        }
        if (next != null) {
            next.start();
            next.post(EVENT_INFO, MEDIA_INFO_STARTED_AS_NEXT, 0);
        }
        post(EVENT_COMPLETE, 0, 0);
    }

    void failed() {
        synchronized (this) {
            if (!prepared()) return;
            mState = State.ERROR;
        }
        post(EVENT_ERROR, MEDIA_ERROR_UNKNOWN, MEDIA_ERROR_MALFORMED);
    }

    private void deliver(int event, int a, int b) {
        switch (event) {
            case EVENT_PREPARED:
                if (mOnPrepared != null) mOnPrepared.onPrepared(this);
                break;
            case EVENT_COMPLETE:
                if (mOnCompletion != null) mOnCompletion.onCompletion(this);
                break;
            case EVENT_BUFFERING:
                if (mOnBuffering != null) mOnBuffering.onBufferingUpdate(this, a);
                break;
            case EVENT_SEEK:
                if (mOnSeekComplete != null) mOnSeekComplete.onSeekComplete(this);
                break;
            case EVENT_SIZE:
                if (mOnVideoSize != null) mOnVideoSize.onVideoSizeChanged(this, a, b);
                break;
            case EVENT_ERROR:
                final boolean handled = mOnError != null && mOnError.onError(this, a, b);
                if (!handled && mOnCompletion != null) mOnCompletion.onCompletion(this);
                break;
            case EVENT_INFO:
                if (mOnInfo != null) mOnInfo.onInfo(this, a, b);
                break;
        }
    }

    public void setOnPreparedListener(OnPreparedListener listener) {
        mOnPrepared = listener;
    }

    public void setOnCompletionListener(OnCompletionListener listener) {
        mOnCompletion = listener;
    }

    public void setOnBufferingUpdateListener(OnBufferingUpdateListener listener) {
        mOnBuffering = listener;
    }

    public void setOnVideoSizeChangedListener(OnVideoSizeChangedListener listener) {
        mOnVideoSize = listener;
    }

    public void setOnErrorListener(OnErrorListener listener) {
        mOnError = listener;
    }

    public void setOnInfoListener(OnInfoListener listener) {
        mOnInfo = listener;
    }

    public void setOnSeekCompleteListener(OnSeekCompleteListener listener) {
        mOnSeekComplete = listener;
    }

    public void setOnMediaTimeDiscontinuityListener(OnMediaTimeDiscontinuityListener listener) {}

    public void setOnMediaTimeDiscontinuityListener(OnMediaTimeDiscontinuityListener listener, Handler handler) {}

    public void clearOnMediaTimeDiscontinuityListener() {}

    // --- settings ---

    public synchronized void setAudioAttributes(AudioAttributes attributes) {
        if (attributes == null) throw new IllegalArgumentException("Cannot set AudioAttributes to null");
        mAttributes = attributes;
    }

    public void setAudioStreamType(int streamtype) {}

    private static int sNextSession = 10000;

    public synchronized int getAudioSessionId() {
        if (mSession == 0) {
            synchronized (MediaPlayer.class) {
                mSession = sNextSession++;
            }
        }
        return mSession;
    }

    public synchronized void setAudioSessionId(int sessionId) {
        mSession = sessionId;
    }

    public void attachAuxEffect(int effectId) {}

    public void setAuxEffectSendLevel(float level) {}

    public void setVideoScalingMode(int mode) {}

    public void setWakeMode(Context context, int mode) {}

    public void setScreenOnWhilePlaying(boolean screenOn) {}

    public PersistableBundle getMetrics() {
        return new PersistableBundle();
    }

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
