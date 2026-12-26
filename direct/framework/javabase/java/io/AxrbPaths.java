package java.io;

/**
 * Guest (Android) path -> host path, through AXRB's guest file system. Until
 * the host enables it (after registering the native), paths are used as they
 * are: the JDK's own start-up only touches host paths.
 */
public final class AxrbPaths {
    static volatile boolean enabled;

    private AxrbPaths() {}

    /** The host path that file operations on `path` use. */
    public static String host(String path) {
        if (path == null || !enabled || AxrbHost.isHost(path)) return path;
        String absolute = path.startsWith("/") ? path : "/" + path;
        String host = hostPath(absolute);
        return host != null ? host : path;
    }

    /** The same for a stream, which can be one of a device as well. */
    static String hostOrDevice(String path) {
        String host = host(path);
        return host == path && enabled && path != null ? AxrbHost.deviceFile(path) : host;
    }

    /** The canonical guest path (symbolic links of the guest file system resolved). */
    static String canonical(String path) {
        if (!enabled || AxrbHost.isHost(path)) return path;
        String c = canonicalPath(path);
        return c != null ? c : path;
    }

    /** What query() answers, as FileSystem's methods return it: 0 without the file. */
    static final int ATTRIBUTES = 0, LENGTH = 1, MODIFIED = 2;

    /** The JDK has to ask, by the host path. */
    static final long UNANSWERED = Long.MIN_VALUE;

    /**
     * One fact about the file of a guest path, for one call instead of the
     * mapping and the JDK's own query. UNANSWERED for the host's paths and for
     * what the JDK looks at more closely: links, very long paths, /proc...
     */
    static long query(String path, int what) {
        if (!enabled || AxrbHost.isHost(path)) return UNANSWERED;
        return queryPath(path.startsWith("/") ? path : "/" + path, what);
    }

    private static native String hostPath(String guestPath);

    private static native long queryPath(String guestPath, int what);

    private static native String canonicalPath(String guestPath);

    /** Whether a path is the host's own. Registered on macOS and Linux only (AxrbHost). */
    static native boolean isHostPath(String path);
}
