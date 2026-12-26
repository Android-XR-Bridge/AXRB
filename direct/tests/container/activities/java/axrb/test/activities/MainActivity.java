package axrb.test.activities;

import android.animation.ValueAnimator;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.util.ArrayList;

/**
 * Activities on top of each other. Each has a name (A, B, ...) and a colour, and A
 * a surface that a thread draws on. Keys of the front one open, close and change
 * pages. Every call is told in its order, and key S tells how often each page was
 * measured and drawn since the last time.
 */
public class MainActivity extends Activity {
    public static class Opaque extends MainActivity {}

    public static class Clear extends MainActivity {}

    public static class Floating extends MainActivity {}

    /** Ends before it was seen. */
    public static class Brief extends MainActivity {
        @Override
        protected void onCreate(Bundle state) {
            super.onCreate(state);
            finish();
        }
    }

    private static final int[] COLORS = {0xffc02020, 0xff20a020, 0xff2040c0, 0xffc0a020, 0xff20a0a0, 0xffa020a0};
    private static final ArrayList<MainActivity> pages = new ArrayList<>();
    private static int created;

    String name;
    private Marker marker;
    private ScrollView scroll;
    private Drawn drawn;

    static void result(String key, Object value) {
        Log.i("ContainerTest", "RESULT " + key + "=" + value);
    }

    void tell(String what) {
        result("calls", name + "." + what);
    }

    /** The page's colour, a square that moves, and the counts. */
    private class Marker extends View {
        int measures, draws, ticks;
        private final int color;
        private final Paint white = new Paint();

        Marker(Context context, int color) {
            super(context);
            this.color = color;
            white.setColor(0xffffffff);
        }

        void move() {
            final ValueAnimator animator = ValueAnimator.ofInt(0, 300);
            animator.setDuration(400);
            animator.addUpdateListener(a -> {
                ticks++;
                invalidate();
            });
            animator.start();
        }

        @Override
        protected void onMeasure(int width, int height) {
            measures++;
            super.onMeasure(width, height);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            draws++;
            if (MainActivity.this instanceof Clear) canvas.drawRect(0, 0, 100, 100, white);
            else canvas.drawColor(color);
            canvas.drawRect(100 + ticks % 60 * 5, 10, 140 + ticks % 60 * 5, 50, white);
        }

        @Override
        protected void onWindowVisibilityChanged(int visibility) {
            super.onWindowVisibilityChanged(visibility);
            tell("window " + (visibility == VISIBLE ? "visible" : visibility == GONE ? "gone" : "invisible"));
        }
    }

    /** Drawn by a thread that only the loss of its surface stops. */
    private class Drawn extends SurfaceView implements SurfaceHolder.Callback, Runnable {
        volatile boolean going;
        volatile int frames;
        private Thread thread;

        Drawn(Context context) {
            super(context);
            getHolder().addCallback(this);
        }

        @Override
        public void surfaceCreated(SurfaceHolder holder) {
            tell("surfaceCreated");
            going = true;
            thread = new Thread(this);
            thread.start();
        }

        @Override
        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

        @Override
        public void surfaceDestroyed(SurfaceHolder holder) {
            tell("surfaceDestroyed");
            going = false;
            try {
                thread.join();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }

        @Override
        public void run() {
            while (going) {
                final Canvas canvas = getHolder().lockCanvas();
                if (canvas == null) continue;
                canvas.drawColor(0xffff8000);
                getHolder().unlockCanvasAndPost(canvas);
                frames++;
            }
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (!getIntent().hasExtra("name")) getIntent().putExtra("name", String.valueOf((char) ('A' + created++)));
        name = getIntent().getStringExtra("name");
        tell("onCreate");
        final MainActivity old = find(name);
        if (old != null) pages.set(pages.indexOf(old), this);  // of which this one is made
        else pages.add(this);

        final FrameLayout root = new FrameLayout(this);
        marker = new Marker(this, COLORS[(name.charAt(0) - 'A') % COLORS.length]);
        root.addView(marker, new FrameLayout.LayoutParams(-1, this instanceof Floating ? 200 : -1));
        final LinearLayout list = new LinearLayout(this);
        list.setOrientation(LinearLayout.VERTICAL);
        for (int i = 0; i < 40; i++) {
            final TextView row = new TextView(this);
            row.setText("Row " + i + " of page " + name + ", with as much text as a list has in each of its rows");
            row.setTextSize(18);
            list.addView(row, new LinearLayout.LayoutParams(-1, 40));
        }
        scroll = new ScrollView(this);
        scroll.addView(list);
        if (this instanceof Opaque || getClass() == MainActivity.class) {
            final FrameLayout.LayoutParams at = new FrameLayout.LayoutParams(-1, -1);
            at.topMargin = 100;
            root.addView(scroll, at);
        }
        if (name.equals("A")) {
            drawn = new Drawn(this);
            final FrameLayout.LayoutParams at = new FrameLayout.LayoutParams(200, 150, Gravity.BOTTOM | Gravity.RIGHT);
            root.addView(drawn, at);
        }
        root.setFocusableInTouchMode(true);
        setContentView(root);
        root.requestFocus();
    }

    private static MainActivity find(String name) {
        for (MainActivity page : pages) if (page.name.equals(name)) return page;
        return null;
    }

    private void open(Class<?> kind) {
        startActivityForResult(new Intent(this, kind), 1);
    }

    @Override
    public boolean onKeyDown(int code, KeyEvent event) {
        final MainActivity below = pages.indexOf(this) > 0 ? pages.get(pages.indexOf(this) - 1) : null;
        switch (code) {
            case KeyEvent.KEYCODE_O: open(Opaque.class); break;
            case KeyEvent.KEYCODE_T: open(Clear.class); break;
            case KeyEvent.KEYCODE_D: open(Floating.class); break;
            case KeyEvent.KEYCODE_B: open(Brief.class); break;
            case KeyEvent.KEYCODE_X: finish(); break;
            case KeyEvent.KEYCODE_U: below.recreate(); break;
            case KeyEvent.KEYCODE_H: new AlertDialog.Builder(below).setMessage("Of page " + below.name).show(); break;
            case KeyEvent.KEYCODE_M: pages.get(0).marker.move(); break;
            case KeyEvent.KEYCODE_W: scroll.scrollTo(0, 200); break;
            case KeyEvent.KEYCODE_S:
                final StringBuilder counts = new StringBuilder();
                for (MainActivity p : pages) {
                    counts.append(p.name).append(" measured ").append(p.marker.measures).append(" drawn ").append(p.marker.draws).append(" ticks ")
                            .append(p.marker.ticks).append(" posted ").append(p.drawn == null ? 0 : p.drawn.frames).append(" scroll ")
                            .append(p.scroll.getScrollY()).append(" focus ").append(p.getCurrentFocus() != null).append(p.hasWindowFocus()).append("; ");
                    p.marker.measures = p.marker.draws = 0;
                }
                result("counts", counts);
                break;
            default: return super.onKeyDown(code, event);
        }
        return true;
    }

    @Override
    protected void onRestart() {
        super.onRestart();
        tell("onRestart");
    }

    @Override
    protected void onStart() {
        super.onStart();
        tell("onStart");
    }

    @Override
    protected void onResume() {
        super.onResume();
        tell("onResume");
    }

    @Override
    protected void onPause() {
        super.onPause();
        tell("onPause");
    }

    @Override
    protected void onStop() {
        super.onStop();
        tell("onStop");
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        tell("onActivityResult");
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        tell("onDestroy");
        if (isFinishing()) pages.remove(this);
    }
}
