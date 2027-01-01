package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.PrintWriter;
import java.io.RandomAccessFile;
import java.net.JarURLConnection;
import java.net.URL;
import java.net.URLClassLoader;
import java.net.URLConnection;
import java.nio.ByteBuffer;
import java.nio.channels.AsynchronousFileChannel;
import java.nio.channels.FileChannel;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Scanner;
import java.util.jar.JarFile;
import java.util.jar.JarOutputStream;
import java.util.logging.FileHandler;
import java.util.logging.LogRecord;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;

/** Each of Java's ways to a file by its path must lead to the app's files. All that do not are named together. */
final class FileWays {
    private static final List<String> wrong = new ArrayList<>();

    private FileWays() {}

    private static void way(String name, MainActivity.Test test) {
        try {
            test.run();
        } catch (Throwable e) {
            Log.e("Test", name, e);
            wrong.add(name + " (" + e + ")");
        }
    }

    private static String read(InputStream in) throws IOException {
        try (InputStream i = in) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] block = new byte[1000];
            for (int n; (n = i.read(block)) > 0;) out.write(block, 0, n);
            return out.toString("UTF-8");
        }
    }

    static void run(Context context) throws Exception {
        final File dir = new File(context.getFilesDir(), "ways + \u00fc");  // a name that URLs escape
        same(dir.isDirectory() || dir.mkdirs(), true);
        final File file = new File(dir, "text.txt"), zip = new File(dir, "a.zip"), jar = new File(dir, "b.jar");
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write("text".getBytes());
        }
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(zip))) {
            out.putNextEntry(new ZipEntry("dir/one.txt"));
            out.write("one".getBytes());
            out.putNextEntry(new ZipEntry("two.txt"));
            out.write("two".getBytes());
        }
        try (JarOutputStream out = new JarOutputStream(new FileOutputStream(jar))) {
            out.putNextEntry(new ZipEntry("three.txt"));
            out.write("three".getBytes());
        }
        final String path = file.getPath();
        way("FileInputStream", () -> same(read(new FileInputStream(path)), "text"));
        way("FileReader and Scanner", () -> {
            try (FileReader r = new FileReader(file); Scanner s = new Scanner(file)) {
                same((char) r.read() + s.next(), "ttext");
            }
        });
        way("RandomAccessFile", () -> {
            try (RandomAccessFile f = new RandomAccessFile(path, "rw")) {
                same(f.length() + f.readLine(), "4text");
            }
        });
        way("PrintWriter", () -> {
            final File other = new File(dir, "printed");
            new PrintWriter(other).append("x").close();
            same(other.length() + "" + other.delete(), "1true");
        });
        way("File.createTempFile", () -> {
            final File temp = File.createTempFile("abc", null, dir), cached = File.createTempFile("abc", null);
            same(temp.isFile() && temp.getParentFile().equals(dir) && temp.delete() && cached.isFile() && cached.delete(), true);
        });
        // java.nio.
        way("Files", () -> {
            same(new String(Files.readAllBytes(Paths.get(path))) + Files.exists(file.toPath()) + Files.size(FileSystems.getDefault().getPath(path)), "texttrue4");
            same(read(Files.newInputStream(file.toPath())), "text");
            Files.copy(file.toPath(), dir.toPath().resolve("copy"), StandardCopyOption.REPLACE_EXISTING);
            Files.move(Paths.get(dir.getPath(), "copy"), Paths.get(dir.getPath() + "/moved"), StandardCopyOption.ATOMIC_MOVE);
            Files.write(new File(dir, "moved").toPath(), "!".getBytes(), StandardOpenOption.APPEND);
            same(read(new FileInputStream(new File(dir, "moved"))), "text!");
            Files.delete(Paths.get(dir.getPath(), "moved"));
            Files.createDirectories(Paths.get(dir.getPath(), "x", "y"));
            same(new File(dir, "x/y").isDirectory() && new File(dir, "x/y").delete() && new File(dir, "x").delete(), true);
            same(Files.walk(dir.toPath()).count(), 4L);
        });
        way("Path.toFile", () -> {
            same(Paths.get(path).toFile().length(), 4L);
            same(Files.list(dir.toPath()).map(p -> p.toFile().getName()).sorted().collect(java.util.stream.Collectors.toList()).toString(), "[a.zip, b.jar, text.txt]");
        });
        way("FileChannel.open", () -> {
            try (FileChannel c = FileChannel.open(Paths.get(path), StandardOpenOption.READ)) {
                same(c.size(), 4L);
            }
        });
        way("AsynchronousFileChannel.open", () -> {
            try (AsynchronousFileChannel c = AsynchronousFileChannel.open(Paths.get(path), StandardOpenOption.READ)) {
                same(c.read(ByteBuffer.allocate(9), 1).get(), 3);
            }
        });
        // Archives.
        way("ZipFile", () -> {
            try (ZipFile z = new ZipFile(zip); ZipFile again = new ZipFile(zip.getPath())) {
                same(z.size() + z.getName(), "2" + zip.getPath());
                same(read(z.getInputStream(z.getEntry("two.txt"))) + read(again.getInputStream(again.getEntry("dir/one.txt"))), "twoone");
                same(z.getEntry("three.txt"), null);
            }
            // Written anew: not the old one's directory.
            final File changing = new File(dir, "changing.zip");
            for (int i = 1; i <= 3; i++) {
                try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(changing))) {
                    for (int k = 0; k < i; k++) out.putNextEntry(new ZipEntry("entry" + k));
                }
                try (ZipFile z = new ZipFile(changing, i == 3 ? ZipFile.OPEN_READ | ZipFile.OPEN_DELETE : ZipFile.OPEN_READ)) {
                    same(z.size(), i);
                }
            }
            same(changing.exists(), false);
        });
        way("ZipFile's errors", () -> {
            MainActivity.fails(IOException.class, () -> new ZipFile(new File(dir, "none.zip")));
            MainActivity.fails(ZipException.class, () -> new ZipFile(file));
            MainActivity.fails(IOException.class, () -> new ZipFile(dir));
        });
        way("ZipFile of the APK", () -> {
            try (ZipFile z = new ZipFile(context.getPackageCodePath())) {
                same(z.getEntry("AndroidManifest.xml") != null, true);
            }
        });
        way("JarFile", () -> {
            try (JarFile j = new JarFile(jar)) {
                same(read(j.getInputStream(j.getEntry("three.txt"))), "three");
            }
        });
        // Addresses.
        way("file: URL", () -> {
            same(read(file.toURI().toURL().openStream()), "text");
            same(new URL("file://" + dir.getParent()).openConnection().getURL().getPath(), dir.getParent());
            final URLConnection c = file.toURI().toURL().openConnection();
            same(c.getContentLength() + read(c.getInputStream()), "4text");
            MainActivity.fails(IOException.class, () -> new URL(file.toURI() + "2").openStream());
        });
        way("jar: URL", () -> {
            final JarURLConnection c = (JarURLConnection) new URL("jar:" + jar.toURI() + "!/three.txt").openConnection();
            c.setUseCaches(false);
            same(read(c.getInputStream()), "three");
        });
        way("URLClassLoader", () -> {
            try (URLClassLoader l = new URLClassLoader(new URL[] {jar.toURI().toURL(), dir.toURI().toURL()}, null)) {
                same(read(l.getResourceAsStream("three.txt")) + read(l.getResourceAsStream("text.txt")), "threetext");
            }
        });
        way("logging's FileHandler", () -> {
            final File log = new File(dir, "log");
            final FileHandler h = new FileHandler(log.getPath());
            h.publish(new LogRecord(java.util.logging.Level.SEVERE, "message"));
            h.close();
            same(read(new FileInputStream(log)).contains("message") && log.delete(), true);
        });
        // Devices.
        way("/dev/urandom", () -> {
            for (String name : new String[] {"/dev/urandom", "/dev/random"}) {
                final byte[] a = new byte[40], b = new byte[40], c = new byte[100000];
                try (FileInputStream in = new FileInputStream(name); DataInputStream d = new DataInputStream(new java.io.BufferedInputStream(new FileInputStream(new File(name))))) {
                    same(in.read(a), 40);
                    same(in.read(b, 8, 32), 32);
                    d.readFully(c);
                    same(in.skip(5) >= 0 && in.available() >= 0, true);
                    final int one = in.read();
                    same(one >= 0 && one < 256, true);
                }
                same(Arrays.equals(a, b) || Arrays.equals(a, new byte[40]), false);
                same(Arrays.toString(Arrays.copyOf(b, 8)), "[0, 0, 0, 0, 0, 0, 0, 0]");
                final int[] seen = new int[256];
                for (byte v : c) seen[v & 255]++;
                Arrays.sort(seen);
                same(seen[0] > 250 && seen[255] < 550, true);  // 391 on average
            }
        });
        way("/dev/zero and /dev/null", () -> {
            final byte[] a = {1, 2, 3};
            try (FileInputStream in = new FileInputStream("/dev/zero"); FileInputStream nothing = new FileInputStream("/dev/null")) {
                same(in.read(a, 0, 2) + Arrays.toString(a), "2[0, 0, 3]");
                same(nothing.read(a), -1);
            }
            try (FileOutputStream out = new FileOutputStream("/dev/null")) {
                out.write(new byte[10000]);
            }
        });
        way("/proc", () -> same(read(new FileInputStream("/proc/self/status")).contains("Pid:"), true));
        for (File f : dir.listFiles()) same(f.delete(), true);
        same(dir.delete(), true);
        // The runtime's own files are still found: the app's code and libraries, the JDK's.
        same(context.getClassLoader().getResource("java/lang/String.class") != null, true);
        same(new PathClassLoader("", context.getClassLoader()).loadClass("axrb.test.platform.FileWays"), FileWays.class);
        if (!wrong.isEmpty()) throw new AssertionError(String.join(", ", wrong));
    }
}
