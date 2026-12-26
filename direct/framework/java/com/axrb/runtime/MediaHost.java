package com.axrb.runtime;

import android.media.MediaDataSource;
import android.view.Surface;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.concurrent.ConcurrentHashMap;

/**
 * The host's demuxer, decoders, sound and picture queues
 * (src/hle/media/media_natives.cpp) for android.media and SurfaceTexture.
 * Objects are numbers; 0 is none, and calls with a released one do nothing.
 */
public final class MediaHost {
    private MediaHost() {}

    // --- decoders (CodecSession) ---

    public static final int EVENT_INPUT = 1, EVENT_OUTPUT = 2, EVENT_FORMAT = 3, EVENT_ERROR = 4, EVENT_CLOSED = 5;

    /** The MIME types there are decoders for. */
    public static native String[] codecTypes();

    public static native long codecCreate(String mime);

    /** `numbers`: width, height, sample rate, channels, largest input, whether AAC has ADTS headers. */
    public static native boolean codecConfigure(long codec, int[] numbers, byte[][] csd, long surface, boolean async);

    public static native boolean codecStart(long codec);

    public static native boolean codecStop(long codec);

    public static native boolean codecFlush(long codec);

    public static native void codecRelease(long codec);

    public static native boolean codecFailed(long codec);

    public static native int codecDequeueInput(long codec, long timeoutUs);

    public static native ByteBuffer codecInputBuffer(long codec, int index);

    public static native boolean codecQueueInput(long codec, int index, int offset, int size, long timeUs, int flags);

    /** `info` gets offset, size, time (us) and flags. */
    public static native int codecDequeueOutput(long codec, long[] info, long timeoutUs);

    public static native ByteBuffer codecOutputBuffer(long codec, int index);

    public static native boolean codecReleaseOutput(long codec, int index, boolean render, long showAtNs);

    public static native boolean codecSetSurface(long codec, long surface);

    /**
     * Width, height, stride, slice height, colour format, crop left, top, right, bottom, sample rate, channels, PCM
     * encoding.
     */
    public static native int[] codecOutputFormat(long codec);

    /** Waits for an event: its EVENT_*; `info` gets index, offset, size, time (us) and flags. */
    public static native int codecNextEvent(long codec, long[] info);

    /** The picture in an output buffer. */
    public static native long codecPicture(long codec, int index);

    // --- pictures ---

    /** Stored width, height; crop x, y, width, height; time (us); time to show (ns); 1 for NV12, 0 for RGBA. */
    public static native void pictureInfo(long picture, long[] out);

    /** The stored bytes, or the shown part as RGBA. Valid until the picture is released. */
    public static native ByteBuffer pictureBytes(long picture, boolean rgba);

    public static native void pictureRelease(long picture);

    /**
     * Makes a picture the content of an external texture and binds that, in the current OpenGL ES context; without a
     * picture only binds it. `state` is the host's.
     */
    public static native boolean textureShow(long picture, int texture, int[] state);

    /** Deletes the texture and what textureShow made for it. */
    public static native void textureForget(int texture, int[] state);

    // --- queues: who takes the pictures drawn to a surface ---

    private static final ConcurrentHashMap<Long, Runnable> sListeners = new ConcurrentHashMap<>();

    private static native long queueCreate(long surface, int capacity, boolean textures);

    private static native void queueListen(long queue, boolean on);

    private static native long queueNext(long queue, boolean latest);

    private static native void queueClose(long surface, long queue);

    private static void pictureArrived(long queue) {
        final Runnable listener = sListeners.get(queue);
        if (listener != null) listener.run();
    }

    public static final class Queue {
        private final long mSurface;
        private long mQueue;

        /**
         * `arrived` runs on the producer's thread, after each picture. With `textures` the pictures are
         * for textureShow only: their pixels may be on the GPU, where nothing else finds them.
         */
        public Queue(Surface surface, int capacity, boolean textures, Runnable arrived) {
            mSurface = surface.getNativeHandle();
            mQueue = queueCreate(mSurface, capacity, textures);
            if (arrived != null) {
                sListeners.put(mQueue, arrived);
                queueListen(mQueue, true);
            }
        }

        /** A picture to be released, 0 when none waits. */
        public synchronized long next(boolean latest) {
            return mQueue == 0 ? 0 : queueNext(mQueue, latest);
        }

        public void close() {
            final long queue;
            synchronized (this) {
                queue = mQueue;
                mQueue = 0;
            }
            if (queue == 0) return;
            sListeners.remove(queue);
            queueClose(mSurface, queue);
        }
    }

    // --- demuxer ---

    public static native long extractorOpen(int fd, long offset, long length);

    public static native long extractorOpen(String url);

    public static native long extractorOpen(MediaDataSource source);

    public static native void extractorRelease(long extractor);

    public static native int extractorTracks(long extractor);

    /** The container's MIME type. */
    public static native String extractorContainer(long extractor);

    public static native String extractorMime(long extractor, int track);

    /**
     * Duration (us), width, height, sample rate, channels, largest input, frame rate, bit rate, whether ADTS,
     * rotation.
     */
    public static native long[] extractorNumbers(long extractor, int track);

    public static native byte[][] extractorCsd(long extractor, int track);

    public static native void extractorSelect(long extractor, int track, boolean on);

    public static native void extractorSeek(long extractor, long timeUs, int mode);

    public static native boolean extractorAdvance(long extractor);

    /** Track, time (us), flags and size of the current sample; false at the end. */
    public static native boolean extractorSample(long extractor, long[] out);

    /** Bytes copied into the direct buffer or the array; -1 without a sample, -2 without room. */
    public static native int extractorRead(long extractor, ByteBuffer direct, byte[] array, int offset, int room);

    // --- sound (PcmTrack) ---

    public static final int TRACK_PLAY = 0, TRACK_PAUSE = 1, TRACK_STOP = 2, TRACK_FLUSH = 3;

    /** A recorder of the microphone (AudioFormat's encoding); 0 if there is none for the format. */
    public static native long recordCreate(int rate, int channels, int encoding);

    public static native void recordRelease(long recorder);

    public static native void recordRun(long recorder, boolean on);

    /** Into a direct buffer or a primitive array; offset and size in bytes. The bytes read. */
    public static native int recordRead(long recorder, ByteBuffer direct, Object array, int offset, int size, boolean blocking);

    /** Frames recorded so far; time[0]: when the last one was. */
    public static native long recordPosition(long recorder, long[] time);

    public static native long trackCreate(int rate, int channels, int encoding, int bytes, boolean fixed);

    public static native void trackRelease(long track);

    /** Bytes taken from a direct buffer or a primitive array; offset and size are in bytes. */
    public static native int trackWrite(long track, ByteBuffer direct, Object array, int offset, int size, boolean blocking);

    public static native void trackCommand(long track, int command);

    public static native void trackVolume(long track, float left, float right);

    public static native void trackRate(long track, double ratio);

    public static native void trackLoop(long track, int start, int end, int count);

    public static native boolean trackSeek(long track, int frame);

    /** Frames heard; `time` gets when that was (System.nanoTime). */
    public static native long trackPosition(long track, long[] time);

    // --- common to several classes ---

    public static ByteBuffer nativeOrder(ByteBuffer buffer) {
        return buffer == null ? null : buffer.order(ByteOrder.nativeOrder());
    }
}
