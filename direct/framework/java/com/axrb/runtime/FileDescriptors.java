package com.axrb.runtime;

import java.io.FileDescriptor;
import java.lang.reflect.Field;

/**
 * Android's FileDescriptor.getInt$()/setInt$(): the descriptor number of a
 * java.io.FileDescriptor. In this runtime the number is a guest (Linux)
 * descriptor of AXRB's system-call layer, kept in a private field that the
 * JDK's streams do not use: "fd" on Windows, "handle" elsewhere (the JVM runs
 * with java.base/java.io opened to the framework).
 */
public final class FileDescriptors {
    private static final Field GUEST;
    // What the JDK's streams use: a Windows handle, or a descriptor of the host
    // elsewhere. Set too when the guest descriptor is a host file, so that Java
    // can read and write it.
    private static final Field HOST;

    static {
        GUEST = field(GuestFiles.WINDOWS ? "fd" : "handle");
        HOST = field(GuestFiles.WINDOWS ? "handle" : "fd");
        if (!GuestFiles.WINDOWS) {
            // The JDK numbers its standard streams in "fd" only.
            set(FileDescriptor.in, 0);
            set(FileDescriptor.out, 1);
            set(FileDescriptor.err, 2);
        }
    }

    private static Field field(String name) {
        try {
            Field f = FileDescriptor.class.getDeclaredField(name);
            f.setAccessible(true);
            return f;
        } catch (ReflectiveOperationException | RuntimeException e) {
            return null;
        }
    }

    private static native long nativeHostHandle(int fd);

    private FileDescriptors() {}

    public static int get(FileDescriptor fd) {
        try {
            return GUEST != null && fd != null ? (int) GUEST.getLong(fd) : -1;
        } catch (IllegalAccessException e) {
            return -1;
        }
    }

    public static void set(FileDescriptor fd, int value) {
        try {
            if (GUEST != null && fd != null) GUEST.setInt(fd, value);
            if (HOST != null && fd != null && value >= 0 && HOST.getLong(fd) == -1) {
                long host = nativeHostHandle(value);
                if (host == -1) return;
                if (GuestFiles.WINDOWS) HOST.setLong(fd, host);
                else HOST.setInt(fd, (int) host);
            }
        } catch (IllegalAccessException | UnsatisfiedLinkError e) {
            // no host handle: the descriptor serves native code only
        }
    }

    /** Whether Java's own streams can use the descriptor. */
    public static boolean isFile(FileDescriptor fd) {
        try {
            return HOST == null || HOST.getLong(fd) != -1;
        } catch (IllegalAccessException e) {
            return true;
        }
    }

    public static FileDescriptor of(int value) {
        FileDescriptor fd = new FileDescriptor();
        set(fd, value);
        return fd;
    }
}
