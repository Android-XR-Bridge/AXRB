package com.axrb.runtime;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.Closeable;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.IOException;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.AbstractList;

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
    // For Streams: whether the JDK's streams have closed the FileDescriptor already,
    // those made from it, whether they and channels write at the end of the file,
    // and a stream's position. All or none.
    private static final Field CLOSED;
    private static final Field STREAMS;
    private static final Field APPEND;
    private static final Method POSITION;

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
        Field closed = field("closed"), streams = field("otherParents"), append = field("append");
        Method position = null;
        try {
            position = FileInputStream.class.getDeclaredMethod("position0");
            position.setAccessible(true);
        } catch (ReflectiveOperationException | RuntimeException e) {
            // a stream closes the descriptor it was made from, as the JDK's do
        }
        final boolean all = closed != null && streams != null && append != null && position != null;
        CLOSED = all ? closed : null;
        STREAMS = all ? streams : null;
        APPEND = all ? append : null;
        POSITION = all ? position : null;
        try {
            final Class<?> patched = Class.forName("java.io.AxrbDescriptors");
            final MethodHandles.Lookup own = MethodHandles.lookup();
            final MethodType some = MethodType.methodType(int.class, FileDescriptor.class, byte[].class, int.class, int.class);
            setStatic(patched, "read", own.findStatic(FileDescriptors.class, "read", some));
            setStatic(patched, "write", own.findStatic(FileDescriptors.class, "write", some));
            setStatic(patched, "wake", own.findStatic(FileDescriptors.class, "wake", MethodType.methodType(void.class, FileDescriptor.class)));
            setStatic(patched, "available", own.findStatic(FileDescriptors.class, "available", MethodType.methodType(int.class, FileDescriptor.class)));
        } catch (ReflectiveOperationException | RuntimeException e) {
            // Java's streams work with files only
        }
    }

    private static void setStatic(Class<?> owner, String name, Object value) throws ReflectiveOperationException {
        final Field f = owner.getDeclaredField(name);
        f.setAccessible(true);
        f.set(null, value);
    }

    // What java.io's streams do with a descriptor that is no file (java.io.AxrbDescriptors).

    /** -1 at the end, 0 if nothing is there and the descriptor does not wait, -2 if something interrupted it. */
    private static int read(FileDescriptor fd, byte[] b, int off, int len) throws IOException {
        try {
            final int count = Os.read(fd, b, off, len);
            return count == 0 ? -1 : count;
        } catch (ErrnoException e) {
            return nothing(e);
        }
    }

    /** 0 if there is no room and the descriptor does not wait, -2 if something interrupted it. */
    private static int write(FileDescriptor fd, byte[] b, int off, int len) throws IOException {
        try {
            return Os.write(fd, b, off, len);
        } catch (ErrnoException e) {
            return nothing(e);
        }
    }

    private static int nothing(ErrnoException e) throws IOException {
        if (e.errno == OsConstants.EAGAIN) return 0;
        if (e.errno == OsConstants.EINTR) return -2;
        throw e.rethrowAsIOException();
    }

    /** Interrupts the reads and writes that wait in the descriptor. */
    private static void wake(FileDescriptor fd) {
        OsHost.wake(get(fd), false);
    }

    private static int available(FileDescriptor fd) {
        final byte[] count = new byte[4];
        final long result = OsHost.call(29, (long) get(fd), (long) OsConstants.FIONREAD, count);
        return result < 0 ? 0 : ByteBuffer.wrap(count).order(ByteOrder.LITTLE_ENDIAN).getInt();
    }

    /**
     * On Android a stream made from a FileDescriptor does not own it: closing the stream leaves it open for the next
     * one. The JDK closes it with the first stream, but not when it takes it for closed already.
     *
     * Android's streams and system calls also move one and the same position, and both write at the end of the file
     * after O_APPEND. Here each side has its own of these. This is in place of the FileDescriptor's list of streams, so
     * it hears of each new one, and brings the two together.
     */
    private static final class Streams extends AbstractList<Closeable> {
        private final FileDescriptor fd;
        private final FileInputStream java;  // to ask for the position and to change it
        private long last = -1;  // where both were last together. -1: no stream so far

        Streams(FileDescriptor fd) throws IllegalAccessException {
            this.fd = fd;
            java = new FileInputStream(fd);
            STREAMS.set(fd, this);
            CLOSED.setBoolean(fd, true);
            APPEND.setBoolean(fd, false);
        }

        /** The JDK, for a new stream. Not kept: there can be any number. */
        @Override
        public boolean add(Closeable stream) {
            try {
                if (last < 0) last = (long) POSITION.invoke(java);
            } catch (ReflectiveOperationException e) {
                // closed
            }
            sync();
            return true;
        }

        @Override
        public Closeable get(int index) {
            throw new IndexOutOfBoundsException(index);
        }

        @Override
        public int size() {
            return 0;
        }

        /** The side that has moved is right. O_APPEND is the system calls'. */
        void sync() {
            if (last < 0 || !isFile(fd)) return;
            try {
                final int number = FileDescriptors.get(fd);
                final boolean append = APPEND.getBoolean(fd);
                if (nativeAppends(number, HOST.getLong(fd), append) != append) APPEND.setBoolean(fd, !append);
                final long streams = (long) POSITION.invoke(java), calls = OsHost.call(62, (long) number, 0L, 1L);  // lseek, SEEK_CUR
                if (streams != last) {
                    OsHost.call(62, (long) number, streams, 0L);  // SEEK_SET
                    last = streams;
                } else if (calls >= 0 && calls != last) {
                    java.skip(calls - last);
                    last = calls;
                }
            } catch (ReflectiveOperationException | IOException e) {
                // closed
            }
        }
    }

    /**
     * Before and after a system call that uses or moves the position, and after one that changes O_APPEND: Java's streams
     * may have moved it, and see what has changed.
     */
    public static void sync(FileDescriptor fd) {
        if (STREAMS == null || fd == null) return;
        try {
            if (STREAMS.get(fd) instanceof Streams streams) {
                synchronized (fd) {
                    streams.sync();
                }
            }
        } catch (IllegalAccessException e) {
            // cannot be: it is accessible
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

    private static native boolean nativeAppends(int fd, long host, boolean known);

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
                    if (STREAMS != null) new Streams(fd);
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
            sync(fd);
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
