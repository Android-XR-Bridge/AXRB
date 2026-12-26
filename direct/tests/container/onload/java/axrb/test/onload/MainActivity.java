package axrb.test.onload;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** What System.load says after each way a JNI_OnLoad can end (native.cpp). */
public class MainActivity extends Activity {
    private static final int[] sCalls = new int[10];
    private static final boolean[] sEnded = new boolean[10];
    private static final String[] sPaths = new String[10];

    /** From each JNI_OnLoad. */
    static synchronized void called(int library) {
        ++sCalls[library];
    }

    /** From libraries 8 and 9, half a second later. */
    static synchronized void ended(int library) {
        sEnded[library] = true;
    }

    private static synchronized boolean hasEnded(int library) {
        return sEnded[library];
    }

    /** From library 6: loads itself and one that waits for a thread. */
    static void loadInside(int library) {
        report("inside", load(library) + " | " + load(7));
    }

    private static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    private static String load(int library) {
        try {
            System.load(sPaths[library]);
            return "loaded";
        } catch (Throwable e) {
            return e.getClass().getSimpleName() + ": " + String.valueOf(e.getMessage()).replace(sPaths[library], "PATH");
        }
    }

    /** From two threads; both must wait for the one JNI_OnLoad. */
    private static String atOnce(int library) throws InterruptedException {
        final String[] results = new String[2];
        final Thread[] threads = new Thread[2];
        for (int i = 0; i < 2; ++i) {
            final int index = i;
            threads[i] = new Thread(() -> results[index] = load(library) + (hasEnded(library) ? "" : ", too early"));
            threads[i].start();
        }
        for (Thread thread : threads) thread.join();
        java.util.Arrays.sort(results);
        return results[0] + " | " + results[1];
    }

    private void writeCopies() throws IOException {
        final ByteArrayOutputStream read = new ByteArrayOutputStream();
        try (FileInputStream in = new FileInputStream(getApplicationInfo().nativeLibraryDir + "/libonloadtest0.so")) {
            final byte[] piece = new byte[65536];
            for (int n; (n = in.read(piece)) > 0; ) read.write(piece, 0, n);
        }
        final String good = new String(read.toByteArray(), StandardCharsets.ISO_8859_1);
        for (int i = 1; i < sPaths.length; ++i) {
            final String name = "libonloadtest" + i + ".so";
            final File file = new File(getFilesDir(), name);
            try (FileOutputStream out = new FileOutputStream(file)) {
                out.write(good.replace("libonloadtest0.so", name).getBytes(StandardCharsets.ISO_8859_1));
            }
            sPaths[i] = file.getPath();
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            for (int i = 0; i < 2; ++i) System.loadLibrary("log");  // the system's
            System.loadLibrary("onloadtest0");
            writeCopies();
            for (int i = 1; i <= 5; ++i) report("library" + i, load(i) + " | " + load(i));
            report("failing", atOnce(8));
            report("working", atOnce(9));
            for (int i = 6; i <= 7; ++i) report("library" + i, load(i) + " | " + load(i));
            report("calls", java.util.Arrays.toString(sCalls));
        } catch (Throwable e) {
            report("failed", e);
            Log.e("Test", "failed", e);
        }
        finish();
    }
}
