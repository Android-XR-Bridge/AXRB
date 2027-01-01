package android.media;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.net.Uri;
import android.os.PersistableBundle;
import com.axrb.runtime.MediaHost;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Collections;
import java.util.Map;
import java.util.UUID;

/** Demuxes with the host's Media Foundation: MP4, WebM/Matroska, MP3, AAC, WAV, FLAC, Ogg, MPEG-TS, HTTP(S). */
public final class MediaExtractor {
    public static final int SEEK_TO_PREVIOUS_SYNC = 0;
    public static final int SEEK_TO_NEXT_SYNC = 1;
    public static final int SEEK_TO_CLOSEST_SYNC = 2;
    public static final int SAMPLE_FLAG_SYNC = 1;
    public static final int SAMPLE_FLAG_ENCRYPTED = 2;
    public static final int SAMPLE_FLAG_PARTIAL_FRAME = 4;

    private long mExtractor;
    private final long[] mSample = new long[4];

    private void opened(long extractor) {
        MediaHost.extractorRelease(mExtractor);
        mExtractor = extractor;
    }

    public void setDataSource(MediaDataSource dataSource) throws IOException {
        opened(MediaSource.open(dataSource));
    }

    public void setDataSource(Context context, Uri uri, Map<String, String> headers) throws IOException {
        opened(MediaSource.open(context, uri));
    }

    public void setDataSource(String path, Map<String, String> headers) throws IOException {
        opened(MediaSource.open(path));
    }

    public void setDataSource(String path) throws IOException {
        opened(MediaSource.open(path));
    }

    public void setDataSource(AssetFileDescriptor afd) throws IOException {
        opened(MediaSource.open(afd));
    }

    public void setDataSource(FileDescriptor fd) throws IOException {
        opened(MediaSource.open(fd, 0, -1));
    }

    public void setDataSource(FileDescriptor fd, long offset, long length) throws IOException {
        opened(MediaSource.open(fd, offset, length));
    }

    public void release() {
        MediaHost.extractorRelease(mExtractor);
        mExtractor = 0;
    }

    public int getTrackCount() {
        return MediaHost.extractorTracks(mExtractor);
    }

    public MediaFormat getTrackFormat(int index) {
        final MediaFormat f = format(mExtractor, index);
        if (f == null) throw new IllegalArgumentException();
        return f;
    }

    static MediaFormat format(long extractor, int index) {
        final String mime = index < 0 ? null : MediaHost.extractorMime(extractor, index);
        if (mime == null) return null;
        final long[] n = MediaHost.extractorNumbers(extractor, index);
        final MediaFormat f;
        if (mime.startsWith("video/")) {
            f = MediaFormat.createVideoFormat(mime, (int) n[1], (int) n[2]);
            if (n[6] > 0) f.setInteger(MediaFormat.KEY_FRAME_RATE, (int) n[6]);
            if (n[9] != 0) f.setInteger(MediaFormat.KEY_ROTATION, (int) n[9]);
        } else {
            f = MediaFormat.createAudioFormat(mime, (int) n[3], (int) n[4]);
            if (n[8] != 0) f.setInteger(MediaFormat.KEY_IS_ADTS, 1);
            if (mime.equals(MediaFormat.MIMETYPE_AUDIO_RAW)) f.setInteger(MediaFormat.KEY_PCM_ENCODING, AudioFormat.ENCODING_PCM_16BIT);
        }
        f.setInteger(MediaFormat.KEY_TRACK_ID, index + 1);
        f.setString(MediaFormat.KEY_LANGUAGE, "und");
        if (n[0] > 0) f.setLong(MediaFormat.KEY_DURATION, n[0]);
        if (n[5] > 0) f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, (int) n[5]);
        if (n[7] > 0) f.setInteger(MediaFormat.KEY_BIT_RATE, (int) n[7]);
        final byte[][] csd = MediaHost.extractorCsd(extractor, index);
        for (int i = 0; i < csd.length; i++) f.setByteBuffer("csd-" + i, ByteBuffer.wrap(csd[i]));
        return f;
    }

    private void select(int index, boolean on) {
        if (index < 0 || index >= getTrackCount()) throw new IllegalArgumentException();
        MediaHost.extractorSelect(mExtractor, index, on);
    }

    public void selectTrack(int index) {
        select(index, true);
    }

    public void unselectTrack(int index) {
        select(index, false);
    }

    public void seekTo(long timeUs, int mode) {
        if (mode < SEEK_TO_PREVIOUS_SYNC || mode > SEEK_TO_CLOSEST_SYNC) throw new IllegalArgumentException();
        MediaHost.extractorSeek(mExtractor, timeUs, mode);
    }

    public boolean advance() {
        return MediaHost.extractorAdvance(mExtractor);
    }

    public int readSampleData(ByteBuffer byteBuf, int offset) {
        final int n;
        if (byteBuf.isDirect()) {
            // Offsets count from the start of the buffer's memory; slices begin where they are.
            n = MediaHost.extractorRead(mExtractor, byteBuf, null, offset, byteBuf.capacity() - offset);
        } else {
            n = MediaHost.extractorRead(mExtractor, null, byteBuf.array(), byteBuf.arrayOffset() + offset,
                    byteBuf.capacity() - offset);
        }
        if (n == -2) throw new IllegalArgumentException("the sample does not fit into the buffer");
        if (n >= 0) {
            byteBuf.limit(offset + n);
            byteBuf.position(offset);
        }
        return n;
    }

    private boolean sample() {
        return MediaHost.extractorSample(mExtractor, mSample);
    }

    public int getSampleTrackIndex() {
        return sample() ? (int) mSample[0] : -1;
    }

    public long getSampleTime() {
        return sample() ? mSample[1] : -1;
    }

    public long getSampleSize() {
        return sample() ? mSample[3] : -1;
    }

    public int getSampleFlags() {
        return sample() ? (int) mSample[2] : -1;
    }

    public boolean getSampleCryptoInfo(MediaCodec.CryptoInfo info) {
        return false;
    }

    public Map<UUID, byte[]> getPsshInfo() {
        return null;
    }

    public DrmInitData getDrmInitData() {
        return null;
    }

    public long getCachedDuration() {
        return -1;
    }

    public boolean hasCacheReachedEndOfStream() {
        return true;
    }

    public PersistableBundle getMetrics() {
        return new PersistableBundle();
    }
}
