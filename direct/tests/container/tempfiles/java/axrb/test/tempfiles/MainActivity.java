package axrb.test.tempfiles;

import android.app.Activity;
import android.os.Bundle;
import android.os.Process;
import android.system.Os;
import android.util.Log;
import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;
import java.util.Scanner;

/**
 * Reads the files that the runtime makes up (/proc, /sys) in each of Java's ways, makes temporary files, and
 * ends as the variable END says. The test looks at what is left in the host's temporary directory.
 */
public class MainActivity extends Activity {
    private interface Test {
        void run() throws Exception;
    }

    private static final List<String> wrong = new ArrayList<>();

    private static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    private static void way(String name, Test test) {
        try {
            test.run();
        } catch (Throwable e) {
            Log.e("Test", name, e);
            wrong.add(name + " (" + e + ")");
        }
    }

    private static void same(Object got, Object want) {
        if (!want.equals(got)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    private static String text(InputStream in) throws IOException {
        try (InputStream i = in) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] block = new byte[100];
            for (int n; (n = i.read(block)) > 0;) out.write(block, 0, n);
            return out.toString("UTF-8");
        }
    }

    private static void is(String what, String text, String begin, String has) {
        if (!text.startsWith(begin) || !text.contains(has) || !text.endsWith("\n")) throw new AssertionError(what + ": <" + text + ">");
    }

    private static void ways() {
        final String status = "/proc/" + Process.myPid() + "/status", pid = "Pid:\t" + Process.myPid() + "\n";
        way("FileInputStream", () -> {
            is("self", text(new FileInputStream("/proc/self/status")), "Name:", pid);
            is("by number", text(new FileInputStream(new File(status))), "Name:", pid);
            is("cpuinfo", text(new FileInputStream("/proc/cpuinfo")), "processor", "CPU architecture");
            is("cpus", text(new FileInputStream("/sys/devices/system/cpu/possible")), "0", "\n");
            try (FileInputStream in = new FileInputStream("/proc/meminfo")) {
                same(in.available() > 100, true);
                same(in.skip(3), 3L);
                same((char) in.read(), 'T');  // MemTotal
                same(in.getFD().valid(), true);
            }
        });
        way("FileReader and Scanner", () -> {
            try (BufferedReader r = new BufferedReader(new FileReader("/proc/meminfo")); Scanner s = new Scanner(new File("/proc/stat"))) {
                same(r.readLine().startsWith("MemTotal:"), true);
                same(s.next(), "cpu");
            }
        });
        // What programs that show the processor's load do: one file, read again and again.
        way("RandomAccessFile", () -> {
            try (RandomAccessFile f = new RandomAccessFile("/proc/stat", "r")) {
                for (int i = 0; i < 3; i++) {
                    f.seek(0);
                    same(f.readLine().startsWith("cpu "), true);
                }
            }
        });
        way("FileChannel", () -> {
            final ByteBuffer b = ByteBuffer.allocate(9);
            try (FileInputStream in = new FileInputStream("/proc/cpuinfo"); FileChannel c = in.getChannel()) {
                same(c.size() > 100 && c.position() == 0 && c.read(b, 0) == 9, true);
                same(new String(b.array()), "processor");
            }
            try (FileChannel c = FileChannel.open(Paths.get("/proc/cpuinfo"), StandardOpenOption.READ)) {
                same(c.size() > 100, true);
            }
        });
        way("Files", () -> {
            is("all bytes", new String(Files.readAllBytes(Paths.get("/proc/self/status"))), "Name:", pid);
            same(Files.readAllLines(new File("/proc/cpuinfo").toPath()).get(0).startsWith("processor"), true);
            same(Files.exists(Paths.get("/proc/version")) && Files.isRegularFile(Paths.get("/proc/version")), true);
        });
        way("File", () -> {
            final File f = new File("/proc/self/stat"), none = new File("/proc/self/nothing"), sys = new File("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq");
            same(f.exists() && f.isFile() && f.canRead() && !f.isDirectory() && sys.exists() && sys.length() > 1, true);
            same(none.exists() || none.length() != 0, false);
            same(text(new FileInputStream(sys)).trim().matches("\\d+"), true);
        });
        way("a file that is not there", () -> {
            try {
                new FileInputStream("/proc/self/nothing").close();
                throw new AssertionError("opened");
            } catch (FileNotFoundException expected) {
            }
        });
        way("FileOutputStream", () -> {
            try (FileOutputStream out = new FileOutputStream("/proc/self/oom_score_adj")) {
                out.write("5\n".getBytes());
            }
            same(text(new FileInputStream("/proc/self/oom_score_adj")).isEmpty(), false);
        });
        way("many at once", () -> {
            final Thread[] threads = new Thread[8];
            for (int t = 0; t < threads.length; t++) {
                threads[t] = new Thread(() -> way("one of many", () -> {
                    final byte[] whole = new byte[100000];
                    for (int i = 0; i < 100; i++) {
                        try (FileInputStream in = new FileInputStream("/proc/self/status")) {
                            final int n = in.read(whole);
                            is("one of many", n > 0 ? new String(whole, 0, n) : "", "Name:", pid);
                        }
                    }
                }));
                threads[t].start();
            }
            for (Thread t : threads) t.join();
        });
    }

    /** File.createTempFile without a directory: in the app's cache on Android. */
    private void temporary() {
        way("createTempFile", () -> {
            final File a = File.createTempFile("kept", null), b = new File(getCacheDir(), Files.createTempFile("kept", ".txt").getFileName().toString());
            try (FileOutputStream out = new FileOutputStream(a)) {
                out.write(1);
            }
            same(a.length() + b.length(), 1L);
            same(a.getParent(), getCacheDir().getPath());
            same(System.getProperty("java.io.tmpdir"), getCacheDir().getPath());
            same(b.isFile(), true);
        });
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            ways();
            temporary();
            final String end = Os.getenv("END");
            if ("loop".equals(end)) {
                report("reading", true);
                for (int i = 0; i < 20; i++) {
                    ways();
                    try {
                        Thread.sleep(100);
                    } catch (InterruptedException e) {
                        break;
                    }
                }
            }
            report("files", wrong.isEmpty() ? "ok" : String.join(", ", wrong));
            switch (String.valueOf(end)) {
                case "exit":
                    System.exit(3);
                    break;
                case "crash":
                    throw new IllegalStateException("on purpose");
                case "kill":
                    Process.killProcess(Process.myPid());
                    break;
                case "wait":  // for the test, which ends the process
                    report("waiting", true);
                    break;
                default:
                    runOnUiThread(this::finish);
            }
        }).start();
    }
}
