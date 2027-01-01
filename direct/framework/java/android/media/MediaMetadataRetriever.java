package android.media;

import android.content.Context;
import android.graphics.Bitmap;
import android.net.Uri;
import com.axrb.runtime.MediaHost;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/** Reads what a media file says about itself, and single frames. Tags (title, artist, pictures) are not read. */
public class MediaMetadataRetriever implements AutoCloseable {
    public static final int METADATA_KEY_ALBUM = 1;
    public static final int METADATA_KEY_ALBUMARTIST = 13;
    public static final int METADATA_KEY_ARTIST = 2;
    public static final int METADATA_KEY_AUTHOR = 3;
    public static final int METADATA_KEY_BITRATE = 20;
    public static final int METADATA_KEY_BITS_PER_SAMPLE = 39;
    public static final int METADATA_KEY_CAPTURE_FRAMERATE = 25;
    public static final int METADATA_KEY_CD_TRACK_NUMBER = 0;
    public static final int METADATA_KEY_COLOR_RANGE = 37;
    public static final int METADATA_KEY_COLOR_STANDARD = 35;
    public static final int METADATA_KEY_COLOR_TRANSFER = 36;
    public static final int METADATA_KEY_COMPILATION = 15;
    public static final int METADATA_KEY_COMPOSER = 4;
    public static final int METADATA_KEY_DATE = 5;
    public static final int METADATA_KEY_DISC_NUMBER = 14;
    public static final int METADATA_KEY_DURATION = 9;
    public static final int METADATA_KEY_EXIF_LENGTH = 34;
    public static final int METADATA_KEY_EXIF_OFFSET = 33;
    public static final int METADATA_KEY_GENRE = 6;
    public static final int METADATA_KEY_HAS_AUDIO = 16;
    public static final int METADATA_KEY_HAS_IMAGE = 26;
    public static final int METADATA_KEY_HAS_VIDEO = 17;
    public static final int METADATA_KEY_IMAGE_COUNT = 27;
    public static final int METADATA_KEY_IMAGE_HEIGHT = 30;
    public static final int METADATA_KEY_IMAGE_PRIMARY = 28;
    public static final int METADATA_KEY_IMAGE_ROTATION = 31;
    public static final int METADATA_KEY_IMAGE_WIDTH = 29;
    public static final int METADATA_KEY_LOCATION = 23;
    public static final int METADATA_KEY_MIMETYPE = 12;
    public static final int METADATA_KEY_NUM_TRACKS = 10;
    public static final int METADATA_KEY_SAMPLERATE = 38;
    public static final int METADATA_KEY_TITLE = 7;
    public static final int METADATA_KEY_VIDEO_FRAME_COUNT = 32;
    public static final int METADATA_KEY_VIDEO_HEIGHT = 19;
    public static final int METADATA_KEY_VIDEO_ROTATION = 24;
    public static final int METADATA_KEY_VIDEO_WIDTH = 18;
    public static final int METADATA_KEY_WRITER = 11;
    public static final int METADATA_KEY_XMP_LENGTH = 42;
    public static final int METADATA_KEY_XMP_OFFSET = 41;
    public static final int METADATA_KEY_YEAR = 8;
    public static final int OPTION_CLOSEST = 3;
    public static final int OPTION_CLOSEST_SYNC = 2;
    public static final int OPTION_NEXT_SYNC = 1;
    public static final int OPTION_PREVIOUS_SYNC = 0;

    public static final class BitmapParams {
        private Bitmap.Config mConfig = Bitmap.Config.ARGB_8888;

        public void setPreferredConfig(Bitmap.Config config) {
            if (config == null) throw new IllegalArgumentException("preferred config can't be null");
            mConfig = config;
        }

        public Bitmap.Config getPreferredConfig() {
            return mConfig;
        }

        public Bitmap.Config getActualConfig() {
            return Bitmap.Config.ARGB_8888;
        }
    }

    private interface Opener {
        long open() throws IOException;
    }

    private long mExtractor;
    private MediaFormat[] mFormats = new MediaFormat[0];

    private void open(Opener opener) {
        final long extractor;
        try {
            extractor = opener.open();
        } catch (IOException e) {
            throw new IllegalArgumentException("setDataSource failed: " + e.getMessage(), e);
        }
        MediaHost.extractorRelease(mExtractor);
        mExtractor = extractor;
        mFormats = new MediaFormat[MediaHost.extractorTracks(extractor)];
        for (int i = 0; i < mFormats.length; i++) mFormats[i] = MediaExtractor.format(extractor, i);
    }

    public void setDataSource(final String path) {
        if (path == null) throw new IllegalArgumentException("null path");
        open(() -> MediaSource.open(path));
    }

