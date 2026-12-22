package android.media;

import com.axrb.runtime.MediaHost;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.ArrayList;

/**
 * Hidden: what a MediaPlayer plays. One thread reads the samples, feeds a video and an audio decoder and shows each
 * picture when the sound has got there (or the clock, without sound).
 */
final class MediaPlayback {
    private static final int VIDEO = 0, AUDIO = 1;
    /** Shown to no one: a decoder keeps the pictures on its side until one is set. */
    private static final long NO_SURFACE = Long.MAX_VALUE;
    private static final long LATE_US = 60000;

    private static final class Sample {
        final byte[] bytes;
        final long timeUs;

        Sample(byte[] bytes, long timeUs) {
            this.bytes = bytes;
            this.timeUs = timeUs;
        }
    }

    /** One of the two streams being played. */
    private static final class Stream {
        int track = -1;
        long codec;
        final ArrayDeque<Sample> samples = new ArrayDeque<Sample>();
        boolean fed;    // the decoder has got the end
        boolean ended;  // and gave it back
    }

    private final MediaPlayer mPlayer;
    private final MediaFormat[] mFormats;
    private final Stream[] mStreams = {new Stream(), new Stream()};
    private final Thread mThread;
    private final long mDuration;
    private final int mWidth;
    private final int mHeight;

    // The thread's own.
    private final long mExtractor;
    private boolean mRead;  // all samples
    private final long[] mInfo = new long[4];
    private int mPicture = -1;  // decoded, not yet shown
    private long mPictureTime;
    private long mTrack;  // sound output
    private int mTrackRate;
    private int mSound = -1;  // a buffer partly written
    private int mSoundAt;
    private int mSoundEnd;
    private long mSoundBase = -1;  // media time of the output's frame 0
    private long mDropBefore = Long.MIN_VALUE;
    private boolean mStartTold;

    // Shared, under this.
    private boolean mPlaying;
    private boolean mQuit;
    private boolean mLooping;
    private boolean mAtEnd;
    private boolean mShowOne;  // the first picture after a seek shows although paused
    private long mSurface;
    private float mLeft = 1, mRight = 1, mSpeed = 1;
    private long mSeekUs = -1;
    private int mSeekMode;
    private boolean mSeekTold;
    private long mClockUs;  // media time at mClockNs
    private long mClockNs;
    private boolean mClockRuns;
    private int mSelect = -1;

    /** Takes the extractor. Null when nothing in it can be played. */
    static MediaPlayback open(MediaPlayer player, long extractor) {
        final ArrayList<MediaFormat> formats = new ArrayList<MediaFormat>();
        for (int i = 0; i < MediaHost.extractorTracks(extractor); i++) formats.add(MediaExtractor.format(extractor, i));
        final MediaPlayback p = new MediaPlayback(player, extractor, formats.toArray(new MediaFormat[0]));
        for (int kind = VIDEO; kind <= AUDIO; kind++) {
            for (int i = 0; i < p.mFormats.length && p.mStreams[kind].track < 0; i++) {
                if (isVideo(p.mFormats[i]) == (kind == VIDEO)) p.openTrack(kind, i);
            }
        }
        if (p.mStreams[VIDEO].track < 0 && p.mStreams[AUDIO].track < 0) {
            p.closeAll();
            return null;
        }
        p.mThread.setDaemon(true);
        p.mThread.start();
        return p;
    }

    private MediaPlayback(MediaPlayer player, long extractor, MediaFormat[] formats) {
        mPlayer = player;
        mExtractor = extractor;
        mFormats = formats;
        long duration = 0;
        int width = 0;
        int height = 0;
        for (MediaFormat f : formats) {
            duration = Math.max(duration, f.getLong(MediaFormat.KEY_DURATION, 0));
            if (isVideo(f) && width == 0) {
                width = f.getInteger(MediaFormat.KEY_WIDTH, 0);
                height = f.getInteger(MediaFormat.KEY_HEIGHT, 0);
            }
        }
        mDuration = duration;
        mWidth = width;
        mHeight = height;
        mThread = new Thread("MediaPlayer") {
            @Override
            public void run() {
                play();
            }
        };
    }

