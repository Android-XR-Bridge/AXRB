package java.io;

import java.nio.ByteBuffer;
import java.nio.MappedByteBuffer;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.NonReadableChannelException;
import java.nio.channels.NonWritableChannelException;
import java.nio.channels.ReadableByteChannel;
import java.nio.channels.WritableByteChannel;
import java.util.Objects;

/**
 * The channel of a stream whose descriptor is no file (AxrbDescriptors). It reads or writes on; there are no positions.
 * Closing it, or interrupting a thread that waits in it, ends the waiting as with every channel.
 */
final class AxrbChannel extends FileChannel {
    private static final int AT_ONCE = 1 << 16;

    private final FileDescriptor fd;
    private final boolean readable;
    private final Closeable stream;
    private final Object lock = new Object();
    private int inside;  // threads that read or write now

    AxrbChannel(FileDescriptor fd, boolean readable, Closeable stream) {
        this.fd = fd;
        this.readable = readable;
        this.stream = stream;
    }

    private void check(boolean reads) throws IOException {
        if (!isOpen()) throw new ClosedChannelException();
        if (reads && !readable) throw new NonReadableChannelException();
        if (!reads && readable) throw new NonWritableChannelException();
    }

    private void enter() {
        begin();
        synchronized (lock) {
            inside++;
        }
    }

    private void leave(boolean completed) throws IOException {
        synchronized (lock) {
            inside--;
            lock.notifyAll();
        }
        end(completed);
    }

    @Override
    public int read(ByteBuffer to) throws IOException {
        check(true);
        final byte[] part = new byte[Math.min(to.remaining(), AT_ONCE)];
        if (part.length == 0) return 0;
        int count = AxrbDescriptors.INTERRUPTED;
        enter();
        try {
            while (count == AxrbDescriptors.INTERRUPTED && isOpen()) count = AxrbDescriptors.readSome(fd, part, 0, part.length);
        } finally {
            leave(count > 0);
        }
        if (count > 0) to.put(part, 0, count);
        return count;
    }

    @Override
    public int write(ByteBuffer from) throws IOException {
        check(false);
        int all = 0;
        enter();
        try {
            while (from.hasRemaining() && isOpen()) {
                final byte[] part = new byte[Math.min(from.remaining(), AT_ONCE)];
                from.duplicate().get(part);
                final int count = AxrbDescriptors.writeSome(fd, part, 0, part.length);
                if (count == AxrbDescriptors.INTERRUPTED) continue;
                from.position(from.position() + count);
                all += count;
                if (count < part.length) break;
            }
        } finally {
            leave(all > 0);
        }
        return all;
    }

    @Override
    public long read(ByteBuffer[] to, int offset, int length) throws IOException {
        Objects.checkFromIndexSize(offset, length, to.length);
        check(true);
        // More would wait for what may never come.
        for (int i = offset; i < offset + length; i++) if (to[i].hasRemaining()) return read(to[i]);
        return 0;
    }

    @Override
    public long write(ByteBuffer[] from, int offset, int length) throws IOException {
        Objects.checkFromIndexSize(offset, length, from.length);
        check(false);
        long all = 0;
        for (int i = offset; i < offset + length; i++) {
            all += write(from[i]);
            if (from[i].hasRemaining()) break;
        }
        return all;
    }

    @Override
    public long size() throws IOException {
        if (!isOpen()) throw new ClosedChannelException();
        return 0;
    }

    @Override
    public void force(boolean metaData) {}

    @Override
    protected void implCloseChannel() throws IOException {
        boolean interrupted = false;
        synchronized (lock) {
            // More than once: one that is just about to wait does not notice.
            while (inside > 0 && fd.valid()) {
                AxrbDescriptors.wake(fd);
                try {
                    lock.wait(50);
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
        }
        if (interrupted) Thread.currentThread().interrupt();
        stream.close();
    }

    private IOException noFile() {
        return isOpen() ? new IOException("Illegal seek") : new ClosedChannelException();
    }

    @Override
    public long position() throws IOException {
        throw noFile();
    }

    @Override
    public FileChannel position(long position) throws IOException {
        throw noFile();
    }

    @Override
    public FileChannel truncate(long size) throws IOException {
        throw noFile();
    }

    @Override
    public long transferTo(long position, long count, WritableByteChannel to) throws IOException {
        throw noFile();
    }

    @Override
    public long transferFrom(ReadableByteChannel from, long position, long count) throws IOException {
        throw noFile();
    }

    @Override
    public int read(ByteBuffer to, long position) throws IOException {
        throw noFile();
    }

    @Override
    public int write(ByteBuffer from, long position) throws IOException {
        throw noFile();
    }

    @Override
    public MappedByteBuffer map(MapMode mode, long position, long size) throws IOException {
        throw noFile();
    }

    @Override
    public FileLock lock(long position, long size, boolean shared) throws IOException {
        throw noFile();
    }

    @Override
    public FileLock tryLock(long position, long size, boolean shared) throws IOException {
        throw noFile();
    }
}