    public void setDataSource(String uri, Map<String, String> headers) {
        setDataSource(uri);
    }

    public void setDataSource(final FileDescriptor fd, final long offset, final long length) {
        open(() -> MediaSource.open(fd, offset, length));
    }

    public void setDataSource(FileDescriptor fd) {
        setDataSource(fd, 0, -1);
    }

    public void setDataSource(final Context context, final Uri uri) {
        if (uri == null) throw new IllegalArgumentException("null uri");
        open(() -> MediaSource.open(context, uri));
    }

    public void setDataSource(final MediaDataSource dataSource) {
        open(() -> MediaSource.open(dataSource));
    }

    private int track(boolean video) {
        for (int i = 0; i < mFormats.length; i++) {
            if (mFormats[i].getString(MediaFormat.KEY_MIME).startsWith("video/") == video) return i;
        }
        return -1;
    }

    private static String number(MediaFormat f, String key) {
        return f == null || !f.containsKey(key) ? null : String.valueOf(f.getNumber(key));
    }

    public String extractMetadata(int keyCode) {
        final MediaFormat video = track(true) < 0 ? null : mFormats[track(true)];
        final MediaFormat audio = track(false) < 0 ? null : mFormats[track(false)];
        switch (keyCode) {
            case METADATA_KEY_DURATION: {
                long us = 0;
                for (MediaFormat f : mFormats) us = Math.max(us, f.getLong(MediaFormat.KEY_DURATION, 0));
                return us == 0 ? null : String.valueOf(us / 1000);
            }
            case METADATA_KEY_NUM_TRACKS:
                return String.valueOf(mFormats.length);
            case METADATA_KEY_MIMETYPE:
                return mExtractor == 0 ? null : MediaHost.extractorContainer(mExtractor);
            case METADATA_KEY_HAS_AUDIO:
                return audio == null ? null : "yes";
            case METADATA_KEY_HAS_VIDEO:
                return video == null ? null : "yes";
            case METADATA_KEY_VIDEO_WIDTH:
                return number(video, MediaFormat.KEY_WIDTH);
            case METADATA_KEY_VIDEO_HEIGHT:
                return number(video, MediaFormat.KEY_HEIGHT);
            case METADATA_KEY_VIDEO_ROTATION:
                return video == null ? null : String.valueOf(video.getInteger(MediaFormat.KEY_ROTATION, 0));
            case METADATA_KEY_CAPTURE_FRAMERATE:
                return number(video, MediaFormat.KEY_FRAME_RATE);
            case METADATA_KEY_VIDEO_FRAME_COUNT: {
                if (video == null || !video.containsKey(MediaFormat.KEY_FRAME_RATE)) return null;
                return String.valueOf(Math.round(video.getLong(MediaFormat.KEY_DURATION, 0) / 1e6 * video.getInteger(MediaFormat.KEY_FRAME_RATE)));
            }
            case METADATA_KEY_SAMPLERATE:
                return number(audio, MediaFormat.KEY_SAMPLE_RATE);
            case METADATA_KEY_BITRATE:
                return number(video != null ? video : audio, MediaFormat.KEY_BIT_RATE);
            default:
                return null;
        }
    }

    // --- frames ---

    public Bitmap getFrameAtTime(long timeUs, int option) {
        return frame(timeUs, option, 0, 0);
    }

    public Bitmap getFrameAtTime(long timeUs, int option, BitmapParams params) {
        return frame(timeUs, option, 0, 0);
    }

    public Bitmap getFrameAtTime(long timeUs) {
        return frame(timeUs, OPTION_CLOSEST_SYNC, 0, 0);
    }

    public Bitmap getFrameAtTime() {
        return frame(0, OPTION_CLOSEST_SYNC, 0, 0);
    }

    public Bitmap getScaledFrameAtTime(long timeUs, int option, int dstWidth, int dstHeight) {
        if (dstWidth <= 0 || dstHeight <= 0) throw new IllegalArgumentException("Invalid size " + dstWidth + "x" + dstHeight);
        return frame(timeUs, option, dstWidth, dstHeight);
    }

    public Bitmap getScaledFrameAtTime(long timeUs, int option, int dstWidth, int dstHeight, BitmapParams params) {
        return getScaledFrameAtTime(timeUs, option, dstWidth, dstHeight);
    }

    public Bitmap getFrameAtIndex(int frameIndex) {
        final int track = track(true);
        final int rate = track < 0 ? 0 : mFormats[track].getInteger(MediaFormat.KEY_FRAME_RATE, 0);
        if (rate == 0) return null;
        return frame(frameIndex * 1000000L / rate, OPTION_CLOSEST, 0, 0);
    }

