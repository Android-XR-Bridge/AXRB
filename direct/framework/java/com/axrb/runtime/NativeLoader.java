package com.axrb.runtime;

/**
 * System.loadLibrary/System.load for guest (ARM64) libraries. The app's
 * classes are rewritten at conversion time so that these calls land here
 * instead of the JDK's (which would look for the PC's own). Loading runs the
 * library's constructors, binds its exported Java_* functions to the native
 * methods of the caller's class loader, then calls JNI_OnLoad.
 */
public final class NativeLoader {
    private static final StackWalker WALKER = StackWalker.getInstance(StackWalker.Option.RETAIN_CLASS_REFERENCE);

    private NativeLoader() {}

    public static void loadLibrary(String name) {
        load(mapLibraryName(name), loaderOf(caller()));
    }

    public static void load(String path) {
        load(path, loaderOf(caller()));
    }

    private static volatile ClassLoader sAppLoader;

    /** The first class outside NativeLoader on the stack; null when native code called in through JNI. */
    private static Class<?> caller() {
        return WALKER.walk(frames -> frames.map(StackWalker.StackFrame::getDeclaringClass)
                .filter(c -> c != NativeLoader.class).findFirst().orElse(null));
    }

    public static void runtimeLoadLibrary(Runtime runtime, String name) {
        load(mapLibraryName(name), loaderOf(caller()));
    }

    public static void runtimeLoad(Runtime runtime, String path) {
        load(path, loaderOf(caller()));
    }

    public static String mapLibraryName(String name) {
        return "lib" + name + ".so";
    }

    public static String findLibrary(String name) {
        return nativeFindLibrary(mapLibraryName(name));
    }

    private static ClassLoader loaderOf(Class<?> caller) {
        ClassLoader loader = caller != null ? caller.getClassLoader() : null;
        if (loader == null || loader == NativeLoader.class.getClassLoader()) loader = sAppLoader;
        return loader != null ? loader : ClassLoader.getSystemClassLoader();
    }

    private static void load(String nameOrPath, ClassLoader loader) {
        String error = nativeLoad(nameOrPath, loader);
        if (error != null) throw new UnsatisfiedLinkError(error);
    }

    /** Whether a guest path names an existing file. */
    public static boolean guestFileExists(String path) {
        return nativeGuestFileExists(path);
    }

    /**
     * The host jar with the converted code of DEX/APK files a game opens at
     * run time (DexClassLoader), or null when there is none yet.
     */
    public static String convertedJar(String guestDexPath) {
        return nativeConvertedJar(guestDexPath);
    }

    /** Null on success, otherwise the dlopen error text. */
    private static native String nativeLoad(String nameOrPath, ClassLoader loader);

    private static native String nativeFindLibrary(String name);

    private static native boolean nativeGuestFileExists(String path);

    private static native String nativeConvertedJar(String guestDexPath);

    /** Classes native code looks up with JNI FindClass come from this loader too. */
    public static void setAppClassLoader(ClassLoader loader) {
        sAppLoader = loader;
        nativeSetAppClassLoader(loader);
    }

    /** The application's class loader; the framework's own while there is none. */
    public static ClassLoader appClassLoader() {
        final ClassLoader loader = sAppLoader;
        return loader != null ? loader : NativeLoader.class.getClassLoader();
    }

    private static native void nativeSetAppClassLoader(ClassLoader loader);
}
