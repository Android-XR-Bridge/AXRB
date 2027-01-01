package axrb.test.media;

import android.app.Activity;
import android.content.res.AssetFileDescriptor;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.ImageFormat;
import android.graphics.PixelFormat;
import android.graphics.SurfaceTexture;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTimestamp;
import android.media.AudioTrack;
import android.media.Image;
import android.media.ImageReader;
import android.media.MediaCodec;
import android.media.MediaCodecList;
import android.media.MediaDataSource;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.media.MediaMetadataRetriever;
import android.media.MediaPlayer;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES11Ext;
import android.opengl.GLES20;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * Plays res/raw/clip.mp4 (320x240, 30 frames a second, 3 s, 440 Hz) through android.media's classes. Its quarters are
 * red, green, blue and white; the red one turns yellow after a second.
 */
public class MainActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("mediatest");
    }

    /** The NDK's extractor, codec and image reader on the same file; reports by itself. */
    static native void microphone();
    /** updateTexImage, getTransformMatrix and getTimestamp through ASurfaceTexture. */
    static native long latch(SurfaceTexture texture, float[] transform);
    static native void ndk(int fd, long offset, long length);

    static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    private interface Test {
        void run() throws Exception;
    }

    private static void test(String name, Test test) {
        try {
            test.run();
        } catch (Throwable e) {
            Log.w("Test", name, e);
            report(name, "failed: " + e);
        }
    }

    private final HandlerThread mEvents = new HandlerThread("events");
    private Handler mHandler;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        setContentView(view);
        mEvents.start();
        mHandler = new Handler(mEvents.getLooper());
    }

    @Override
    public void surfaceCreated(final SurfaceHolder holder) {
        new Thread("tests") {
            @Override
            public void run() {
                test("extractor", () -> extractor());
                test("bytes", () -> bytes());
                test("reader", () -> reader(ImageFormat.YUV_420_888));
                test("reader_rgba", () -> reader(PixelFormat.RGBA_8888));
                test("texture", () -> texture());
                test("retriever", () -> retriever());
                test("track", () -> track());
                test("track_static", () -> trackStatic());
                test("record", () -> record());
                test("microphone", () -> microphone());
                test("ndk", () -> {
                    try (AssetFileDescriptor fd = clip()) {
                        ndk(fd.getParcelFileDescriptor().getFd(), fd.getStartOffset(), fd.getLength());
                    }
                });
                test("player", () -> player(holder.getSurface()));
                report("done", true);
                android.os.SystemClock.sleep(1000);  // for a screenshot of the player's last picture
                runOnUiThread(() -> finish());
            }
        }.start();
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {}

    private AssetFileDescriptor clip() {
        return getResources().openRawResourceFd(R.raw.clip);
    }

    private MediaExtractor open(String kind) throws Exception {
        final MediaExtractor e = new MediaExtractor();
        try (AssetFileDescriptor fd = clip()) {
            e.setDataSource(fd.getFileDescriptor(), fd.getStartOffset(), fd.getLength());
        }
        for (int i = 0; i < e.getTrackCount(); i++) {
            if (e.getTrackFormat(i).getString(MediaFormat.KEY_MIME).startsWith(kind)) e.selectTrack(i);
        }
        return e;
    }

    private void extractor() throws Exception {
        final MediaExtractor e = open("video/");
        final int track = e.getSampleTrackIndex();
        final MediaFormat f = e.getTrackFormat(track);
        report("tracks", e.getTrackCount());
        report("format", f.getString(MediaFormat.KEY_MIME) + " " + f.getInteger(MediaFormat.KEY_WIDTH) + "x" + f.getInteger(MediaFormat.KEY_HEIGHT) + " "
                + f.getLong(MediaFormat.KEY_DURATION) / 1000);
        final ByteBuffer buffer = ByteBuffer.allocateDirect(1 << 20);
        int samples = 0;
        while (e.readSampleData(buffer, 0) >= 0) {
            samples++;
            e.advance();
        }
        report("samples", samples);
        // Key frames are a second apart.
        final StringBuilder at = new StringBuilder();
        for (int mode : new int[] {MediaExtractor.SEEK_TO_PREVIOUS_SYNC, MediaExtractor.SEEK_TO_NEXT_SYNC, MediaExtractor.SEEK_TO_CLOSEST_SYNC}) {
            e.seekTo(1700000, mode);
            at.append(e.getSampleTime() / 1000).append(e.getSampleFlags() == MediaExtractor.SAMPLE_FLAG_SYNC ? "s " : " ");
        }
        report("seek", at.toString().trim());
        e.release();
        report("decoder", new MediaCodecList(MediaCodecList.REGULAR_CODECS).findDecoderForFormat(f) != null);
    }

    private static MediaFormat format(MediaExtractor e) {
        return e.getTrackFormat(e.getSampleTrackIndex());
    }

    private static String planes(Image image) {
        final Image.Plane[] p = image.getPlanes();
        final StringBuilder out = new StringBuilder();
        for (int[] at : new int[][] {{80, 60}, {240, 60}, {80, 180}, {240, 180}}) {
            if (p.length == 1) {
                final int i = at[1] * p[0].getRowStride() + at[0] * p[0].getPixelStride();
                for (int c = 0; c < 3; c++) out.append(p[0].getBuffer().get(i + c) & 255).append(c < 2 ? "," : " ");
            } else {
                out.append(p[0].getBuffer().get(at[1] * p[0].getRowStride() + at[0]) & 255);
                for (int c = 1; c < 3; c++) {
                    out.append(",").append(p[c].getBuffer().get(at[1] / 2 * p[c].getRowStride() + at[0] / 2 * p[c].getPixelStride()) & 255);
                }
                out.append(" ");
            }
        }
        return out.toString().trim();
    }

    /** Synchronous, sound and pictures as bytes. */
    private void bytes() throws Exception {
        for (String kind : new String[] {"video/", "audio/"}) {
            final MediaExtractor e = open(kind);
            final MediaCodec codec = MediaCodec.createDecoderByType(format(e).getString(MediaFormat.KEY_MIME));
            codec.configure(format(e), null, null, 0);
            codec.start();
            final MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            boolean fed = false;
            int buffers = 0;
            long total = 0;
            long last = -1;
            boolean ordered = true;
            for (;;) {
                if (!fed) {
                    final int in = codec.dequeueInputBuffer(1000);
                    if (in >= 0) {
                        final int n = e.readSampleData(codec.getInputBuffer(in), 0);
                        fed = n < 0;
                        codec.queueInputBuffer(in, 0, Math.max(n, 0), Math.max(0, e.getSampleTime()), fed ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                        e.advance();
                    }
                }
                final int out = codec.dequeueOutputBuffer(info, 1000);
                if (out == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    final MediaFormat f = codec.getOutputFormat();
                    if (kind.equals("audio/")) report("audio_format", f.getInteger(MediaFormat.KEY_SAMPLE_RATE) + "/" + f.getInteger(MediaFormat.KEY_CHANNEL_COUNT));
                }
                if (out < 0) continue;
                if (info.size > 0) {
                    ordered &= info.presentationTimeUs > last;
                    last = info.presentationTimeUs;
                    total += info.size;
                    if (++buffers == 1 && kind.equals("video/")) {
                        try (Image image = codec.getOutputImage(out)) {
                            report("image", planes(image));
                        }
                    }
                }
                codec.releaseOutputBuffer(out, false);
                if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break;
            }
            report(kind.equals("video/") ? "video_frames" : "audio_ms", kind.equals("video/") ? buffers + "/" + ordered : total / 2 * 1000 / 48000);
            codec.stop();
            codec.release();
            e.release();
        }
    }

    /** Asynchronous, to a surface; every picture is rendered. */
    private void decodeTo(Surface surface, final int pauseMs, final Runnable rendered) throws Exception {
        final MediaExtractor e = open("video/");
        final MediaCodec codec = MediaCodec.createDecoderByType("video/avc");
        final CountDownLatch end = new CountDownLatch(1);
        codec.setCallback(new MediaCodec.Callback() {
            private boolean mFed;

            @Override
            public void onInputBufferAvailable(MediaCodec c, int index) {
                if (mFed) return;
                final int n = e.readSampleData(c.getInputBuffer(index), 0);
                mFed = n < 0;
                c.queueInputBuffer(index, 0, Math.max(n, 0), Math.max(0, e.getSampleTime()), mFed ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                e.advance();
            }

            @Override
            public void onOutputBufferAvailable(MediaCodec c, int index, MediaCodec.BufferInfo info) {
                c.releaseOutputBuffer(index, info.size > 0);
                if (info.size > 0 && pauseMs > 0) android.os.SystemClock.sleep(pauseMs);
                if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) end.countDown();
            }

            @Override
            public void onError(MediaCodec c, MediaCodec.CodecException error) {
                report("async_error", error);
                end.countDown();
            }

            @Override
            public void onOutputFormatChanged(MediaCodec c, MediaFormat format) {}
        }, mHandler);
        codec.configure(format(e), surface, null, 0);
        codec.start();
        if (!end.await(10, TimeUnit.SECONDS)) report("async_error", "timeout");
        codec.release();
        e.release();
    }

    private void reader(final int format) throws Exception {
        final int[] count = {0};
        final String[] colours = {"", ""};
        final HandlerThread thread = new HandlerThread("images");
        thread.start();
        final ImageReader reader = ImageReader.newInstance(320, 240, format, 4);
        reader.setOnImageAvailableListener(r -> {
            final Image image = r.acquireNextImage();
            if (image == null) return;
            if (count[0]++ == 0) {
                colours[0] = planes(image);
                report("hardware_buffer_" + format, image.getHardwareBuffer().getWidth() + "x" + image.getHardwareBuffer().getHeight());
                image.getHardwareBuffer().close();
            }
            colours[1] = image.getTimestamp() / 1000000 + " " + planes(image);
            image.close();
        }, new Handler(thread.getLooper()));
        decodeTo(reader.getSurface(), 0, null);
        Thread.sleep(200);
        report("reader_" + format, count[0] + "/" + colours[0] + "/" + colours[1]);
        reader.close();
        thread.quitSafely();
    }

    private static FloatBuffer floats(float... values) {
        final FloatBuffer b = ByteBuffer.allocateDirect(4 * values.length).order(ByteOrder.nativeOrder()).asFloatBuffer();
        b.put(values).position(0);
        return b;
    }

    private static int shader(int type, String source) {
        final int s = GLES20.glCreateShader(type);
        GLES20.glShaderSource(s, source);
        GLES20.glCompileShader(s);
        final int[] ok = new int[1];
        GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0);
        if (ok[0] == 0) report("shader", GLES20.glGetShaderInfoLog(s));
        return s;
    }

    private void texture() throws Exception {
        final EGLDisplay display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        EGL14.eglInitialize(display, new int[1], 0, new int[1], 0);
        final EGLConfig[] config = new EGLConfig[1];
        EGL14.eglChooseConfig(display, new int[] {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_RED_SIZE, 8,
                EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8, EGL14.EGL_NONE}, 0, config, 0, 1, new int[1], 0);
        final EGLContext context = EGL14.eglCreateContext(display, config[0], EGL14.EGL_NO_CONTEXT, new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
        final EGLSurface surface = EGL14.eglCreatePbufferSurface(display, config[0], new int[] {EGL14.EGL_WIDTH, 320, EGL14.EGL_HEIGHT, 240, EGL14.EGL_NONE}, 0);
        EGL14.eglMakeCurrent(display, surface, surface, context);

        final int[] name = new int[1];
        GLES20.glGenTextures(1, name, 0);
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, name[0]);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR);
        final SurfaceTexture texture = new SurfaceTexture(name[0]);
        final int[] arrived = {0};
        texture.setOnFrameAvailableListener(t -> arrived[0]++, mHandler);
        final Surface producer = new Surface(texture);
        final Thread decoding = new Thread(() -> test("texture_decoding", () -> decodeTo(producer, 5, null)));
        decoding.start();

        final int program = GLES20.glCreateProgram();
        GLES20.glAttachShader(program, shader(GLES20.GL_VERTEX_SHADER,
                "attribute vec4 position; uniform mat4 transform; varying vec2 uv;\n"
                + "void main() { gl_Position = position; uv = (transform * vec4(position.xy * 0.5 + 0.5, 0.0, 1.0)).xy; }"));
        GLES20.glAttachShader(program, shader(GLES20.GL_FRAGMENT_SHADER,
                "#extension GL_OES_EGL_image_external : require\n"
                + "precision mediump float; uniform samplerExternalOES picture; varying vec2 uv;\n"
                + "void main() { gl_FragColor = texture2D(picture, uv); }"));
        GLES20.glLinkProgram(program);
        GLES20.glUseProgram(program);
        final int position = GLES20.glGetAttribLocation(program, "position");
        GLES20.glEnableVertexAttribArray(position);
        GLES20.glVertexAttribPointer(position, 2, GLES20.GL_FLOAT, false, 0, floats(-1, -1, 1, -1, -1, 1, 1, 1));

        final float[] transform = new float[16];
        String first = "";
        String last = "";
        long time = 0;
        int updates = 0;
        while (decoding.isAlive() || updates == 0) {
            final long now;
            if (updates % 2 == 0) {
                now = latch(texture, transform);
            } else {
                texture.updateTexImage();
                texture.getTransformMatrix(transform);
                now = texture.getTimestamp();
            }
            if (now != time || updates == 0) updates++;
            time = now;
            if (time == 0) {
                Thread.sleep(1);
                continue;
            }
            GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(program, "transform"), 1, false, transform, 0);
            GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);
            last = pixels();
            if (first.isEmpty()) first = last;
        }
        decoding.join();
        report("texture", first + "/" + last + "/" + time / 1000000);
        report("texture_updates", (updates > 10) + "/" + (arrived[0] > 80) + "/" + GLES20.glGetError());
        producer.release();
        texture.release();
        EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(display, surface);
        EGL14.eglDestroyContext(display, context);
    }

    /** Upper left, upper right, lower left, lower right. */
    private static String pixels() {
        final StringBuilder out = new StringBuilder();
        final ByteBuffer b = ByteBuffer.allocateDirect(4);
        for (int[] at : new int[][] {{80, 180}, {240, 180}, {80, 60}, {240, 60}}) {
            GLES20.glReadPixels(at[0], at[1], 1, 1, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, b);
            out.append(b.get(0) & 255).append(",").append(b.get(1) & 255).append(",").append(b.get(2) & 255).append(" ");
        }
        return out.toString().trim();
    }

    private static String colour(int c) {
        return Color.red(c) + "," + Color.green(c) + "," + Color.blue(c);
    }

    private void retriever() throws Exception {
        final MediaMetadataRetriever r = new MediaMetadataRetriever();
        try (AssetFileDescriptor fd = getAssets().openFd("clip.mp4")) {
            r.setDataSource(fd.getFileDescriptor(), fd.getStartOffset(), fd.getLength());
        }
        report("metadata", r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH) + " " + r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_DURATION) + " "
                + r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_HAS_AUDIO));
        final Bitmap before = r.getFrameAtTime(900000, MediaMetadataRetriever.OPTION_CLOSEST);
        final Bitmap after = r.getFrameAtTime(1100000, MediaMetadataRetriever.OPTION_CLOSEST);
        final Bitmap small = r.getScaledFrameAtTime(0, MediaMetadataRetriever.OPTION_CLOSEST_SYNC, 160, 160);
        report("frames", colour(before.getPixel(80, 60)) + " " + colour(after.getPixel(80, 60)) + " " + small.getWidth() + "x" + small.getHeight());
        r.release();
    }

    private void track() throws Exception {
        final AudioFormat format = new AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_FLOAT).setSampleRate(44100).setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).build();
        final AudioTrack t = new AudioTrack.Builder().setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build())
                .setAudioFormat(format).setBufferSizeInBytes(44100 * 8 / 10).build();
        final float[] tone = new float[44100];
        for (int i = 0; i < tone.length; i++) tone[i] = (float) Math.sin(i / 2 * 2 * Math.PI * 440 / 44100) * 0.1f;
        t.play();
        final long start = System.nanoTime();
        int written = 0;
        for (int i = 0; i < 2; i++) written += t.write(tone, 0, tone.length, AudioTrack.WRITE_BLOCKING);
        final long blocked = (System.nanoTime() - start) / 1000000;
        final AudioTimestamp at = new AudioTimestamp();
        final boolean stamped = t.getTimestamp(at);
        t.stop();
        Thread.sleep(400);
        report("track", written + "/" + (blocked > 700 && blocked < 1400) + "/" + (stamped && at.framePosition > 30000) + "/" + (Math.abs(t.getPlaybackHeadPosition() - 44100) < 500 || t.getPlaybackHeadPosition() == 0));
        t.release();
        report("track_released", t.getState());
    }

    private void trackStatic() throws Exception {
        final short[] tone = new short[4800];
        final AudioTrack t = new AudioTrack(android.media.AudioManager.STREAM_MUSIC, 48000, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT, tone.length * 2, AudioTrack.MODE_STATIC);
        final int before = t.getState();
        t.write(tone, 0, tone.length);
        t.setLoopPoints(0, 4800, -1);
        t.play();
        Thread.sleep(500);
        report("track_static", before + "/" + t.getState() + "/" + (t.getPlaybackHeadPosition() > 9600));
        t.release();
    }

    private void record() throws Exception {
        final int min = android.media.AudioRecord.getMinBufferSize(48000, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
        final android.media.AudioRecord r = new android.media.AudioRecord(android.media.MediaRecorder.AudioSource.MIC, 48000,
                AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, Math.max(min, 9600));
        final int[] periods = {0};
        r.setRecordPositionUpdateListener(new android.media.AudioRecord.OnRecordPositionUpdateListener() {
            @Override
            public void onMarkerReached(android.media.AudioRecord recorder) {}

            @Override
            public void onPeriodicNotification(android.media.AudioRecord recorder) {
                periods[0]++;
            }
        }, mHandler);
        r.setPositionNotificationPeriod(4800);
        r.startRecording();
        final short[] heard = new short[24000];
        final int got = r.read(heard, 0, heard.length);
        final ByteBuffer direct = ByteBuffer.allocateDirect(960);
        final int more = r.read(direct, 960);
        final int state = r.getRecordingState();
        r.stop();
        r.release();
        int waves = 0;
        for (int i = 1; i < got; i++) if (heard[i - 1] < 0 && heard[i] >= 0) waves++;
        report("record", got + " " + waves + " " + more + " " + state + " " + r.getState() + " " + (periods[0] >= 4 && periods[0] <= 6));
    }

    private static MediaDataSource memory(InputStream in) throws Exception {
        final java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        final byte[] part = new byte[4096];
        for (int n; (n = in.read(part)) > 0;) out.write(part, 0, n);
        in.close();
        final byte[] all = out.toByteArray();
        return new MediaDataSource() {
            @Override
            public int readAt(long position, byte[] buffer, int offset, int size) {
                if (position >= all.length) return -1;
                final int n = (int) Math.min(size, all.length - position);
                System.arraycopy(all, (int) position, buffer, offset, n);
                return n;
            }

            @Override
            public long getSize() {
                return all.length;
            }

            @Override
            public void close() {}
        };
    }

    private void player(Surface surface) throws Exception {
        final MediaPlayer[] made = new MediaPlayer[1];
        final CountDownLatch prepared = new CountDownLatch(1);
        final CountDownLatch completed = new CountDownLatch(1);
        final CountDownLatch sought = new CountDownLatch(1);
        final StringBuilder events = new StringBuilder();
        final CountDownLatch created = new CountDownLatch(1);
        mHandler.post(() -> {
            made[0] = new MediaPlayer();  // its events come on this thread
            created.countDown();
        });
        created.await();
        final MediaPlayer p = made[0];
        p.setDataSource(memory(getAssets().open("clip.mp4")));
        p.setSurface(surface);
        p.setOnPreparedListener(m -> prepared.countDown());
        p.setOnCompletionListener(m -> completed.countDown());
        p.setOnSeekCompleteListener(m -> sought.countDown());
        p.setOnVideoSizeChangedListener((m, width, height) -> events.append("size ").append(width).append("x").append(height).append(" "));
        p.setOnInfoListener((m, what, extra) -> {
            if (what == MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START) events.append("rendering ");
            return true;
        });
        p.setOnErrorListener((m, what, extra) -> {
            events.append("error ").append(what).append("/").append(extra);
            return false;
        });
        p.prepareAsync();
        report("player_prepared", prepared.await(5, TimeUnit.SECONDS) + "/" + p.getDuration() + "/" + p.getTrackInfo().length);
        final long start = System.nanoTime();
        p.start();
        Thread.sleep(600);
        final int early = p.getCurrentPosition();
        report("player_early", early > 300 && early < 900 ? "ok" : early);
        Thread.sleep(1000);
        final int later = p.getCurrentPosition() - early;
        report("player_later", later > 900 && later < 1100 ? "ok" : later);
        report("player_completed", completed.await(4, TimeUnit.SECONDS) + "/" + p.isPlaying());
        final long took = (System.nanoTime() - start) / 1000000;
        report("player_took", took > 2800 && took < 3700 ? "ok" : took);
        p.seekTo(500, MediaPlayer.SEEK_CLOSEST);
        report("player_seek", sought.await(3, TimeUnit.SECONDS) + "/" + p.getCurrentPosition());
        Thread.sleep(300);
        report("player_events", events.toString().trim());
        report("player_paused", p.getCurrentPosition());
        p.setLooping(true);
        p.start();
        Thread.sleep(3200);
        report("player_loops", p.isPlaying() + "/" + (p.getCurrentPosition() < 2000));
        p.pause();
        p.seekTo(500, MediaPlayer.SEEK_CLOSEST);
    }
}
