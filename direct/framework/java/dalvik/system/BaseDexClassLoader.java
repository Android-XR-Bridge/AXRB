package dalvik.system;

import java.io.File;
import java.net.MalformedURLException;
import java.net.URL;
import java.net.URLClassLoader;

/**
 * Android's class loader over DEX code, on the desktop JVM: the DEX files were
 * converted to a jar when the app was installed (direct/converter), which this
 * loader reads; native libraries are found in the guest library search path
 * (findLibrary, which engines such as Unity call through JNI).
 */
public class BaseDexClassLoader extends URLClassLoader {
    static {
        ClassLoader.registerAsParallelCapable();
    }

    private final String dexPath;
    private final String librarySearchPath;

    public BaseDexClassLoader(String dexPath, File optimizedDirectory, String librarySearchPath, ClassLoader parent) {
        super(convertedUrls(dexPath), parent);
        this.dexPath = dexPath;
        this.librarySearchPath = librarySearchPath;
    }

    /** The runtime's loader over an already converted jar (a host path). */
    protected BaseDexClassLoader(String dexPath, String hostJar, String librarySearchPath, ClassLoader parent, boolean converted) {
        super(urls(hostJar), parent);
        this.dexPath = dexPath;
        this.librarySearchPath = librarySearchPath;
    }

    private static URL[] convertedUrls(String dexPath) {
        final java.util.ArrayList<URL> all = new java.util.ArrayList<>();
        for (String part : dexPath.split(":")) {
            if (!part.isEmpty()) java.util.Collections.addAll(all, urls(com.axrb.runtime.NativeLoader.convertedJar(part)));
        }
        return all.toArray(new URL[0]);
    }

    private static URL[] urls(String hostJar) {
        if (hostJar == null) return new URL[0];
        try {
            return new URL[] {new File(hostJar).toURI().toURL()};
        } catch (MalformedURLException e) {
            throw new IllegalArgumentException(hostJar, e);
        }
    }

    // ART's loaders take binary names with slashes as well (native code that
    // calls findClass/loadClass with JNI-style names relies on it).
    @Override
    protected Class<?> findClass(String name) throws ClassNotFoundException {
        String binary = name.replace('/', '.');
        // A class this loader already defined (ART returns it; defining it again would fail).
        synchronized (getClassLoadingLock(binary)) {
            Class<?> loaded = findLoadedClass(binary);
            return loaded != null ? loaded : super.findClass(binary);
        }
    }

    @Override
    protected Class<?> loadClass(String name, boolean resolve) throws ClassNotFoundException {
        return super.loadClass(name.replace('/', '.'), resolve);
    }

    /** Guest path of a native library in this loader's search path, or null. */
    @Override
    public String findLibrary(String name) {
        if (librarySearchPath == null) return null;
        String file = "lib" + name + ".so";
        for (String dir : librarySearchPath.split(":")) {
            if (dir.isEmpty()) continue;
            String path = dir + "/" + file;
            if (com.axrb.runtime.NativeLoader.guestFileExists(path)) return path;
        }
        return null;
    }

    public String getLdLibraryPath() {
        return librarySearchPath == null ? "" : librarySearchPath;
    }

    @Override
    public String toString() {
        return getClass().getName() + "[DexPathList[[zip file \"" + dexPath + "\"],nativeLibraryDirectories=[" + librarySearchPath + "]]]";
    }
}
