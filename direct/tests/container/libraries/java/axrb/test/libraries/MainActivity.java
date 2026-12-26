package axrb.test.libraries;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** Native libraries that cannot be loaded: each attempt throws, and the good library of the same name still loads. */
public class MainActivity extends Activity {
    private static native int number();

    private static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    /** Two attempts, as "message | message". */
    private static String twice(Runnable load) {
        final StringBuilder text = new StringBuilder();
        for (int i = 0; i < 2; ++i) {
            try {
                load.run();
                text.append("loaded");
            } catch (UnsatisfiedLinkError e) {
                text.append(e.getMessage());
            }
            if (i == 0) text.append(" | ");
        }
        return text.toString();
    }

    private String write(File file, byte[] bytes, int length) throws IOException {
        file.getParentFile().mkdirs();
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(bytes, 0, length);
        }
        return file.getPath();
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            final ByteArrayOutputStream read = new ByteArrayOutputStream();
            try (FileInputStream in = new FileInputStream(getApplicationInfo().nativeLibraryDir + "/liblibrariestest.so")) {
                final byte[] piece = new byte[65536];
                for (int n; (n = in.read(piece)) > 0; ) read.write(piece, 0, n);
            }
            final byte[] good = read.toByteArray();
            // A copy that needs a library nobody has instead of libandroid.so, under the good one's name.
            final byte[] needy = new String(good, StandardCharsets.ISO_8859_1).replace("libandroid.so", "libmissing.so")
                    .getBytes(StandardCharsets.ISO_8859_1);
            final String missing = write(new File(getFilesDir(), "needy/liblibrariestest.so"), needy, needy.length);
            final String part = write(new File(getFilesDir(), "part/libpart.so"), good, 1000);  // little more than the headers

            report("nowhere", twice(() -> System.loadLibrary("nowhere")));
            report("needy", twice(() -> System.load(missing)));
            report("part", twice(() -> System.load(part)));
            System.loadLibrary("librariestest");  // what apps do then: another name or place
            report("number", number());
        } catch (Throwable e) {
            report("failed", e);
            Log.e("Test", "failed", e);
        }
        finish();
    }
}
