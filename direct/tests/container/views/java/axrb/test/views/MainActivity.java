package axrb.test.views;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.LocaleManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.os.AsyncTask;
import android.os.Build;
import android.os.Bundle;
import android.os.LocaleList;
import android.util.DisplayMetrics;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.Locale;

public class MainActivity extends Activity {
    static {
        System.loadLibrary("viewstest");
    }

    static native int fillBitmap(Bitmap bitmap, int color);

    static native String selfTest(String directory);

    static native void watchLooper();

    static class Names {
        static native int pick(int number);

        static native int pick(String text, int[] numbers);

        static native int under_score();

        static native int missing();
    }

    private int mCount;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        setContentView(R.layout.main);
        Report.result("application", TestApplication.sCreated);
        Report.result("title", getTitle());
        Report.result("clipped_children", ClippedChildren.check(this));
        Report.result("model", Build.MANUFACTURER + "/" + Build.MODEL);
        Report.result("xr_feature", getPackageManager().hasSystemFeature("android.hardware.vr.headtracking"));
        Report.result("touch_feature", getPackageManager().hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN));
        DisplayMetrics m = getResources().getDisplayMetrics();
        Report.result("display", m.widthPixels + "x" + m.heightPixels + "@" + m.densityDpi);
        Report.result("orientation", getResources().getConfiguration().orientation);
        Report.result("sdk", getApplicationInfo().targetSdkVersion + "/" + Build.VERSION.SDK_INT);
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        ActivityManager manager = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        manager.getMemoryInfo(memory);
        Report.result("memory", memory.totalMem);
        Report.result("heap", (TestApplication.MAX_MEMORY >> 20) + " of " + manager.getMemoryClass() + "/" + manager.getLargeMemoryClass());
        Report.result("memory_low", memory.lowMemory);
        android.os.Debug.MemoryInfo own = new android.os.Debug.MemoryInfo();
        android.os.Debug.getMemoryInfo(own);
        Report.result("memory_own", own.getTotalPss() / 1024);

        final Button count = findViewById(R.id.count);
        count.setOnClickListener(v -> {
            mCount++;
            count.setText("Count " + mCount);
            Report.result("count", mCount);
        });
        count.setOnLongClickListener(v -> {
            Report.result("long_click", true);
            return true;
        });
        findViewById(R.id.next).setOnClickListener(v -> startActivityForResult(new Intent(this, SurfaceActivity.class), 5));
        ((android.widget.CheckBox) findViewById(R.id.check)).setOnCheckedChangeListener(
                (v, checked) -> Report.result("checked", checked));
        final EditText edit = findViewById(R.id.edit);
        edit.setOnFocusChangeListener((v, focused) -> Report.result("edit_focus", focused));
        edit.setOnKeyListener((v, code, event) -> {
            if (code != KeyEvent.KEYCODE_ENTER || event.getAction() != KeyEvent.ACTION_DOWN) return false;
            Report.result("typed", edit.getText());
            return true;
        });
        final ScrollView scroll = findViewById(R.id.scroll);
        scroll.setOnScrollChangeListener((v, x, y, ox, oy) -> Report.result("scrolled", y > 0));

        Report.result("text_lines", TextLayout.lines(this));
        Report.result("text_typing", TextLayout.typing(this));
        Report.result("text_strips", TextLayout.strips(this));
        Bitmap bitmap = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888);
        Report.result("jnigraphics", fillBitmap(bitmap, 0xff112233) + ":" + Integer.toHexString(bitmap.getPixel(3, 3)));
        BitmapConfigs.report();
        BitmapReuse.report(this);
        BitmapParcels.report(this);
        ColorFilters.report(this);
        BitmapShaders.report(this);
        Xfermodes.report(this);
        MixedShaders.report();
        SweepGradients.report(this);
        ClipPaths.report(this);
        ViewAlphas.report(this);
        if (System.getenv("AXRB_DIRECT_QUICK_PIXELS") != null) PixelCopies.report();
        String missing = "bound";
        try {
            Names.missing();
        } catch (UnsatisfiedLinkError e) {
            missing = "missing";
        }
        Report.result("native_names", Names.pick(0) + " " + Names.pick("", null) + " " + Names.under_score() + " " + missing);
        Report.result("native", selfTest(getFilesDir().getAbsolutePath()));
        watchLooper();
        if (System.getenv("AXRB_TEST_REDRAW") != null) {
            findViewById(R.id.next).postDelayed(() -> {
                startActivity(new Intent(this, RedrawActivity.class));
                finish();
            }, 200);
        }
        storage();
        network();
    }

    private void storage() {
        try {
            SharedPreferences prefs = getSharedPreferences("test", MODE_PRIVATE);
            int runs = prefs.getInt("runs", 0) + 1;
            prefs.edit().putInt("runs", runs).commit();
            Report.result("runs", runs);
            Report.result("languages", getSystemService(LocaleManager.class).getApplicationLocales().toLanguageTags() + " " + Locale.getDefault().getLanguage());
            File file = new File(getExternalFilesDir(null), "shared.txt");
            try (FileOutputStream out = new FileOutputStream(file)) {
                out.write(65);
            }
            Report.result("external", file.length());
            try (BufferedReader in = new BufferedReader(new InputStreamReader(getAssets().open("note.txt")))) {
                Report.result("asset", in.readLine());
            }
        } catch (java.io.IOException e) {
            Report.result("storage_error", e);
        }
    }

    /** A TCP exchange over the loopback interface, off the main thread. */
    private void network() {
        new AsyncTask<Void, Void, String>() {
            @Override
            protected String doInBackground(Void... none) {
                try (ServerSocket server = new ServerSocket(0, 50, java.net.InetAddress.getLoopbackAddress())) {
                    Thread client = new Thread(() -> {
                        try (Socket s = new Socket("127.0.0.1", server.getLocalPort())) {
                            s.getOutputStream().write("ping\n".getBytes());
                        } catch (java.io.IOException e) {
                            Report.result("network_error", e);
                        }
                    });
                    client.start();
                    try (Socket s = server.accept()) {
                        return new BufferedReader(new InputStreamReader(s.getInputStream())).readLine();
                    }
                } catch (java.io.IOException e) {
                    return e.toString();
                }
            }

            @Override
            protected void onPostExecute(String text) {
                Report.result("network", text);
            }
        }.execute();
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (event.getAction() == MotionEvent.ACTION_DOWN) Report.result("touch", (int) event.getX() + "," + (int) event.getY());
        countMoves(event);
        return super.dispatchTouchEvent(event);
    }

    private final java.util.ArrayList<float[]> moves = new java.util.ArrayList<>();
    private int moveEvents;

    /** Is too slow for the swipe's moves: those in between come as history, all of them and in order. */
    private void countMoves(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN) {
            moves.clear();
            moveEvents = 0;
        } else if (e.getActionMasked() == MotionEvent.ACTION_MOVE) {
            for (int i = 0; i < e.getHistorySize(); i++) moves.add(new float[] {e.getHistoricalY(i), e.getHistoricalEventTime(i) - e.getDownTime()});
            moves.add(new float[] {e.getY(), e.getEventTime() - e.getDownTime()});
            moveEvents++;
            android.os.SystemClock.sleep(100);
        } else if (!moves.isEmpty()) {
            boolean ordered = true;
            for (int i = 1; i < moves.size(); i++) ordered &= moves.get(i)[0] < moves.get(i - 1)[0] && moves.get(i)[1] >= moves.get(i - 1)[1];
            Report.result("moves", moves.size() + " " + (moveEvents < moves.size()) + " " + ordered);
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        Report.result("activity_result", request + "/" + result);
    }

    @Override
    protected void onPause() {
        super.onPause();
        Report.result("paused", isFinishing());
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        // For the next run. RedrawActivity is there already, and would be made anew.
        if (System.getenv("AXRB_TEST_REDRAW") == null) getSystemService(LocaleManager.class).setApplicationLocales(LocaleList.forLanguageTags("fr"));
        Report.result("destroyed", true);
    }
}
