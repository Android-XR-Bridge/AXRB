package java.io;

import java.nio.file.Files;
import java.nio.file.InvalidPathException;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;

/**
 * What java.io has to know about the host: Windows. Host paths have a drive
 * letter or are UNC paths, so they never look like the guest's.
 * (javabase-unix has the same class for macOS and Linux.)
 */
final class AxrbHost {
    static final char PATH_SEPARATOR = ';';

    private AxrbHost() {}

    /** The guest's number, if the framework made the descriptor: it is in the field that the JDK does not use here. */
    static int guestDescriptor(jdk.internal.access.JavaIOFileDescriptorAccess access, FileDescriptor fd) {
        return access.get(fd);
    }

    /** Whether the JDK can use the descriptor. */
    static boolean hasHandle(jdk.internal.access.JavaIOFileDescriptorAccess access, FileDescriptor fd) {
        return access.getHandle(fd) != -1;
    }

    static FileSystem fileSystem() {
        return new WinNTFileSystem();
    }

    /**
     * The renames that work on Android and not in the JDK for Windows: over
     * an existing file, and of a directory over an empty one.
     */
    static boolean replace(File from, File to) {
        try {
            Path source = Path.of(from.getPath()), target = Path.of(to.getPath());
            boolean directory = Files.isDirectory(source, LinkOption.NOFOLLOW_LINKS);
            if (directory != Files.isDirectory(target, LinkOption.NOFOLLOW_LINKS) || Files.isSameFile(source, target)) return false;
            if (directory) Files.delete(target);  // fails if there is something in it
            try {
                Files.move(source, target, StandardCopyOption.ATOMIC_MOVE);
            } catch (IOException e) {
                if (directory) Files.createDirectory(target);
                return false;
            }
            return true;
        } catch (IOException | InvalidPathException e) {
            return false;
        }
    }

    /** A Windows path (drive letter or UNC). */
    static boolean isHost(String path) {
        if (path.length() >= 2 && path.charAt(1) == ':' && Character.isLetter(path.charAt(0))) return true;
        return path.startsWith("\\\\");
    }

    static String normalize(String path) {
        // file: URLs of host files decode to "/C:/..." (and "\C:\..." in the
        // JDK's Windows jar URL mapper).
        if (path.length() > 3 && (path.charAt(0) == '/' || path.charAt(0) == '\\') && path.charAt(2) == ':' &&
            Character.isLetter(path.charAt(1)))
            path = path.substring(1);
        // Host paths use '/' too (File.separatorChar): Windows accepts both.
        boolean host = isHost(path);
        int n = path.length();
        StringBuilder b = new StringBuilder(n);
        char previous = 0;
        for (int i = 0; i < n; i++) {
            char c = path.charAt(i);
            if (host && c == '\\') c = '/';
            // Keep a UNC path's leading "//".
            if (c == '/' && previous == '/' && !(host && i == 1)) continue;
            b.append(c);
            previous = c;
        }
        int keep = host ? prefixLength(b.toString()) : 1;
        while (b.length() > keep && b.charAt(b.length() - 1) == '/') b.setLength(b.length() - 1);
        return b.toString();
    }

    static int prefixLength(String path) {
        if (isHost(path)) {
            if (path.startsWith("//") || path.startsWith("\\\\")) return 2;
            return path.length() > 2 && (path.charAt(2) == '/' || path.charAt(2) == '\\') ? 3 : 2;
        }
        return path.startsWith("/") ? 1 : 0;
    }

    static boolean isAbsolute(String path) {
        return path.startsWith("/") || (isHost(path) && prefixLength(path) != 2) || path.startsWith("//");
    }

    static String fromURIPath(String path) {
        // file:///C:/... is a host path; file:///data/... a guest path.
        if (path.length() > 2 && path.charAt(0) == '/' && path.charAt(2) == ':') path = path.substring(1);
        if (path.length() > 1 && path.endsWith("/")) return path.substring(0, path.length() - 1);
        return path;
    }

    /** What streams of Android's devices open, as Windows does not have these: its null device. */
    static String deviceFile(String path) {
        return device(path, false) != null ? "NUL" : path;
    }

    /** What a FileInputStream of `path` reads if that is one of these devices, else null (all files). */
    static InputStream device(String path, boolean closed) {
        if (path == null || !path.startsWith("/dev/") || closed) return null;
        return switch (path) {
            case "/dev/urandom", "/dev/random" -> Device.RANDOM;
            case "/dev/zero" -> Device.ZERO;
            case "/dev/null" -> Device.NULL;
            default -> null;
        };
    }

    /** An endless device: random numbers, or zeros. */
    private static final class Device extends InputStream {
        static final InputStream RANDOM = new Device(new java.security.SecureRandom()), ZERO = new Device(null), NULL = nullInputStream();

        private final java.security.SecureRandom random;

        private Device(java.security.SecureRandom random) {
            this.random = random;
        }

        @Override
        public int read() {
            return random == null ? 0 : random.nextInt(256);
        }

        @Override
        public int read(byte[] b, int off, int len) {
            java.util.Objects.checkFromIndexSize(off, len, b.length);
            byte[] bytes = new byte[len];
            if (random != null) random.nextBytes(bytes);
            System.arraycopy(bytes, 0, b, off, len);
            return len;
        }

        @Override
        public long skip(long n) {
            return Math.max(n, 0);
        }
    }
}
