package java.io;

/**
 * What java.io has to know about the host: macOS or Linux. Paths are written
 * the guest's way there, so only the runtime can tell a host path from one of
 * the guest's (AxrbPaths.isHostPath). (javabase-windows has the same class for
 * Windows.)
 */
final class AxrbHost {
    static final char PATH_SEPARATOR = ':';

    private static final FileSystem UNIX = new UnixFileSystem();

    private AxrbHost() {}

    /** The guest's number, if the framework made the descriptor: it is in the field that the JDK does not use here. */
    static int guestDescriptor(jdk.internal.access.JavaIOFileDescriptorAccess access, FileDescriptor fd) {
        return (int) access.getHandle(fd);
    }

    /** Whether the JDK can use the descriptor. */
    static boolean hasHandle(jdk.internal.access.JavaIOFileDescriptorAccess access, FileDescriptor fd) {
        return access.get(fd) != -1;
    }

    static FileSystem fileSystem() {
        return UNIX;
    }

    /** Whatever rename(2) refuses, Android refuses as well. */
    static boolean replace(File from, File to) {
        return false;
    }

    /** A path of the JDK, the runtime or a mounted directory; every path until the guest's are mapped. */
    static boolean isHost(String path) {
        return !AxrbPaths.enabled || (path.startsWith("/") && AxrbPaths.isHostPath(path));
    }

    static String normalize(String path) {
        return UNIX.normalize(path);
    }

    static int prefixLength(String path) {
        return UNIX.prefixLength(path);
    }

    static boolean isAbsolute(String path) {
        return path.startsWith("/");
    }

    static String fromURIPath(String path) {
        return UNIX.fromURIPath(path);
    }

    /** The host has Android's devices (/dev/urandom, /dev/null...) under the same names. */
    static String deviceFile(String path) {
        return path;
    }
}