    private static boolean isVideo(MediaFormat f) {
        return f.getString(MediaFormat.KEY_MIME).startsWith("video/");
    }

    private boolean openTrack(int kind, int index) {
        final MediaFormat f = mFormats[index];
        final long codec = MediaHost.codecCreate(f.getString(MediaFormat.KEY_MIME));
        if (codec == 0) return false;
        final byte[][] csd = MediaHost.extractorCsd(mExtractor, index);
        final int[] numbers = {f.getInteger(MediaFormat.KEY_WIDTH, 0), f.getInteger(MediaFormat.KEY_HEIGHT, 0),
                f.getInteger(MediaFormat.KEY_SAMPLE_RATE, 0), f.getInteger(MediaFormat.KEY_CHANNEL_COUNT, 0),
                f.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 0), f.getInteger(MediaFormat.KEY_IS_ADTS, 0)};
        if (!MediaHost.codecConfigure(codec, numbers, csd, kind == VIDEO ? NO_SURFACE : 0, false) || !MediaHost.codecStart(codec)) {
            MediaHost.codecRelease(codec);
            return false;
        }
        mStreams[kind].codec = codec;
        mStreams[kind].track = index;
        MediaHost.extractorSelect(mExtractor, index, true);
        return true;
    }

    private void closeAll() {
        for (Stream s : mStreams) MediaHost.codecRelease(s.codec);
        MediaHost.trackRelease(mTrack);
        MediaHost.extractorRelease(mExtractor);
    }

    // --- for MediaPlayer ---

    MediaFormat[] formats() {
        return mFormats;
    }

    long duration() {
        return mDuration;
    }

    int width() {
        return mStreams[VIDEO].track < 0 ? 0 : mWidth;
    }

    int height() {
        return mStreams[VIDEO].track < 0 ? 0 : mHeight;
    }

    synchronized int selected(boolean video, boolean audio) {
        return video ? mStreams[VIDEO].track : audio ? mStreams[AUDIO].track : -1;
    }

    synchronized void select(int index, boolean on) {
        if (index < 0 || index >= mFormats.length || isVideo(mFormats[index])) throw new IllegalArgumentException("cannot select track " + index);
        if (!on) throw new IllegalArgumentException("cannot deselect a sound track");
        if (mStreams[AUDIO].track == index) return;
        mSelect = index;
        notifyAll();
    }

    synchronized void play(boolean on) {
        mPlaying = on;
        if (!on) {
            mClockUs = clock();
            mClockRuns = false;
        }
        notifyAll();
    }

    synchronized void seek(long timeUs, int mode, boolean tell) {
        mSeekUs = timeUs;
        mSeekMode = mode;
        mSeekTold = !tell;
        mAtEnd = false;
        mClockUs = timeUs;
        mClockRuns = false;
        notifyAll();
    }

    synchronized void setLooping(boolean looping) {
        mLooping = looping;
    }

    synchronized void setSurface(long surface) {
        mSurface = surface;
        if (surface != 0) MediaHost.codecSetSurface(mStreams[VIDEO].codec, surface);
        mShowOne |= !mPlaying && surface != 0;
        notifyAll();
    }

    synchronized void setVolume(float left, float right) {
        mLeft = left;
        mRight = right;
        MediaHost.trackVolume(mTrack, left, right);
    }

    synchronized void setSpeed(float speed) {
        mClockUs = clock();
        mClockNs = System.nanoTime();
        mSpeed = speed;
        updateRate();
    }

    private void updateRate() {
        if (mTrack != 0) MediaHost.trackRate(mTrack, mSpeed);
    }

    synchronized long position() {
        final long at = clock();
        return mDuration > 0 ? Math.min(at, mDuration) : at;
    }

    void release() {
        synchronized (this) {
            mQuit = true;
            mPlaying = false;
            notifyAll();
        }
        // The thread closes everything. Not waited for when it is the one that calls.
        if (Thread.currentThread() == mThread) return;
        try {
            mThread.join(3000);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    /** The media time now. Under this. */
    private long clock() {
        if (!mClockRuns) return mClockUs;
        return mClockUs + (long) ((System.nanoTime() - mClockNs) / 1000 * mSpeed);
    }

    // --- the thread ---

    private void play() {
        try {
            for (;;) {
                final boolean playing;
                final long seek;
                final int mode;
                final int select;
                final boolean active;
                synchronized (this) {
                    if (mQuit) return;
                    active = mSeekUs >= 0 || mSelect >= 0 || (!mAtEnd && (mPlaying || mShowOne));
                    if (!active) {
                        pauseSound();
                        wait();
                        continue;
                    }
                    playing = mPlaying;
                    seek = mSeekUs;
                    mode = mSeekMode;
                    select = mSelect;
                    mSelect = -1;
                    mSeekUs = -1;
                }
                if (select >= 0) changeSound(select, seek);
                if (seek >= 0) goTo(seek, mode);
                if (MediaHost.codecFailed(mStreams[VIDEO].codec) || MediaHost.codecFailed(mStreams[AUDIO].codec)) {
                    synchronized (this) {
                        mAtEnd = true;
                    }
                    mPlayer.failed();
                    continue;
                }
                boolean busy = read();
                for (Stream s : mStreams) busy |= feed(s);
                if (playing) busy |= sound();
                else pauseSound();
                follow(playing);
                busy |= show();
                if (playing) end();
                synchronized (this) {
                    if (!busy && !mQuit && mSeekUs < 0) wait(2);
                }
            }
        } catch (InterruptedException e) {
            // ends
        } finally {
            closeAll();
        }
    }

    private boolean read() {
        boolean any = false;
        while (!mRead) {
            boolean wanted = false;
            for (Stream s : mStreams) wanted |= s.track >= 0 && s.samples.size() < 4;
            // One stream far ahead in the file does not fill the memory.
            if (!wanted || mStreams[VIDEO].samples.size() + mStreams[AUDIO].samples.size() > 600) break;
            if (!MediaHost.extractorSample(mExtractor, mInfo)) {
                mRead = true;
                break;
            }
            final byte[] bytes = new byte[(int) mInfo[3]];
            MediaHost.extractorRead(mExtractor, null, bytes, 0, bytes.length);
            for (Stream s : mStreams) {
                if (s.track == mInfo[0]) s.samples.add(new Sample(bytes, mInfo[1]));
            }
            MediaHost.extractorAdvance(mExtractor);
            any = true;
        }
        return any;
    }

    private boolean feed(Stream s) {
        boolean any = false;
        while (s.track >= 0 && !s.fed && (!s.samples.isEmpty() || mRead)) {
            final int index = MediaHost.codecDequeueInput(s.codec, 0);
            if (index < 0) break;
            any = true;
            final Sample sample = s.samples.poll();
            if (sample == null) {
                MediaHost.codecQueueInput(s.codec, index, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                s.fed = true;
                break;
            }
            final ByteBuffer in = MediaHost.codecInputBuffer(s.codec, index);
            final int size = in != null && sample.bytes.length <= in.capacity() ? sample.bytes.length : 0;
            if (size > 0) in.put(sample.bytes);
            MediaHost.codecQueueInput(s.codec, index, 0, size, sample.timeUs, 0);
        }
        return any;
    }

    // Decoded sound goes to the output as far as there is room.
    private boolean sound() {
        final Stream s = mStreams[AUDIO];
        if (s.track < 0) return false;
        boolean any = false;
        for (;;) {
            if (mSound < 0) {
                if (s.ended) break;
                final int index = MediaHost.codecDequeueOutput(s.codec, mInfo, 0);
                if (index == MediaCodec.INFO_TRY_AGAIN_LATER) break;
                any = true;
                if (index < 0) {
                    openSound();
                    continue;
                }
                if ((mInfo[3] & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) s.ended = true;
                if (mInfo[1] <= 0 || mTrack == 0 || mInfo[2] < mDropBefore) {
                    MediaHost.codecReleaseOutput(s.codec, index, false, 0);
                    continue;
                }
                mSound = index;
                mSoundAt = (int) mInfo[0];
                mSoundEnd = (int) (mInfo[0] + mInfo[1]);
                if (mSoundBase < 0) mSoundBase = mInfo[2];
            }
            final ByteBuffer out = MediaHost.codecOutputBuffer(s.codec, mSound);
            final int n = out == null ? -1 : MediaHost.trackWrite(mTrack, out, null, mSoundAt, mSoundEnd - mSoundAt, false);
            if (n > 0) {
                mSoundAt += n;
                any = true;
            }
            if (n < 0) mSoundAt = mSoundEnd;
            if (mSoundAt < mSoundEnd) break;
            MediaHost.codecReleaseOutput(s.codec, mSound, false, 0);
            mSound = -1;
        }
        if (mTrack != 0 && mSoundBase >= 0) {
            MediaHost.trackCommand(mTrack, MediaHost.TRACK_PLAY);
            if (s.ended && mSound < 0) MediaHost.trackCommand(mTrack, MediaHost.TRACK_STOP);  // plays what it has
        }
        return any;
    }

    private void openSound() {
        final int[] f = MediaHost.codecOutputFormat(mStreams[AUDIO].codec);
        MediaHost.trackRelease(mTrack);
        mTrackRate = f[9];
        synchronized (this) {
            mTrack = MediaHost.trackCreate(f[9], f[10], AudioFormat.ENCODING_PCM_16BIT, f[9] / 5 * f[10] * 2, false);
            MediaHost.trackVolume(mTrack, mLeft, mRight);
            updateRate();
        }
        mSoundBase = -1;
    }

    private void pauseSound() {
        if (mTrack != 0 && !mStreams[AUDIO].ended) MediaHost.trackCommand(mTrack, MediaHost.TRACK_PAUSE);
    }

    private void changeSound(int index, long seek) {
        final Stream s = mStreams[AUDIO];
        final long now = position();
        if (s.track >= 0) MediaHost.extractorSelect(mExtractor, s.track, false);
        MediaHost.codecRelease(s.codec);
        synchronized (this) {
            s.codec = 0;
            s.track = -1;
            openTrack(AUDIO, index);
        }
        mSound = -1;
        if (seek < 0) goTo(now, MediaPlayer.SEEK_CLOSEST);
    }

    // Keeps the clock with what is heard.
    private void follow(boolean playing) {
        final long[] at = {0};
        final long frames = mTrack != 0 && mSoundBase >= 0 ? MediaHost.trackPosition(mTrack, at) : 0;
        synchronized (this) {
            if (!playing || !mPlaying || mSeekUs >= 0) return;
            final boolean silent = mStreams[AUDIO].track < 0 || mStreams[AUDIO].ended;
            if (!mClockRuns) {
                // With sound the clock starts with it, else with the first picture.
                if (silent ? mPicture < 0 && !mStreams[VIDEO].ended : frames <= 0) return;
                mClockRuns = true;
                mClockNs = System.nanoTime();
                if (silent) return;
            }
            if (silent || frames <= 0) return;
            final long heard = mSoundBase + frames * 1000000 / mTrackRate + (long) ((System.nanoTime() - at[0]) / 1000 * mSpeed);
            final long error = heard - clock();
            // Small differences are the measurement's: corrected bit by bit.
            mClockUs += Math.abs(error) > 80000 ? error : error / 16;
        }
    }

    private boolean show() {
        final Stream s = mStreams[VIDEO];
        if (s.track < 0) {
            synchronized (this) {
                mShowOne = false;
            }
            return false;
        }
        if (mPicture < 0 && !s.ended) {
            final int index = MediaHost.codecDequeueOutput(s.codec, mInfo, 0);
            if (index == MediaCodec.INFO_TRY_AGAIN_LATER) return false;
            if (index < 0) return true;
            if ((mInfo[3] & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) s.ended = true;
            if (mInfo[1] <= 0 || (mInfo[2] < mDropBefore && !s.ended)) {
                MediaHost.codecReleaseOutput(s.codec, index, false, 0);
                return true;
            }
            mPicture = index;
            mPictureTime = mInfo[2];
        }
        final boolean render;
        synchronized (this) {
            if (mPicture < 0) {
                if (s.ended) mShowOne = false;
                return false;
            }
            final long early = mPictureTime - clock();
            if (mShowOne) {
                mShowOne = false;
            } else if (!mClockRuns || early > 1500) {
                return false;
            }
            // A picture is skipped when its follower is due as well.
            render = mSurface != 0 && early > -LATE_US;
        }
        final int index = mPicture;
        mPicture = -1;
        MediaHost.codecReleaseOutput(s.codec, index, render, 0);
        if (render && !mStartTold) {
            mStartTold = true;
            mPlayer.post(MediaPlayer.EVENT_INFO, MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START, 0);
        }
        return true;
    }

    private void goTo(long timeUs, int mode) {
        MediaHost.extractorSeek(mExtractor, timeUs, mode == MediaPlayer.SEEK_CLOSEST ? MediaExtractor.SEEK_TO_PREVIOUS_SYNC : mode);
        mRead = false;
        for (Stream s : mStreams) {
            s.samples.clear();
            s.fed = false;
            s.ended = false;
            if (s.track >= 0) MediaHost.codecFlush(s.codec);
        }
        mPicture = -1;
        mSound = -1;
        mSoundBase = -1;
        MediaHost.trackCommand(mTrack, MediaHost.TRACK_PAUSE);
        MediaHost.trackCommand(mTrack, MediaHost.TRACK_FLUSH);
        // Media without video can start anywhere.
        final boolean exact = mode == MediaPlayer.SEEK_CLOSEST || mStreams[VIDEO].track < 0;
        final long start = exact || !MediaHost.extractorSample(mExtractor, mInfo) ? timeUs : mInfo[1];
        // One picture before the time may still be showing at it.
        mDropBefore = exact ? timeUs - 1000 : Long.MIN_VALUE;
        final boolean tell;
        synchronized (this) {
            if (mSeekUs >= 0) return;  // another one came
            mClockUs = start;
            mClockRuns = false;
            mAtEnd = false;
            mShowOne = mSurface != 0;
            tell = !mSeekTold;
            mSeekTold = true;
        }
        if (tell) mPlayer.post(MediaPlayer.EVENT_SEEK, 0, 0);
    }

    private void end() {
        for (Stream s : mStreams) {
            if (s.track >= 0 && !s.ended) return;
        }
        if (mPicture >= 0 || mSound >= 0) return;
        final boolean again;
        synchronized (this) {
            if (!mPlaying || mSeekUs >= 0) return;
            // What the output still holds is heard to its end, and the last picture has its time.
            final long until = mDuration > 0 ? mDuration - 20000 : 0;
            if (mClockRuns && clock() < until) return;
            again = mLooping;
            if (!again) {
                mAtEnd = true;
                mPlaying = false;
                mClockUs = mDuration > 0 ? mDuration : clock();
                mClockRuns = false;
            }
        }
        if (again) goTo(0, MediaPlayer.SEEK_PREVIOUS_SYNC);
        else mPlayer.completed();
    }
}
