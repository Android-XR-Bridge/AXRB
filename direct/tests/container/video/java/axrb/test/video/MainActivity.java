package axrb.test.video;

import android.app.Activity;
import android.content.res.AssetFileDescriptor;
import android.graphics.Canvas;
import android.media.MediaPlayer;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.TextView;

/** Plays the clip beneath translucent controls. Keys change what shows; nothing of it is ever black. */
public class MainActivity extends Activity {
    private FrameLayout root, group;
    private Video main, second;
    private SurfaceView drawn;
    private View bar;
    private TextView text;
    private boolean playing = true, small, onTop;
    private int step, seconds = 12;

    static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    /** A looping player with a view of its own. */
    private class Video implements SurfaceHolder.Callback {
        final SurfaceView view = new SurfaceView(MainActivity.this);
        final MediaPlayer player = new MediaPlayer();
        private boolean prepared;
        private final Runnable pause = new Runnable() {
            @Override
            public void run() {
                if (!playing && player.isPlaying()) player.pause();
            }
        };

        Video() {
            view.getHolder().addCallback(this);
        }

        @Override
        public void surfaceCreated(SurfaceHolder holder) {
            try {
                player.setDisplay(holder);
                if (prepared) return;
                prepared = true;
                try (AssetFileDescriptor clip = getAssets().openFd("clip.mp4")) {
                    player.setDataSource(clip.getFileDescriptor(), clip.getStartOffset(), clip.getLength());
                }
                player.setLooping(true);
                player.prepare();
                player.start();
                view.postDelayed(pause, 100);  // with a picture
            } catch (Exception e) {
                Log.e("Test", "FATAL EXCEPTION", e);
            }
        }

        @Override
        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

        @Override
        public void surfaceDestroyed(SurfaceHolder holder) {
            player.setDisplay(null);
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        root = new FrameLayout(this);
        root.setBackgroundColor(0xff204060);
        group = new FrameLayout(this);
        root.addView(group, new FrameLayout.LayoutParams(-1, -1));
        main = new Video();
        group.addView(main.view, new FrameLayout.LayoutParams(-1, -1));
        bar = new View(this);
        bar.setBackgroundColor(0x80ff8000);
        root.addView(bar, new FrameLayout.LayoutParams(-1, 40, Gravity.BOTTOM));
        text = new TextView(this);
        text.setText("0:12 / 3:45");
        text.setTextColor(0xc0ffffff);
        text.setBackgroundColor(0x60804020);
        root.addView(text, new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM));
        setContentView(root);
        root.setFocusableInTouchMode(true);
        root.requestFocus();
    }

    private static FrameLayout.LayoutParams at(int left, int top, int width, int height) {
        final FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(width, height);
        p.leftMargin = left;
        p.topMargin = top;
        return p;
    }

    @Override
    public boolean onKeyDown(int code, KeyEvent event) {
        switch (code) {
            case KeyEvent.KEYCODE_P:  // pause and play
                playing = !playing;
                for (Video v : new Video[] {main, second}) {
                    if (v == null) continue;
                    if (playing) v.player.start();
                    else v.player.pause();
                }
                break;
            case KeyEvent.KEYCODE_C:  // the controls
                bar.setVisibility(bar.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE);
                text.setVisibility(bar.getVisibility());
                break;
            case KeyEvent.KEYCODE_L:  // only their text
                text.setText("0:" + ++seconds + " / 3:45");
                break;
            case KeyEvent.KEYCODE_S:  // small, at an odd place
                small = !small;
                main.view.setLayoutParams(small ? at(71, 37, 201, 127) : new FrameLayout.LayoutParams(-1, -1));
                break;
            case KeyEvent.KEYCODE_M:  // moves, partly out of the window at times
                step = (step + 1) % 7;
                main.view.setTranslationX(step * 31 - 90);
                main.view.setTranslationY(60 - step * 23);
                break;
            case KeyEvent.KEYCODE_V:  // its surface goes, or comes back
                main.view.setVisibility(main.view.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE);
                break;
            case KeyEvent.KEYCODE_G:  // hidden with what it is in; the surface stays
                group.setVisibility(group.getVisibility() == View.VISIBLE ? View.INVISIBLE : View.VISIBLE);
                break;
            case KeyEvent.KEYCODE_T:
                onTop = !onTop;
                main.view.setZOrderOnTop(onTop);
                break;
            case KeyEvent.KEYCODE_D:  // a drawn surface above a part of it
                if (drawn == null) {
                    drawn = new SurfaceView(this);
                    drawn.getHolder().addCallback(new SurfaceHolder.Callback() {
                        @Override
                        public void surfaceCreated(SurfaceHolder holder) {
                            final Canvas canvas = holder.lockCanvas();
                            canvas.drawColor(0xff30c0c0);
                            holder.unlockCanvasAndPost(canvas);
                        }

                        @Override
                        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

                        @Override
                        public void surfaceDestroyed(SurfaceHolder holder) {}
                    });
                    root.addView(drawn, 1, at(120, 90, 100, 60));
                } else {
                    root.removeView(drawn);
                    drawn = null;
                }
                break;
            case KeyEvent.KEYCODE_N:  // another video above it
                if (second == null) {
                    second = new Video();
                    root.addView(second.view, 1, at(210, 130, 150, 101));
                } else {
                    root.removeView(second.view);
                    second.player.release();
                    second = null;
                }
                break;
            case KeyEvent.KEYCODE_1:  // the clip as OpenGL ES textures
            case KeyEvent.KEYCODE_2:
                new Thread("textures") {
                    @Override
                    public void run() {
                        try {
                            new Textures(getAssets(), code).run(200);
                        } catch (Exception e) {
                            Log.e("Test", "FATAL EXCEPTION", e);
                        }
                        runOnUiThread(() -> finish());
                    }
                }.start();
                break;
            default:
                return super.onKeyDown(code, event);
        }
        return true;
    }
}
