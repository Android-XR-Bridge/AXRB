package axrb.test.prefs;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.system.Os;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * SharedPreferences.apply(), which writes the file later. PREFS_TEST names what
 * to do: "rules" (each area reports "ok" or what went wrong), "random" (edits
 * from the seed PREFS_SEED), "off" (AXRB_DIRECT_ASYNC_PREFERENCES=0), "torn"
 * (dies while a file is written) or a way to end right after 300 calls.
 * test_container.py then looks for the last value in the file.
 */
public class MainActivity extends Activity {
    private interface Test {
        void run() throws Exception;
    }

    private static final int KEYS = 20000;  // so that a write takes some milliseconds

    private String mode;

    private static native void nativeEnd(String how);

    static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    private static void same(Object got, Object want) {
        if (got == null ? want != null : !got.equals(want)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    private static void test(String name, Test test) {
        try {
            test.run();
            report(name, "ok");
        } catch (Throwable e) {
            report(name, e);
            Log.e("Test", name, e);
        }
    }

    static SharedPreferences filled(SharedPreferences p) {
        final SharedPreferences.Editor e = p.edit();
        for (int i = 0; i < KEYS; i++) e.putString("key" + i, "value " + i);
        same(e.commit(), true);
        return p;
    }

    static void applyMany(SharedPreferences p) {
        filled(p);
        for (int i = 0; i < 300; i++) p.edit().putInt("counter", i).apply();
    }

    /** The same behind other files' writes, so that no end is slow enough by itself. */
    private void applyLast() {
        final List<SharedPreferences> others = new ArrayList<>();
        for (int i = 0; i < 10; i++) others.add(filled(getSharedPreferences("other" + i, MODE_PRIVATE)));
        final SharedPreferences last = filled(getSharedPreferences("end", MODE_PRIVATE));
        for (SharedPreferences p : others) p.edit().putInt("counter", 1).apply();
        for (int i = 0; i < 300; i++) last.edit().putInt("counter", i).apply();
    }

    private File file(String name) {
        return new File(getDataDir(), "shared_prefs/" + name + ".xml");
    }

    private String text(String name) throws Exception {
        same(new File(file(name).getPath() + ".bak").exists(), false);
        try (FileInputStream in = new FileInputStream(file(name))) {
            final String text = new String(in.readAllBytes(), "UTF-8");
            same(text.endsWith("</map>\n"), true);
            return text;
        }
    }

    private void saved(String name, String key, int value) throws Exception {
        same(text(name).contains("<int name=\"" + key + "\" value=\"" + value + "\" />"), true);
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        mode = Os.getenv("PREFS_TEST");
        // Once the activity is there and the looper runs.
        new Handler(Looper.getMainLooper()).post(this::begin);
    }

    private void begin() {
        switch (mode) {
            case "rules":
                new Thread(this::rules).start();
                break;
            case "random":
                new Thread(this::random).start();
                break;
            case "off":
                test("off", this::off);
                finish();
                break;
            case "torn":
                torn();
                break;
            case "service":
                service();
                break;
            case "finish":
                applyLast();
                finish();
                break;
            case "exit":
                applyLast();
                System.exit(3);
                break;
            case "exit_hook":  // an app's own hook, beside the one that waits
                getSharedPreferences("early", MODE_PRIVATE).edit().putInt("a", 1).apply();
                // fall through
            case "exit_first":  // the first call of all comes from a hook
                Runtime.getRuntime().addShutdownHook(new Thread(this::applyLast));
                System.exit(3);
                break;
            case "kill":
                applyLast();
                Thread.currentThread().interrupt();  // The wait for the write goes on.
                Process.killProcess(Process.myPid());
                break;
            case "crash":
                applyLast();
                throw new IllegalStateException("on purpose");
            case "crash_thread":
                new Thread(() -> {
                    applyLast();
                    throw new IllegalStateException("on purpose");
                }).start();
                break;
            default:
                if (mode.startsWith("native_")) {
                    System.loadLibrary("prefstest");
                    applyLast();
                    nativeEnd(mode.substring(7));
                }
                report("ready", "yes");  // "end": from outside, see onDestroy()
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (mode.equals("steps")) applyMany(getSharedPreferences("paused", MODE_PRIVATE));
    }

    @Override
    protected void onStop() {
        super.onStop();
        if (!mode.equals("steps")) return;
        test("pause", () -> saved("paused", "counter", 299));
        applyMany(getSharedPreferences("stopped", MODE_PRIVATE));
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (mode.equals("steps")) test("stop", () -> saved("stopped", "counter", 299));
        if (mode.equals("end")) applyLast();  // Nothing of the app runs after this.
    }

    private void service() {
        final Handler handler = new Handler(Looper.getMainLooper());
        final Intent intent = new Intent(this, Keeper.class);
        startService(intent);
        handler.post(() -> {
            test("service_start", () -> saved("started", "counter", 299));
            stopService(intent);
            handler.post(() -> {
                test("service_stop", () -> saved("stopped", "counter", 299));
                finish();
            });
        });
    }

    /** Checks what the last run left, then ends in the middle of the writes. */
    private void torn() {
        final SharedPreferences p = getSharedPreferences("torn", MODE_PRIVATE);
        if (p.contains("one")) {
            test("loaded", () -> {
                same(p.getAll().size(), KEYS + 2);
                same(p.getInt("one", -1), p.getInt("two", -2));
            });
        }
        filled(p);
        p.edit().putInt("one", 0).putInt("two", 0).commit();
        final long end = System.nanoTime() + 20000000 + System.nanoTime() % 20000000;
        for (int i = 1; System.nanoTime() < end; i++) p.edit().putInt("one", i).putInt("two", i).apply();
        Runtime.getRuntime().halt(4);
    }

    // --- the rules ------------------------------------------------------------------

    private static Thread writer() {
        for (Thread t : Thread.getAllStackTraces().keySet()) if (t.getName().equals("queued-work")) return t;
        return null;
    }

    private void rules() {
        test("thread", () -> {
            final SharedPreferences p = getSharedPreferences("thread", MODE_PRIVATE);
            same(p.edit().putInt("a", 1).commit(), true);
            same(writer(), null);  // commit() needs none
            p.edit().putInt("a", 2).apply();
            same(p.getInt("a", 0), 2);
            Thread.sleep(500);
            saved("thread", "a", 2);  // without anybody waiting for it
            same(writer() == null || writer().isDaemon(), true);
        });
        test("commit", () -> {
            final SharedPreferences p = getSharedPreferences("commit", MODE_PRIVATE);
            applyMany(p);
            same(p.edit().putInt("last", 7).commit(), true);
            saved("commit", "counter", 299);
            saved("commit", "last", 7);
            for (int i = 0; i < 20; i++) {
                p.edit().putInt("counter", i).apply();
                same(p.edit().commit(), true);  // changes nothing itself, but what is applied must be written
                saved("commit", "counter", i);
            }
            p.edit().putInt("counter", 300).remove("last").apply();
            p.edit().clear().putInt("only", 1).apply();
            same(p.edit().commit(), true);
            same(text("commit").contains("counter"), false);
            saved("commit", "only", 1);
        });
        test("threads", this::threads);
        test("listeners", this::listeners);
        test("deleted", this::deleted);
        test("sets", this::sets);
        test("errors", this::errors);
        runOnUiThread(this::finish);
    }

    /** The file is there when apply() returns, and no thread is. */
    private void off() throws Exception {
        final SharedPreferences p = filled(getSharedPreferences("off", MODE_PRIVATE));
        for (int i = 0; i < 20; i++) {
            p.edit().putInt("counter", i).apply();
            saved("off", "counter", i);
        }
        same(writer(), null);
    }

    private void random() {
        final RandomEdits edits = new RandomEdits(this);
        final long seed = Long.parseLong(Os.getenv("PREFS_SEED"));
        test("random", () -> edits.run(seed));
        new Handler(Looper.getMainLooper()).post(() -> {  // after the last listener was called
            report("heard", edits.heard.length() + " " + edits.heard.toString().hashCode());
            if (seed % 3 == 0) {
                finish();
            } else if (seed % 3 == 1) {
                System.exit(0);
            } else {
                System.loadLibrary("prefstest");
                nativeEnd("exit");
            }
        });
    }

    private void threads() throws Exception {
        final SharedPreferences p = getSharedPreferences("threads", MODE_PRIVATE);
        final SharedPreferences.Editor shared = p.edit();
        final List<Throwable> failed = new ArrayList<>();
        final Thread[] threads = new Thread[8];
        for (int t = 0; t < threads.length; t++) {
            final String own = "own" + t, together = "together" + t;
            threads[t] = new Thread(() -> {
                try {
                    for (int i = 0; i <= 500; i++) {
                        final SharedPreferences.Editor e = p.edit().putInt(own, i);
                        if (i % 50 == 0) same(e.commit(), true);
                        else e.apply();
                        same(p.getInt(own, -1), i);
                        shared.putInt(together, i).apply();
                    }
                } catch (Throwable e) {
                    synchronized (failed) {
                        failed.add(e);
                    }
                }
            });
            threads[t].start();
        }
        for (Thread t : threads) t.join();
        same(failed.toString(), "[]");
        same(p.edit().commit(), true);
        for (int t = 0; t < threads.length; t++) {
            saved("threads", "own" + t, 500);
            saved("threads", "together" + t, 500);
        }
    }

    private void listeners() throws Exception {
        final SharedPreferences p = getSharedPreferences("listeners", MODE_PRIVATE);
        final List<String> heard = new ArrayList<>();
        final CountDownLatch all = new CountDownLatch(100);
        final SharedPreferences.OnSharedPreferenceChangeListener listener = (from, key) -> {
            same(Looper.myLooper(), Looper.getMainLooper());
            heard.add(key);
            all.countDown();
        };
        p.registerOnSharedPreferenceChangeListener(listener);
        final List<String> want = new ArrayList<>();
        for (int i = 0; i < 99; i++) {
            want.add("k" + i);
            p.edit().putInt("k" + i, 1).apply();
            p.edit().putInt("k" + i, 1).apply();  // no change, nothing to hear
        }
        want.add("ui");
        runOnUiThread(() -> {
            p.edit().putInt("ui", 1).apply();
            same(heard.get(heard.size() - 1), "ui");  // on the main thread, before apply() returns
        });
        same(all.await(5, TimeUnit.SECONDS), true);
        same(heard, want);
        p.unregisterOnSharedPreferenceChangeListener(listener);
    }

    /** A deleted file stays away, and the object it leaves behind does not get in the way of the new one. */
    private void deleted() throws Exception {
        final SharedPreferences old = filled(getSharedPreferences("deleted", MODE_PRIVATE));
        for (int i = 0; i < 20; i++) {
            old.edit().putInt("v", i).apply();
            old.edit().putInt("v", -i).apply();
            same(deleteSharedPreferences("deleted"), true);
        }
        Thread.sleep(100);
        same(file("deleted").exists(), false);

        filled(getSharedPreferences("before", MODE_PRIVATE)).edit().putInt("v", 1).apply();  // so that the next one waits
        old.edit().putInt("v", 100).apply();
        final SharedPreferences fresh = getSharedPreferences("deleted", MODE_PRIVATE);
        same(fresh == old, false);
        same(fresh.getInt("v", 0), 100);
        for (int i = 0; i < 20; i++) {
            old.edit().putInt("v", i).apply();
            fresh.edit().putInt("v", 1000 + i).apply();
            same(fresh.edit().commit(), true);
            saved("deleted", "v", 1000 + i);
            fresh.edit().putInt("v", i).apply();
            same(old.edit().putInt("v", 2000 + i).commit(), true);
            Thread.sleep(20);
            saved("deleted", "v", 2000 + i);
        }
    }

    /** Apps change the set they got, although they must not. */
    private void sets() throws Exception {
        final SharedPreferences p = getSharedPreferences("sets", MODE_PRIVATE);
        final Set<String> words = new HashSet<>();
        for (int i = 0; i < KEYS; i++) words.add("word " + i);
        same(p.edit().putStringSet("words", words).commit(), true);
        final Set<String> live = p.getStringSet("words", null);
        for (int i = 0; i < 300; i++) {
            p.edit().putInt("counter", i).apply();
            for (int k = 0; k < 200; k++) live.add("more " + k);
            for (int k = 0; k < 200; k++) live.remove("more " + k);
        }
        same(p.edit().commit(), true);
        saved("sets", "counter", 299);
    }

    /** No file can be written: commit() tells, apply() does not, and nothing is lost once it is possible again. */
    private void errors() throws Exception {
        final File folder = file("x").getParentFile(), aside = new File(getDataDir(), "aside");
        same(folder.renameTo(aside), true);
        same(folder.createNewFile(), true);
        final SharedPreferences p = getSharedPreferences("errors", MODE_PRIVATE);
        same(p.edit().putInt("a", 1).commit(), false);
        p.edit().putInt("a", 2).apply();
        same(p.edit().commit(), false);
        same(p.edit().putInt("b", 3).commit(), false);
        same(Arrays.asList(p.getInt("a", 0), p.getInt("b", 0)), Arrays.asList(2, 3));
        same(folder.delete(), true);
        same(p.edit().commit(), true);
        saved("errors", "a", 2);
        saved("errors", "b", 3);

        // The same with the old file still there.
        final File file = file("errors"), backup = new File(file.getPath() + ".bak"), inside = new File(file, "x");
        same(file.renameTo(backup), true);
        same(inside.mkdirs(), true);
        p.edit().putInt("a", 4).apply();
        Thread.sleep(300);  // The write fails before it is possible again.
        same(p.edit().commit(), false);
        same(inside.delete() && file.delete() && backup.renameTo(file), true);
        saved("errors", "a", 2);
        same(p.edit().commit(), true);
        saved("errors", "a", 4);
    }
}
