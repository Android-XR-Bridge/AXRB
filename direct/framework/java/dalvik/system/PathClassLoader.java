package dalvik.system;

/** The application's class loader (Android's PathClassLoader). */
public class PathClassLoader extends BaseDexClassLoader {
    public PathClassLoader(String dexPath, ClassLoader parent) {
        super(dexPath, (java.io.File) null, null, parent);
    }

    public PathClassLoader(String dexPath, String librarySearchPath, ClassLoader parent) {
        super(dexPath, (java.io.File) null, librarySearchPath, parent);
    }

    /** The runtime's loader for the installed app: its converted jar is known. */
    public static PathClassLoader forApp(String guestApk, String hostJar, String librarySearchPath, ClassLoader parent) {
        return new PathClassLoader(guestApk, hostJar, librarySearchPath, parent);
    }

    private PathClassLoader(String guestApk, String hostJar, String librarySearchPath, ClassLoader parent) {
        super(guestApk, hostJar, librarySearchPath, parent, true);
    }
}
