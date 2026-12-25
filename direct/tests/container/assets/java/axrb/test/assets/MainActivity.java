package axrb.test.assets;

import android.app.Activity;
import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.os.Bundle;
import android.util.Log;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.util.Arrays;
import java.util.Random;
import java.util.concurrent.atomic.AtomicLong;

/**
 * AssetManager.open on the assets build_apps.py makes: byte p of every one is
 * byte p of the numbers 0, 1, 2... as 32-bit integers. Each area reports "ok"
 * or what went wrong.
 */
public class MainActivity extends Activity {
    static {
        System.loadLibrary("assetstest");
    }

    private static final int LARGE = 1200002;
    private static final int SMALL = 5001;

    static native String nativeTest(AssetManager assets);

    private interface Test {
        void run() throws Exception;
    }

    private static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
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

    private static void same(Object got, Object want) {
        if (!got.equals(want)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    private static void fails(Class<? extends Throwable> how, Test test) {
        try {
            test.run();
        } catch (Throwable e) {
            if (!how.isInstance(e)) throw new AssertionError("threw " + e, e);
            return;
        }
        throw new AssertionError("did not throw " + how);
    }

    private static byte number(long p) {
        return (byte) (p >> 2 >> 8 * (p & 3));
    }

    private static void numbers(byte[] b, int off, long at, int count) {
        for (int i = 0; i < count; i++) {
            if (b[off + i] != number(at + i)) throw new AssertionError("wrong byte at " + (at + i));
        }
    }

    private AssetManager assets;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        assets = getAssets();
        new Thread(() -> {
            test("content", this::content);
            test("positions", this::positions);
            test("closed", this::closed);
            test("missing", this::missing);
            test("damaged", this::damaged);
            test("descriptors", this::descriptors);
            test("threads", this::threads);
            test("abandoned", this::abandoned);
            report("native", nativeTest(assets));
            runOnUiThread(this::finish);
        }).start();
    }

    private void content() throws Exception {
        for (String name : new String[] {"stored.bin", "packed.bin", "small_stored.bin", "small_packed.bin"}) {
            final int size = name.startsWith("small") ? SMALL : LARGE;
            for (int step : new int[] {1, 1000, 16384, 70000, size, size + 1}) {
                try (InputStream in = assets.open(name)) {
                    same(in.available(), size);
                    final byte[] b = new byte[step + 2];
                    int at = 0;
                    for (int n; (n = in.read(b, 1, step)) != -1; at += n) {
                        same(n, Math.min(step, size - at));  // never less, as on Android
                        numbers(b, 1, at, n);
                        same(b[0] == 0 && b[step + 1] == 0, true);
                    }
                    same(at, size);
                    same(in.available(), 0);
                    same(in.read(), -1);
                }
            }
            try (InputStream in = assets.open(name, AssetManager.ACCESS_BUFFER)) {
                for (int at = 0; at < size; at++) same((byte) in.read(), number(at));
                same(in.read(), -1);
            }
            try (InputStream in = assets.open(name)) {  // a byte, a few, many
                same(in.read(), 0);
                final byte[] all = new byte[size];
                same(in.read(all, 1, 20), 20);
                same(in.read(all, 21, size - 21), size - 21);
                numbers(all, 0, 0, size);
            }
        }
        try (InputStream in = assets.open("empty.bin")) {
            same(in.available() == 0 && in.read() == -1 && in.read(new byte[5]) == -1 && in.skip(1) == 0, true);
        }
    }

    private void positions() throws Exception {
        final Random random = new Random(1);
        for (String name : new String[] {"stored.bin", "packed.bin", "small_stored.bin", "small_packed.bin"}) {
            final int size = name.startsWith("small") ? SMALL : LARGE;
            try (InputStream in = assets.open(name)) {
                same(in.markSupported(), true);
                same(in.skip(size - 10), (long) size - 10);
                final byte[] b = new byte[40000];
                same(in.read(b), 10);
                numbers(b, 0, size - 10, 10);
                same(in.skip(5), 0L);
                in.reset();  // to the start, where nothing was marked
                same(in.available(), size);
                in.skip(100);
                in.mark(1);  // the limit does not matter
                same(in.skip(size), (long) size - 100);
                in.reset();
                same(in.available(), size - 100);
                in.read(b, 0, 50);
                numbers(b, 0, 100, 50);
                in.reset();
                same((byte) in.read(), number(100));
                same(in.read(b, 0, 0), 0);
                fails(IndexOutOfBoundsException.class, () -> in.read(b, 39999, 2));
                fails(IndexOutOfBoundsException.class, () -> in.read(b, -1, 2));
                fails(NullPointerException.class, () -> in.read(null, 0, 1));
                same(in.available(), size - 101);
            }
            try (InputStream in = assets.open(name)) {
                final byte[] b = new byte[40000];
                for (int i = 0; i < 500; i++) {
                    in.reset();
                    final int at = random.nextInt(size), want = random.nextInt(i % 5 == 0 ? b.length : 100) + 1;
                    same(in.skip(at), (long) at);
                    final int n = in.read(b, 0, want);
                    same(n, Math.min(want, size - at));
                    numbers(b, 0, at, n);
                }
            }
        }
    }

    private void closed() throws Exception {
        for (String name : new String[] {"stored.bin", "packed.bin", "small_packed.bin"}) {
            final InputStream in = assets.open(name);
            in.read(new byte[100]);
            in.close();
            in.close();
            fails(IllegalStateException.class, in::read);
            fails(IllegalStateException.class, () -> in.read(new byte[100000]));
            fails(IllegalStateException.class, in::available);
            fails(IllegalStateException.class, () -> in.skip(1));
            fails(IllegalStateException.class, () -> in.mark(1));
            fails(IllegalStateException.class, in::reset);
        }
    }

    private void missing() {
        for (String name : new String[] {"missing.bin", "folder", "", "../classes.dex"}) {
            fails(FileNotFoundException.class, () -> assets.open(name));
        }
        fails(NullPointerException.class, () -> assets.open(null));
    }

    /** What comes before the damage can be read. */
    private void damaged() throws Exception {
        final byte[] b = new byte[LARGE];
        for (String name : new String[] {"crc_stored.bin", "crc_packed.bin", "cut.bin"}) {
            final int readable = name.equals("cut.bin") ? 400000 : 1000000;
            try (InputStream in = assets.open(name)) {
                for (int i = 0; i < 2; i++) {
                    same(in.read(b, 0, readable), readable);
                    numbers(b, 0, 0, readable);
                    fails(IOException.class, () -> {
                        while (in.read(new byte[1000]) != -1) {}
                    });
                    fails(IOException.class, () -> in.read(b, 0, readable));
                    in.reset();
                }
            }
        }
        fails(IOException.class, () -> assets.open("small_crc.bin"));
    }

    private void descriptors() throws Exception {
        for (String name : new String[] {"stored.bin", "small_stored.bin"}) {
            final int size = name.startsWith("small") ? SMALL : LARGE;
            try (AssetFileDescriptor fd = assets.openFd(name); FileInputStream in = fd.createInputStream()) {
                same(fd.getLength(), (long) size);
                final byte[] b = new byte[size];
                for (int at = 0; at < size;) at += in.read(b, at, size - at);
                numbers(b, 0, 0, size);
            }
        }
        fails(FileNotFoundException.class, () -> assets.openFd("packed.bin"));
        fails(FileNotFoundException.class, () -> assets.openFd("missing.bin"));
    }

    private static void inThreads(int count, Test test) throws Exception {
        final Thread[] threads = new Thread[count];
        final Throwable[] failed = new Throwable[1];
        for (int i = 0; i < count; i++) {
            threads[i] = new Thread(() -> {
                try {
                    test.run();
                } catch (Throwable e) {
                    failed[0] = e;
                }
            });
            threads[i].start();
        }
        for (Thread t : threads) t.join();
        if (failed[0] != null) throw new AssertionError(failed[0]);
    }

    private void threads() throws Exception {
        long sum = 0;
        for (int at = 0; at < LARGE; at++) sum += number(at);
        for (String name : new String[] {"stored.bin", "packed.bin"}) {
            inThreads(8, () -> {  // a stream each
                try (InputStream in = assets.open(name)) {
                    final byte[] b = new byte[LARGE];
                    same(in.read(b), LARGE);
                    numbers(b, 0, 0, LARGE);
                }
            });
            final AtomicLong total = new AtomicLong();  // one for all: every byte goes to one of them
            try (InputStream in = assets.open(name)) {
                inThreads(4, () -> {
                    final byte[] b = new byte[5000];
                    for (int n; (n = in.read(b)) != -1;) {
                        long part = 0;
                        for (int i = 0; i < n; i++) part += b[i];
                        total.addAndGet(part);
                    }
                });
            }
            same(total.get(), sum);
            for (int i = 0; i < 20; i++) {  // closed while others read
                final InputStream in = assets.open(name);
                final Thread closer = new Thread(() -> {
                    try {
                        Thread.sleep(0, 500000);
                        in.close();
                    } catch (Exception e) {
                        Log.e("Test", "close", e);
                    }
                });
                closer.start();
                inThreads(3, () -> {
                    try {
                        final byte[] b = new byte[20000];
                        while (in.read(b) != -1) {}
                    } catch (IllegalStateException e) {
                        // as it should be
                    }
                });
                closer.join();
            }
        }
    }

    /** Streams nobody closes do not pile up. */
    private void abandoned() throws Exception {
        final byte[] b = new byte[16];
        for (int i = 0; i < 3000; i++) {
            same(assets.open("packed.bin").read(b), 16);
            numbers(b, 0, 0, 16);
        }
        same(Arrays.asList(assets.list("")).contains("packed.bin"), true);
    }
}
