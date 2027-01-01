package com.axrb.runtime;

import java.io.File;

/**
 * Android paths for Java code on the desktop JVM. java.io.File on Windows
 * would turn "/data/data/pkg" into "C:\data\data\pkg", so the framework hands
 * out the host path that AXRB's guest file system maps the Android path to.
 * Java then reads and writes the same files as the game's native code, which
 * gets host paths back translated to guest paths by the system-call layer.
 */
public final class GuestFiles {
    /** The JVM runs on Windows, not on macOS or Linux. */
    static final boolean WINDOWS = File.pathSeparatorChar == ';';

    private GuestFiles() {}

    /** The host File of an absolute guest path (the guest path itself if unmapped). */
    public static File file(String guestPath) {
        String host = nativeHostPath(guestPath);
        return new File(host != null ? host : guestPath);
    }

    public static File file(File parent, String child) {
        return new File(parent, child);
    }

    /** The host path of a guest path, null when the guest file system has no host file there. */
    public static String hostPath(String guestPath) {
        return nativeHostPath(guestPath);
    }

    private static native String nativeHostPath(String guestPath);
}
