package axrb.test.views;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.os.Bundle;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewOutlineProvider;
import android.view.WindowManager;
import android.widget.FrameLayout;

/** A SurfaceView drawn by a thread of its own, with a view above it, and a small window with a hole and round corners. */
public class SurfaceActivity extends Activity implements SurfaceHolder.Callback, Runnable {
    private SurfaceHolder mHolder;
    private Thread mThread;
    private volatile boolean mRunning;
    private View mWindow;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.WHITE);
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(400, 300, Gravity.TOP | Gravity.LEFT);
        p.leftMargin = 50;
        p.topMargin = 40;
        root.addView(surface, p);
        View above = new View(this);
        above.setBackgroundColor(0xff0000ff);
        FrameLayout.LayoutParams q = new FrameLayout.LayoutParams(100, 100, Gravity.TOP | Gravity.LEFT);
        q.leftMargin = 60;
        q.topMargin = 50;
        root.addView(above, q);
        above.setOnClickListener(v -> new AlertDialog.Builder(this).setTitle("Question").setMessage("Leave?")
                .setPositiveButton("Yes", (d, which) -> {
                    Report.result("dialog", which);
                    setResult(RESULT_OK);
                    finish();
                }).setNegativeButton("No", null).show());
        setContentView(root);
        root.post(this::addWindow);
    }

    private void addWindow() {
        mWindow = new View(this) {
            @Override
            protected void onDraw(Canvas canvas) {
                canvas.drawColor(0xffff0000);
                final Paint paint = new Paint();
                paint.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.CLEAR));
                canvas.drawRect(20, 20, 60, 60, paint);
            }
        };
        mWindow.setOutlineProvider(new ViewOutlineProvider() {
            @Override
            public void getOutline(View v, Outline outline) {
                outline.setRoundRect(0, 0, 80, 80, 20);
            }
        });
        mWindow.setClipToOutline(true);
        final WindowManager.LayoutParams p = new WindowManager.LayoutParams(80, 80, WindowManager.LayoutParams.TYPE_APPLICATION,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE, PixelFormat.TRANSLUCENT);
        p.gravity = Gravity.TOP | Gravity.LEFT;
        p.x = 600;
        p.y = 200;
        getWindowManager().addView(mWindow, p);
    }

    @Override
    protected void onDestroy() {
        getWindowManager().removeView(mWindow);
        super.onDestroy();
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        mHolder = holder;
        mRunning = true;
        mThread = new Thread(this, "drawing");
        mThread.start();
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        Report.result("surface", width + "x" + height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        mRunning = false;
        try {
            mThread.join();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        Report.result("surface_destroyed", true);
    }

    @Override
    public void run() {
        Paint paint = new Paint();
        paint.setColor(0xffff0000);
        long start = System.nanoTime();
        int frames = 0;
        while (mRunning) {
            Canvas canvas = mHolder.lockCanvas();
            if (canvas == null) continue;
            canvas.drawColor(0xff00c000);
            canvas.drawRect(200, 150, 400, 300, paint);
            mHolder.unlockCanvasAndPost(canvas);
            frames++;
        }
        double seconds = (System.nanoTime() - start) / 1e9;
        Report.result("surface_fps", Math.round(frames / seconds));
    }
}
