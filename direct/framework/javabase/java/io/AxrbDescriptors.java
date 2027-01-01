package java.io;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.channels.FileChannel;
import java.util.Objects;
import jdk.internal.access.JavaIOFileDescriptorAccess;
import jdk.internal.access.SharedSecrets;
import jdk.internal.misc.VM;
import sun.nio.ch.FileChannelImpl;

/**
 * What FileInputStream and FileOutputStream do with a FileDescriptor on Android.
 * For a guest descriptor that is no file (a pipe, a socket, a device) the JDK
 * has no handle, so the guest's system calls read and write it. The converter
 * puts these calls into the two classes (com.axrb.converter.DescriptorStreams).
 */
final class AxrbDescriptors {
    private static final JavaIOFileDescriptorAccess ACCESS = SharedSecrets.getJavaIOFileDescriptorAccess();
    /** Of readSome and writeSome: nothing happened, the caller may ask again. */
    static final int INTERRUPTED = -2;
    // The system calls, from com.axrb.runtime.FileDescriptors: (FileDescriptor, byte[], int, int)int, twice,
    // (FileDescriptor)void and (FileDescriptor)int. Null until the framework has descriptors at all; `available` is
    // set last.
    private static MethodHandle read;
    private static MethodHandle write;
    private static MethodHandle wake;
    private static volatile MethodHandle available;

    private AxrbDescriptors() {}

    /** Whether the framework made the descriptor. The JDK numbers 0 to 2, too. */
    private static boolean isNumbered(FileDescriptor fd) {
        return available != null && AxrbHost.guestDescriptor(ACCESS, fd) > 2;
    }

    /** Whether the guest has to read and write it. A closed stream does neither, though its descriptor may be open. */
    static boolean isGuest(FileDescriptor fd, boolean closed) throws IOException {
        if (closed) throw new IOException("Stream Closed");
        return isNumbered(fd) && !AxrbHost.hasHandle(ACCESS, fd);
    }

    /** As above, before `len` bytes: it is no error to move none. */
    static boolean isGuest(FileDescriptor fd, boolean closed, int len) throws IOException {
        return isGuest(fd, closed && len > 0);
    }

    static boolean isGuest(FileDescriptor fd, boolean closed, byte[] b) throws IOException {
        return isGuest(fd, closed && b.length > 0);
    }

    /** Whether transferTo has to read and write. The JDK's own way is from file to file, past a write() of a subclass. */
    static boolean isCopied(FileDescriptor from, boolean closed, OutputStream to) throws IOException {
        return isGuest(from, closed) || (to instanceof FileOutputStream out && (out.getClass() != FileOutputStream.class || isGuest(out.getFD(), false)));
    }

    static int read(FileDescriptor fd) throws IOException {
        final byte[] one = new byte[1];
        return read(fd, one, 0, 1) < 0 ? -1 : one[0] & 0xff;
    }

    static int read(FileDescriptor fd, byte[] b) throws IOException {
        return read(fd, b, 0, b.length);
    }

    /** -1 at the end, 0 if a descriptor that does not wait has nothing. */
    static int read(FileDescriptor fd, byte[] b, int off, int len) throws IOException {
        Objects.checkFromIndexSize(off, len, b.length);
        if (len == 0) return 0;
        int count;
        do {
            count = readSome(fd, b, off, len);
        } while (count == INTERRUPTED);
        return count;
    }

    /** One system call. As read, or INTERRUPTED. */
    static int readSome(FileDescriptor fd, byte[] b, int off, int len) throws IOException {
        try {
            return (int) read.invokeExact(fd, b, off, len);
        } catch (Throwable e) {
            throw thrown(e);
        }
    }

    static int available(FileDescriptor fd) throws IOException {
        try {
            return (int) available.invokeExact(fd);
        } catch (Throwable e) {
            throw thrown(e);
        }
    }

    static void write(FileDescriptor fd, int b) throws IOException {
        write(fd, new byte[] {(byte) b}, 0, 1);
    }

    static void write(FileDescriptor fd, byte[] b) throws IOException {
        write(fd, b, 0, b.length);
    }

    static void write(FileDescriptor fd, byte[] b, int off, int len) throws IOException {
        Objects.checkFromIndexSize(off, len, b.length);
        while (len > 0) {
            final int count = writeSome(fd, b, off, len);
            if (count == INTERRUPTED) continue;
            if (count == 0) throw new IOException("write failed: EAGAIN (Try again)");
            off += count;
            len -= count;
        }
    }

    /** Interrupts the system calls that wait in the descriptor. */
    static void wake(FileDescriptor fd) throws IOException {
        try {
            wake.invokeExact(fd);
        } catch (Throwable e) {
            throw thrown(e);
        }
    }

    /** One system call. 0 if a descriptor that does not wait takes nothing, or INTERRUPTED. */
    static int writeSome(FileDescriptor fd, byte[] b, int off, int len) throws IOException {
        try {
            return (int) write.invokeExact(fd, b, off, len);
        } catch (Throwable e) {
            throw thrown(e);
        }
    }

    private static IOException thrown(Throwable e) {
        if (e instanceof RuntimeException r) throw r;
        if (e instanceof Error r) throw r;
        return e instanceof IOException r ? r : new IOException(e);
    }

    /** FileDescriptor's own field: the first stream (or RandomAccessFile) of the descriptor, which opened the file. */
    private static final class Owner {
        private static final VarHandle PARENT;

        static {
            try {
                PARENT = MethodHandles.privateLookupIn(FileDescriptor.class, MethodHandles.lookup()).findVarHandle(FileDescriptor.class, "parent", Closeable.class);
            } catch (ReflectiveOperationException e) {
                throw new ExceptionInInitializerError(e);
            }
        }

        static Closeable of(FileDescriptor fd) {
            synchronized (fd) {
                return (Closeable) PARENT.get(fd);
            }
        }
    }

    /**
     * In place of FileDescriptor.attach, for a new stream. With the JDK all streams of a descriptor close when one does,
     * and the file with them. On Android only who opened the file closes it, so nobody else is attached. The framework
     * wants to hear of each stream of its own descriptors (FileDescriptors.Streams); they are not closed from here.
     */
    static void attach(FileDescriptor fd, Closeable stream) {
        if (!VM.isBooted() || isNumbered(fd) || Owner.of(fd) == null) fd.attach(stream);
    }

    /** In place of FileDescriptor.closeAll, when `stream` closes. */
    static void closeAll(FileDescriptor fd, Closeable releaser, Closeable stream) throws IOException {
        if (!VM.isBooted() || isNumbered(fd) || Owner.of(fd) == stream) fd.closeAll(releaser);
    }

    /** In place of FileChannelImpl.open. */
    static FileChannel open(FileDescriptor fd, String path, boolean readable, boolean writable, boolean direct, Closeable stream) {
        if (isNumbered(fd) && !AxrbHost.hasHandle(ACCESS, fd)) return new AxrbChannel(fd, readable, stream);
        return FileChannelImpl.open(fd, path, readable, writable, direct, stream);
    }
}