    public Bitmap getFrameAtIndex(int frameIndex, BitmapParams params) {
        return getFrameAtIndex(frameIndex);
    }

    public List<Bitmap> getFramesAtIndex(int frameIndex, int numFrames) {
        final ArrayList<Bitmap> out = new ArrayList<Bitmap>();
        for (int i = 0; i < numFrames; i++) out.add(getFrameAtIndex(frameIndex + i));
        return out;
    }

    public List<Bitmap> getFramesAtIndex(int frameIndex, int numFrames, BitmapParams params) {
        return getFramesAtIndex(frameIndex, numFrames);
    }

    private synchronized Bitmap frame(long timeUs, int option, int width, int height) {
        final int track = track(true);
        if (track < 0) return null;
        final MediaFormat f = mFormats[track];
        final long codec = MediaHost.codecCreate(f.getString(MediaFormat.KEY_MIME));
        if (codec == 0) return null;
        long found = 0;
        try {
            final int[] numbers = {f.getInteger(MediaFormat.KEY_WIDTH, 0), f.getInteger(MediaFormat.KEY_HEIGHT, 0), 0, 0,
                    f.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 0), 0};
            if (!MediaHost.codecConfigure(codec, numbers, MediaHost.extractorCsd(mExtractor, track), 0, false)
                    || !MediaHost.codecStart(codec)) {
                return null;
            }
            MediaHost.extractorSelect(mExtractor, track, true);
            MediaHost.extractorSeek(mExtractor, Math.max(0, timeUs), option == OPTION_CLOSEST ? OPTION_PREVIOUS_SYNC : option);
            final long[] info = new long[4];
            boolean fed = false;
            long foundTime = 0;
            for (;;) {
                final int in = fed ? -1 : MediaHost.codecDequeueInput(codec, 0);
                if (in >= 0) {
                    final ByteBuffer b = MediaHost.codecInputBuffer(codec, in);
                    if (MediaHost.extractorSample(mExtractor, info)) {
                        final int n = MediaHost.extractorRead(mExtractor, b, null, 0, b.capacity());
                        MediaHost.codecQueueInput(codec, in, 0, Math.max(0, n), info[1], 0);
                        MediaHost.extractorAdvance(mExtractor);
                    } else {
                        MediaHost.codecQueueInput(codec, in, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                        fed = true;
                    }
                }
                final int out = MediaHost.codecDequeueOutput(codec, info, 5000);
                if (out == MediaCodec.INFO_TRY_AGAIN_LATER && MediaHost.codecFailed(codec)) break;
                if (out < 0) continue;
                final boolean end = (info[3] & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                if (info[1] > 0) {
                    // The closest: this one, or the one before.
                    if (found == 0 || Math.abs(info[2] - timeUs) <= Math.abs(foundTime - timeUs)) {
                        MediaHost.pictureRelease(found);
                        found = MediaHost.codecPicture(codec, out);
                        foundTime = info[2];
                    }
                }
                MediaHost.codecReleaseOutput(codec, out, false, 0);
                if (end || (info[1] > 0 && (option != OPTION_CLOSEST || info[2] >= timeUs))) break;
            }
        } finally {
            MediaHost.extractorSelect(mExtractor, track, false);
            MediaHost.codecRelease(codec);
        }
        if (found == 0) return null;
        final long[] size = new long[9];
        MediaHost.pictureInfo(found, size);
        final Bitmap bitmap = Bitmap.createBitmap((int) size[4], (int) size[5], Bitmap.Config.ARGB_8888);
        bitmap.copyPixelsFromBuffer(MediaHost.nativeOrder(MediaHost.pictureBytes(found, true)));
        MediaHost.pictureRelease(found);
        if (width == 0) return bitmap;
        // Fits into the wanted size, as documented.
        final double scale = Math.min((double) width / bitmap.getWidth(), (double) height / bitmap.getHeight());
        return Bitmap.createScaledBitmap(bitmap, Math.max(1, (int) Math.round(bitmap.getWidth() * scale)),
                Math.max(1, (int) Math.round(bitmap.getHeight() * scale)), true);
    }

    public byte[] getEmbeddedPicture() {
        return null;
    }

    public Bitmap getPrimaryImage() {
        return null;
    }

    public Bitmap getImageAtIndex(int imageIndex) {
        return null;
    }

    @Override
    public void close() throws IOException {
        release();
    }

    public void release() throws IOException {
        MediaHost.extractorRelease(mExtractor);
        mExtractor = 0;
        mFormats = new MediaFormat[0];
    }
}
