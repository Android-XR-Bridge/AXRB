import android.os.ParcelFileDescriptor;
import com.axrb.runtime.FileDescriptors;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.net.URI;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.jar.JarFile;

/** What the framework and the patched java.io do on macOS and Linux. jvm_host.c runs it. */
public final class FrameworkUnixTest {
    private static int checks;

    private static native int mapped();

    /** GetIntField and SetIntField on the field that stands for Android's "descriptor". */
    private static native int getDescriptor(FileDescriptor fd);

    private static native void setDescriptor(FileDescriptor fd, int value);

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        checks++;
    }

    private static void same(Object got, Object expected, String what) {
        check(expected.equals(got), what + ": " + got + ", expected " + expected);
    }

    private static byte[] bytes(String text) {
        return text.getBytes(StandardCharsets.UTF_8);
    }

    private static void write(File file, String text) throws IOException {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(bytes(text));
        }
    }

    private static String read(File file) throws IOException {
        try (FileInputStream in = new FileInputStream(file)) {
            return new String(in.readAllBytes(), StandardCharsets.UTF_8);
        }
    }

    private interface Action {
        void run() throws IOException;
    }

    private static void missing(Action action, String what) {
        try {
            action.run();
        } catch (IOException e) {
            checks++;
            return;
        }
        throw new AssertionError(what + " is there");
    }

    /** While the JVM starts, with no natives registered: all paths are the host's. */
    public static void beforeMapping(String work) throws Exception {
        check(new File(work).isDirectory(), "work directory");
        check(new File("/usr/bin").isDirectory(), "/usr/bin");
        check(Files.isDirectory(Path.of("/usr/bin")), "/usr/bin with java.nio");
        same(new File("name").getAbsolutePath(), System.getProperty("user.dir") + "/name", "relative path");
        check(!new File("name").isAbsolute(), "a relative path is not absolute");
    }

    public static void run(String work) throws Exception {
        final String home = System.getProperty("java.home");
        names();
        hostFiles(home, work);
        guestFiles(work + "/guest");
        nio(work + "/guest");
        descriptors(work + "/guest");
        programs();
        // The JDK's own files, opened when the mapping is on: /dev/urandom, java.security, cacerts.
        new SecureRandom().nextBytes(new byte[16]);
        SecureRandom.getInstance("NativePRNG").nextBytes(new byte[16]);
        javax.net.ssl.SSLContext.getDefault();
        check(mapped() > 0, "guest paths reach the native mapping");
        System.out.println(checks + " checks passed on " + System.getProperty("os.name") + ", Java " + System.getProperty("java.version"));
    }

    private static void names() throws IOException {
        same(File.separator + File.pathSeparator, "/:", "separators");
        same(new File("/data//data/pkg/").getPath(), "/data/data/pkg", "normal path");
        same(new File("/").getPath(), "/", "root");
        same(new File("/data", "/files").getPath(), "/data/files", "child");
        same(new File("/data/a\\b:c").getName(), "a\\b:c", "a name with a backslash and a colon");
        same(new File("C:/x").isAbsolute(), false, "no drive letters");
        check(new File("/C:/x").getPath().equals("/C:/x"), "/C:/ is an ordinary directory");
        // Android apps run in /.
        same(new File("files/a").getAbsolutePath(), "/files/a", "relative path");
        same(new File("/data/data/../user").getCanonicalPath(), "/data/user", "canonical path");
        same(new File("/sdcard/Download").getCanonicalPath(), "/storage/emulated/0/Download", "canonical path over a link");
        same(new File(URI.create("file:///data/data/a%20b")).getPath(), "/data/data/a b", "file: URI");
        same(new File("/data/x").toURI().toString(), "file:/data/x", "URI of a file");
    }

    private static void hostFiles(String home, String work) throws Exception {
        check(new File(home, "lib/modules").length() > 1 << 20, "the JDK's modules file");
        check(read(new File(home, "release")).contains("JAVA_VERSION=\"21"), "java.io reads the JDK's release file");
        check(Files.readString(Path.of(home, "release")).contains("JAVA_VERSION=\"21"), "java.nio reads the JDK's release file");
        final File temp = File.createTempFile("axrb", ".txt");
        write(temp, "temporary");
        same(Files.readString(temp.toPath()), "temporary", "temporary file");
        check(temp.delete() && !temp.exists(), "temporary file is deleted");
        Files.delete(Files.createTempFile("axrb", null));
        // As /var is one on macOS.
        Files.createSymbolicLink(Path.of(work, "link"), Path.of(work, "guest"));
        same(new File(work, "link").getCanonicalPath(), new File(work).getCanonicalPath() + "/guest", "canonical host path over a link");
        same(new File(work + "/guest").getAbsolutePath(), work + "/guest", "a host path stays");
        // As dalvik.system.BaseDexClassLoader opens the converted app.
        final File jar = new File(System.getProperty("axrb.appJar"));
        try (JarFile file = new JarFile(jar);
                URLClassLoader loader = new URLClassLoader(new URL[] {jar.toURI().toURL()}, null);
                InputStream in = loader.getResourceAsStream("android/app/Activity.class")) {
            check(file.getEntry("android/app/Activity.class") != null, "entry of a host jar");
            same(in.read(), 0xca, "class file over a file: URL");
            same(loader.loadClass("android.graphics.Rect").getClassLoader(), loader, "class of a host jar");
        }
    }

    private static void guestFiles(String guest) throws IOException {
        final File dir = new File("/data/data/pkg/files");
        check(!dir.exists() && dir.mkdirs() && dir.isDirectory(), "mkdirs");
        check(new File(guest + "/data/data/pkg/files").isDirectory(), "the directory is the mounted one");
        final File file = new File(dir, "save.txt");
        write(file, "hello");
        same(read(new File(guest + "/data/data/pkg/files/save.txt")), "hello", "the host's file");
        same(read(file), "hello", "the guest's file");
        same(file.length(), 5L, "length");
        check(file.setLastModified(1_000_000_000_000L) && file.lastModified() == 1_000_000_000_000L, "time");
        try (RandomAccessFile random = new RandomAccessFile("/data/data/pkg/files/save.txt", "rw")) {
            random.seek(5);
            random.write(bytes(" there"));
            same(random.getChannel().size(), 11L, "size through the channel");
        }
        same(read(file), "hello there", "written with RandomAccessFile");
        check(file.renameTo(new File(dir, ".hidden")) && !file.exists(), "rename");
        same(Arrays.toString(dir.list()), "[.hidden]", "list");
        check(new File(dir, ".hidden").isHidden(), "dot files are hidden");
        check(new File(dir, ".hidden").delete(), "delete");
        final File named = new File("/sdcard/M\u00fcller", "\u6587\u4ef6.txt");
        check(named.getParentFile().mkdirs(), "mkdirs with other letters");
        write(named, "\u00fc");
        same(named.getParentFile().list()[0], "\u6587\u4ef6.txt", "names with other letters");
        same(read(new File(guest + "/sdcard/M\u00fcller/\u6587\u4ef6.txt")), "\u00fc", "shared storage");
        try (InputStream in = named.toURI().toURL().openStream()) {
            same(new String(in.readAllBytes(), StandardCharsets.UTF_8), "\u00fc", "file: URL of a guest file");
        }
        // The host's own files are none of the guest's.
        check(!new File("/etc/passwd").exists() && !new File("/usr/bin").exists(), "the host's /etc/passwd or /usr/bin");
        missing(() -> new FileInputStream("/etc/passwd").close(), "/etc/passwd");
        missing(() -> Files.readString(Path.of("/etc/passwd")), "/etc/passwd with java.nio");
        check(new File("/dev/null").exists(), "/dev/null");
    }

    private static void nio(String guest) throws IOException {
        final Path file = Path.of("/data/data/pkg/files/nio.txt");
        same(file.toString(), guest + "/data/data/pkg/files/nio.txt", "Path.of");
        Files.writeString(file, "nio");
        same(read(new File("/data/data/pkg/files/nio.txt")), "nio", "written with java.nio");
        same(Files.readString(Path.of("//data/data", "pkg/files/nio.txt")), "nio", "two slashes in front");
        same(Files.readString(Path.of(URI.create("file:///data/data/pkg/files/nio.txt"))), "nio", "Path of a URI");
        same(Files.readString(new File("/data/data/pkg/files/nio.txt").toPath()), "nio", "File.toPath");
        same(Files.readString(Path.of(file.toString())), "nio", "the host's name of a mounted file");
        try (FileChannel channel = FileChannel.open(file)) {
            same(channel.map(FileChannel.MapMode.READ_ONLY, 0, 3).get(1), (byte) 'i', "mapped file");
        }
        Files.delete(file);
        check(!new File("/data/data/pkg/files/nio.txt").exists(), "deleted with java.nio");
    }

    private static void descriptors(String guest) throws IOException {
        same(FileDescriptors.get(FileDescriptor.in), 0, "standard input");
        same(FileDescriptors.get(FileDescriptor.out), 1, "standard output");
        same(FileDescriptors.get(FileDescriptor.err), 2, "standard error");
        final File file = new File("/data/data/pkg/files/fd.txt");
        final ParcelFileDescriptor out = ParcelFileDescriptor.open(file, ParcelFileDescriptor.parseMode("rw"));
        final FileDescriptor fd = out.getFileDescriptor();
        final int number = out.getFd();
        check(number >= 5000, "the guest's number");
        check(fd.valid() && FileDescriptors.isFile(fd), "a file");
        same(getDescriptor(fd), number, "the number native code reads");
        try (ParcelFileDescriptor.AutoCloseOutputStream stream = new ParcelFileDescriptor.AutoCloseOutputStream(out)) {
            stream.write(bytes("descriptor"));
        }
        same(FileDescriptors.get(fd), -1, "a closed descriptor");
        check(!fd.valid() && !FileDescriptors.isFile(fd), "a closed descriptor is none of the host's");
        same(read(file), "descriptor", "written over a descriptor");
        try (InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY))) {
            same(new String(in.readAllBytes(), StandardCharsets.UTF_8), "descriptor", "read over a descriptor");
        }
        try (FileInputStream in = new FileInputStream(file)) {
            same(FileDescriptors.get(in.getFD()), -1, "a stream of the JDK has no guest number");
        }
        // A pipe or socket: a number without a file of the host.
        final FileDescriptor pipe = FileDescriptors.of(77);
        check(FileDescriptors.get(pipe) == 77 && !FileDescriptors.isFile(pipe), "a descriptor without a file");
        final FileDescriptor made = new FileDescriptor();
        setDescriptor(made, 78);
        same(FileDescriptors.get(made), 78, "a number native code wrote");
        setDescriptor(made, -1);
        same(FileDescriptors.get(made), -1, "no number, by native code");
        try {
            ParcelFileDescriptor.open(new File("/data/none"), ParcelFileDescriptor.MODE_READ_ONLY);
            throw new AssertionError("/data/none is there");
        } catch (FileNotFoundException e) {
            checks++;
        }
    }

    /** The host's programs are not the app's. The environment, which the JDK keeps with them, can be read. */
    private static void programs() {
        final ProcessBuilder shell = new ProcessBuilder("sh");
        same(shell.environment(), System.getenv(), "the environment of a program");
        same(shell.environment().get("PATH"), System.getenv("PATH"), "PATH");
        shell.environment().put("NAME", "value");
        final Runtime runtime = Runtime.getRuntime();
        noProgram(shell::start, "sh with an environment");
        noProgram(() -> runtime.exec("sh", new String[] {"NAME=value"}), "sh with only one variable");
        for (final String program : new String[] {"sh", "/bin/sh", "/bin/rm"}) noProgram(() -> runtime.exec(new String[] {program}), program);
    }

    private static void noProgram(Action start, String what) {
        try {
            start.run();
        } catch (IOException e) {
            check(e.getMessage().contains("No such file"), what);
            return;
        }
        throw new AssertionError(what + " ran");
    }
}
