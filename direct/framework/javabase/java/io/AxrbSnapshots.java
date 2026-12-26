package java.io;

/**
 * The host files that stand for what AXRB's runtime makes up when it is read
 * (/proc/self/status, /sys/...; src/hle/jvm.cpp). On Windows they disappear
 * with the process, however it ends, and such a file can only be opened by
 * those who agree to that (FILE_SHARE_DELETE), which java.io's streams do not:
 * here they get a handle that the runtime opened. The converter adds the call
 * (com.axrb.converter.SnapshotStreams).
 */
final class AxrbSnapshots {
    /** How the paths of these files begin. Set by the host, and only where the JDK cannot open them. */
    private static volatile String prefix;

    private AxrbSnapshots() {}

    /** Opens `path` in `fd` if it is one of these files. */
    static boolean open(FileDescriptor fd, String path) {
        final String begin = prefix;
        if (begin == null || path == null || !path.startsWith(begin)) return false;
        final long handle = openSnapshot(path);
        if (handle == 0) return false;  // the JDK's own open says why
        fd.setHandle(handle);
        return true;
    }

    private static native long openSnapshot(String path);
}
