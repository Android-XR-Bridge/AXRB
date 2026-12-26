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

/** The channel of a stream whose descriptor is no file (AxrbDescriptors). It reads or writes on; there are no positions. */
final class AxrbChannel extends FileChannel {
    private static final int AT_ONCE = 1 << 16;

    private final FileDescriptor fd;
    private final boolean readable;
    private final Closeable stream;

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

    @Override
    public int read(ByteBuffer to) throws IOException {
        check(true);
        final byte[] part = new byte[Math.min(to.remaining(), AT_ONCE)];
        final int count = AxrbDescriptors.read(fd, part, 0, part.length);
        if (count > 0) to.put(part, 0, count);
        return count;
    }

    @Override
    public int write(ByteBuffer from) throws IOException {
        check(false);
        int all = 0;
        while (from.hasRemaining()) {
            final byte[] part = new byte[Math.min(from.remaining(), AT_ONCE)];
            from.duplicate().get(part);
            final int count = AxrbDescriptors.writeSome(fd, part, 0, part.length);
            from.position(from.position() + count);
            all += count;
            if (count < part.length) break;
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
