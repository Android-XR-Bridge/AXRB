package axrb.test.layers;

import android.app.Activity;
import android.content.res.AssetFileDescriptor;
import android.graphics.Canvas;
import android.graphics.Color;
import android.media.MediaPlayer;
import android.os.Bundle;
import android.util.Log;
import android.view.Surface;

/**
 * Plays assets/clip.mp4 (the media test's) into the Surface of an OpenXR swapchain, draws to another one with a Canvas
 * and shows both in every kind of composition layer (native.cpp). Where the runtime has no codecs (macOS, Linux) it
 * draws the clip's last picture itself, and reports video=drawn.
 */
public class MainActivity extends Activity {
    static {
        System.loadLibrary("layerstest");
    }

    static native boolean start(Activity activity);
    static native Surface surface(int width, int height);
    /** Ends `frames` frames with the layers of a case of test_xr.py. */
    static native void show(String name, int frames);
    static native void stop();

    static void report(String name, Object value) {
        Log.i("XrTest", "RESULT " + name + "=" + value);
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try {
                run();
            } catch (Throwable t) {
                Log.e("XrTest", "failed", t);
                report("exception", t);
            }
            finish();
        }, "xr").start();
    }

    private void run() throws Exception {
        report("start", start(this));
        // Twice the clip's size: its pictures decide, and the layers' rectangles follow them.
        final Surface video = surface(640, 480), canvas = surface(64, 32);
        report("surfaces", video.isValid() + "/" + canvas.isValid());
        show("empty", 5);
        final android.graphics.Paint paint = new android.graphics.Paint();
        final MediaPlayer player = new MediaPlayer();
        boolean plays = true;
        try (AssetFileDescriptor file = getAssets().openFd("clip.mp4")) {
            player.setDataSource(file.getFileDescriptor(), file.getStartOffset(), file.getLength());
        } catch (java.io.IOException e) {
            plays = false;
        }
        report("video", plays ? "played" : "drawn");
        if (plays) {
            player.setSurface(video);
            player.prepare();
            player.start();
            while (player.getCurrentPosition() < 1300) show("video", 5);
            player.pause();
        } else {
            final Canvas c = video.lockCanvas(null);
            final int[] colours = {Color.YELLOW, Color.GREEN, Color.BLUE, Color.WHITE};
            for (int i = 0; i < 4; i++) {
                paint.setColor(colours[i]);
                c.drawRect(i % 2 * 320, i / 2 * 240, i % 2 * 320 + 320, i / 2 * 240 + 240, paint);
            }
            video.unlockCanvasAndPost(c);
        }
        show("video", 10);
        final Canvas c = canvas.lockCanvas(null);
        c.drawColor(Color.argb(0, 0, 0, 0), android.graphics.PorterDuff.Mode.SRC);
        paint.setColor(Color.argb(255, 0, 0, 255));
        c.drawRect(32, 0, 64, 32, paint);
        canvas.unlockCanvasAndPost(c);
        for (String name : new String[] {"canvas", "part", "sphere", "turned", "half", "dome", "old", "cube", "cylinder", "flipped", "tinted", "added", "order", "eyes"}) show(name, 6);
        player.release();
        stop();
        report("done", true);
    }
}
