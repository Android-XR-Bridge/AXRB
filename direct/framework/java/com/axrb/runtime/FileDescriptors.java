package com.axrb.runtime;

import java.io.FileDescriptor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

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
    // can read and write it. Each FileDescriptor has one of its own, and it goes
    // with the number.
    private static final Field HOST;
    // What the JDK's streams close it with. It clears the field first, under the
    // FileDescriptor's lock: whoever comes second closes nothing.
    private static final Method CLOSE;

    static {
        GUEST = field(GuestFiles.WINDOWS ? "fd" : "handle");
        HOST = field(GuestFiles.WINDOWS ? "handle" : "fd");
        if (!GuestFiles.WINDOWS) {
            // The JDK numbers its standard streams in "fd" only.
            set(FileDescriptor.in, 0);
            set(FileDescriptor.out, 1);
            set(FileDescriptor.err, 2);
        }
        Method close = null;
        try {
            close = FileDescriptor.class.getDeclaredMethod("close");
            close.setAccessible(true);
        } catch (ReflectiveOperationException | RuntimeException e) {
            // the host's descriptors stay open
        }
        CLOSE = close;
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
        if (fd == null) return;
        synchronized (fd) {
            closeHost(fd);
            try {
                if (GUEST != null) GUEST.setInt(fd, value);
                if (HOST != null && value >= 0 && HOST.getLong(fd) == -1) {
                    long host = nativeHostHandle(value);
                    if (host == -1) return;
                    if (GuestFiles.WINDOWS) HOST.setLong(fd, host);
                    else HOST.setInt(fd, (int) host);
                }
            } catch (IllegalAccessException | UnsatisfiedLinkError e) {
                // no host handle: the descriptor serves native code only
            }
        }
    }

    /** Takes the number out of the descriptor for the caller to close. Only one caller gets it, the others -1. */
    public static int release(FileDescriptor fd) {
        if (fd == null) return -1;
        synchronized (fd) {
            final int number = get(fd);
            set(fd, -1);
            return number;
        }
    }

    // Only what set() opened: a descriptor of the JDK's own has no number of the
    // guest, except for the process's input and output.
    private static void closeHost(FileDescriptor fd) {
        if (CLOSE == null || get(fd) < 0 || fd == FileDescriptor.in || fd == FileDescriptor.out || fd == FileDescriptor.err) return;
        try {
            CLOSE.invoke(fd);
        } catch (ReflectiveOperationException e) {
            // closed all the same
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
