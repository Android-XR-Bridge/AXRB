package axrb.test.minimized;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.SurfaceTexture;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioTrack;
import android.opengl.GLES20;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Log;
import android.view.Choreographer;
import android.view.KeyEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.LinearLayout;
import java.util.concurrent.atomic.AtomicIntegerArray;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

/** Draws in several ways at once and tells twice a second how often each came round. */
public class MainActivity extends Activity {
    private static final int VIEWS = 0, FRAMES = 1, CANVAS = 2, SOUND = 3, GL = 4, TIMER = 5, WAYS = 6;

    private final AtomicIntegerArray counts = new AtomicIntegerArray(WAYS);
    private LinearLayout root;
    private volatile int color = Color.RED;

    static void result(String name, Object value) {
        Log.i("ContainerTest", "RESULT " + name + "=" + value);
    }

    /** Draws itself again and again. */
    private class Animated extends View {
        Animated(Context context) {
            super(context);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            canvas.drawColor(color);
            counts.incrementAndGet(VIEWS);
            invalidate();
        }
    }

    /** A loop on a thread of its own, which nothing but the display holds back; with sound it also makes that. */
    private class Drawn extends SurfaceView implements SurfaceHolder.Callback, Runnable {
        private final boolean sound;
        private volatile boolean going;
        private Thread thread;

        Drawn(Context context, boolean sound) {
            super(context);
            this.sound = sound;
            getHolder().addCallback(this);
        }

        @Override
        public void surfaceCreated(SurfaceHolder holder) {
            going = true;
            thread = new Thread(this);
            thread.start();
        }

        @Override
        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

        @Override
        public void surfaceDestroyed(SurfaceHolder holder) {
            going = false;
            try {
                thread.join();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }

        @Override
        public void run() {
            final short[] samples = new short[480];  // 10 ms
            AudioTrack track = null;
            if (sound) {
                track = new AudioTrack(AudioManager.STREAM_MUSIC, 48000, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT, 4800, AudioTrack.MODE_STREAM);
                track.play();
            }
            while (going) {
                if (track != null) track.write(samples, 0, samples.length);
                final Canvas canvas = getHolder().lockCanvas();
                if (canvas == null) continue;
                canvas.drawColor(color);
                getHolder().unlockCanvasAndPost(canvas);
                counts.incrementAndGet(sound ? SOUND : CANVAS);
            }
            if (track != null) track.release();
        }
    }

    private void add(View view) {
        root.addView(view, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1));
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        root = new LinearLayout(this);
        add(new Animated(this));
        add(new Drawn(this, false));
        add(new Drawn(this, true));
        setContentView(root);

        final Handler main = new Handler();
        main.post(new Runnable() {
            @Override
            public void run() {
                counts.incrementAndGet(TIMER);
                main.postDelayed(this, 50);
            }
        });
        final HandlerThread other = new HandlerThread("frames");
        other.start();
        new Handler(other.getLooper()).post(new Runnable() {
            @Override
            public void run() {
                Choreographer.getInstance().postFrameCallback(new Choreographer.FrameCallback() {
                    @Override
                    public void doFrame(long time) {
                        counts.incrementAndGet(FRAMES);
                        Choreographer.getInstance().postFrameCallback(this);
                    }
                });
            }
        });
        new Thread() {
            @Override
            public void run() {
                long last = SystemClock.uptimeMillis();
                for (;;) {
                    SystemClock.sleep(500);
                    final long now = SystemClock.uptimeMillis();
                    final StringBuilder rates = new StringBuilder();
                    for (int i = 0; i < WAYS; i++) rates.append(i == 0 ? "" : " ").append(counts.getAndSet(i, 0) * 1000 / (now - last));
                    last = now;
                    result("rates", rates);
                }
            }
        }.start();
    }

    @Override
    public boolean onKeyDown(int code, KeyEvent event) {
        switch (code) {
            case KeyEvent.KEYCODE_A: {
                final long start = SystemClock.uptimeMillis();
                final ValueAnimator animator = ValueAnimator.ofFloat(0, 1).setDuration(300);
                animator.addListener(new AnimatorListenerAdapter() {
                    @Override
                    public void onAnimationEnd(Animator animation) {
                        result("animated", SystemClock.uptimeMillis() - start);
                    }
                });
                animator.start();
                break;
            }
            case KeyEvent.KEYCODE_C:
                color = Color.BLUE;
                break;
            case KeyEvent.KEYCODE_G: {
                final GLSurfaceView view = new GLSurfaceView(this);
                view.setEGLContextClientVersion(2);
                view.setRenderer(new GLSurfaceView.Renderer() {
                    @Override
                    public void onSurfaceCreated(GL10 gl, EGLConfig config) {}

                    @Override
                    public void onSurfaceChanged(GL10 gl, int width, int height) {}

                    @Override
                    public void onDrawFrame(GL10 gl) {
                        GLES20.glClearColor(0, 1, 0, 1);
                        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
                        counts.incrementAndGet(GL);
                    }
                });
                add(view);
                break;
            }
            case KeyEvent.KEYCODE_Q:  // as a video for OpenGL ES does
                new Thread() {
                    @Override
                    public void run() {
                        final Surface queue = new Surface(new SurfaceTexture(0));
                        for (;;) {
                            queue.unlockCanvasAndPost(queue.lockCanvas(null));
                            SystemClock.sleep(200);
                        }
                    }
                }.start();
                break;
            default:
                return super.onKeyDown(code, event);
        }
        result("key", code);
        return true;
    }
}
