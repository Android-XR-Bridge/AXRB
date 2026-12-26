package android.content.res;

import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.ReadableByteChannel;
import java.nio.channels.WritableByteChannel;

public class AssetFileDescriptor implements java.io.Closeable {
    public static final long UNKNOWN_LENGTH = -1;

    private final ParcelFileDescriptor mFd;
    private final long mStartOffset;
    private final long mLength;

    public AssetFileDescriptor(ParcelFileDescriptor fd, long startOffset, long length) {
        if (fd == null) throw new IllegalArgumentException("fd must not be null");
        if (length < 0 && startOffset != 0) throw new IllegalArgumentException("startOffset must be 0 when using UNKNOWN_LENGTH");
        mFd = fd;
        mStartOffset = startOffset;
        mLength = length;
    }

    public ParcelFileDescriptor getParcelFileDescriptor() {
        return mFd;
    }

    public FileDescriptor getFileDescriptor() {
        return mFd.getFileDescriptor();
    }

    public long getStartOffset() {
        return mStartOffset;
    }

    public long getLength() {
        return mLength >= 0 ? mLength : mFd.getStatSize();
    }

    public long getDeclaredLength() {
        return mLength;
    }

    public void close() throws IOException {
        mFd.close();
    }

    public FileInputStream createInputStream() throws IOException {
        return mLength < 0 ? new ParcelFileDescriptor.AutoCloseInputStream(mFd) : new AutoCloseInputStream(this);
    }

    public FileOutputStream createOutputStream() throws IOException {
        return mLength < 0 ? new ParcelFileDescriptor.AutoCloseOutputStream(mFd) : new AutoCloseOutputStream(this);
    }

    public String toString() {
        return "{AssetFileDescriptor: " + mFd + " start=" + mStartOffset + " len=" + mLength + "}";
    }

    /** Reads the descriptor's part of the file. Its position is its own: the file's stays where it is. */
    public static class AutoCloseInputStream extends ParcelFileDescriptor.AutoCloseInputStream {
        private static final int AT_ONCE = 1 << 16;

        private final boolean mPipe;  // or a socket, which can only be read on
        private final long mStart;
        private final long mSize;  // -1: a pipe to its end
        private long mOffset;
        private Part mChannel;
        // For what InputStream does with read(). FileInputStream's own methods take the whole file.
        private final InputStream mPlain = new InputStream() {
            @Override
            public int read() throws IOException {
                return AutoCloseInputStream.this.read();
            }

            @Override
            public int read(byte[] b, int off, int len) throws IOException {
                return AutoCloseInputStream.this.read(b, off, len);
            }
        };

        public AutoCloseInputStream(AssetFileDescriptor fd) throws IOException {
            super(fd.getParcelFileDescriptor());
            try {
                final int mode = Os.fstat(fd.getFileDescriptor()).st_mode;
                mPipe = OsConstants.S_ISFIFO(mode) || OsConstants.S_ISSOCK(mode);
            } catch (ErrnoException e) {
                throw e.rethrowAsIOException();
            }
            mStart = fd.getStartOffset();
            mSize = fd.getLength();
            if (mPipe) {
                final byte[] part = new byte[(int) Math.min(mStart, 8192)];
                long left = mStart;
                for (int count; left > 0 && (count = super.read(part, 0, (int) Math.min(left, part.length))) > 0;) left -= count;
            }
        }

        @Override
        public int available() throws IOException {
            return mSize < 0 ? super.available() : (int) Math.max(0, Math.min(mSize - mOffset, Integer.MAX_VALUE));
        }

        @Override
        public int read() throws IOException {
            final byte[] one = new byte[1];
            return read(one, 0, 1) == 1 ? one[0] & 0xff : -1;
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            java.util.Objects.checkFromIndexSize(off, len, b.length);
            if (mSize >= 0) {
                if (mOffset >= mSize) return -1;
                len = (int) Math.min(len, mSize - mOffset);
            }
            if (len == 0) return 0;
            final int count = mPipe ? super.read(b, off, len) : readFile(b, off, len);
            if (count > 0) mOffset += count;
            return count;
        }

        private int readFile(byte[] b, int off, int len) throws IOException {
            int done = 0;
            try {
                while (done < len) {
                    final int count = Os.pread(getFD(), b, off + done, Math.min(len - done, AT_ONCE), mStart + mOffset + done);
                    if (count <= 0) break;
                    done += count;
                }
            } catch (ErrnoException e) {
                throw e.rethrowAsIOException();
            }
            return done > 0 ? done : -1;
        }

        @Override
        public byte[] readNBytes(int len) throws IOException {
            return mPlain.readNBytes(len);
        }

        @Override
        public byte[] readAllBytes() throws IOException {
            return mPlain.readAllBytes();
        }

        @Override
        public long transferTo(OutputStream out) throws IOException {
            return mPlain.transferTo(out);
        }

        /** -1 at the end, as on Android. */
        @Override
        public long skip(long n) throws IOException {
            if (mSize >= 0) {
                if (mOffset >= mSize) return -1;
                n = Math.min(n, mSize - mOffset);
            }
            if (mPipe) return mPlain.skip(n);
            n = Math.max(n, -mOffset);
            mOffset += n;
            return n;
        }

        @Override
        public synchronized void reset() throws IOException {
            if (mSize < 0) super.reset();  // else nothing happens, as on Android
        }

        @Override
        public FileChannel getChannel() {
            if (mPipe) return super.getChannel();
            synchronized (this) {
                if (mChannel == null) mChannel = new Part(super.getChannel());
                return mChannel;
            }
        }

        /** Its positions are the file's, its size is the part's, as on Android. The stream and the channel move together. */
        private final class Part extends FileChannel {
            private final FileChannel mFile;

            Part(FileChannel file) {
                mFile = file;
            }

            @Override
            public int read(ByteBuffer to) throws IOException {
                final int count = read(to, position());
                if (count > 0) mOffset += count;
                return count;
            }

            @Override
            public long read(ByteBuffer[] to, int offset, int length) throws IOException {
                java.util.Objects.checkFromIndexSize(offset, length, to.length);
                long all = 0;
                for (int i = offset; i < offset + length; i++) {
                    while (to[i].hasRemaining()) {
                        final int count = read(to[i]);
                        if (count <= 0) return all > 0 ? all : count;
                        all += count;
                    }
                }
                return all;
            }

            @Override
            public int read(ByteBuffer to, long position) throws IOException {
                final long left = left(position);
                if (left <= 0) return -1;
                final int limit = to.limit();
                if (to.remaining() > left) to.limit(to.position() + (int) left);
                try {
                    return mFile.read(to, position);
                } finally {
                    to.limit(limit);
                }
            }

            private long left(long position) {
                return mSize - (position - mStart);
            }

            @Override
            public long position() {
                return mStart + mOffset;
            }

            @Override
            public FileChannel position(long position) {
                if (position < 0) throw new IllegalArgumentException();
                mOffset = position - mStart;
                return this;
            }

            @Override
            public long size() {
                return mSize;
            }

            @Override
            public long transferTo(long position, long count, WritableByteChannel to) throws IOException {
                final long left = left(position);
                return left <= 0 ? 0 : mFile.transferTo(position, Math.min(count, left), to);
            }

            @Override
            public MappedByteBuffer map(MapMode mode, long position, long size) throws IOException {
                final long left = left(position);
                if (left < 0) throw new IOException("Cannot map to buffer because position exceed current file size.");
                return mFile.map(mode, position, Math.min(size, left));
            }

            @Override
            protected void implCloseChannel() throws IOException {
                mFile.close();
            }

            private UnsupportedOperationException no() {
                return new UnsupportedOperationException("This Method is not supported in AutoCloseInputStream FileChannel.");
            }

            @Override
            public int write(ByteBuffer from) {
                throw no();
            }

            @Override
            public long write(ByteBuffer[] from, int offset, int length) {
                throw no();
            }

            @Override
            public int write(ByteBuffer from, long position) {
                throw no();
            }

            @Override
            public long transferFrom(ReadableByteChannel from, long position, long count) {
                throw no();
            }

            @Override
            public FileChannel truncate(long size) {
                throw no();
            }

            @Override
            public void force(boolean metaData) {
                throw no();
            }

            @Override
            public FileLock lock(long position, long size, boolean shared) {
                throw no();
            }

            @Override
            public FileLock tryLock(long position, long size, boolean shared) {
                throw no();
            }
        }
    }

    /** Writes the descriptor's part of the file. What does not fit into it is left out, as on Android. */
    public static class AutoCloseOutputStream extends ParcelFileDescriptor.AutoCloseOutputStream {
        private long mRemaining;  // -1: no limit

        public AutoCloseOutputStream(AssetFileDescriptor fd) throws IOException {
            super(fd.getParcelFileDescriptor());
            try {
                Os.lseek(fd.getFileDescriptor(), fd.getStartOffset(), OsConstants.SEEK_SET);
            } catch (ErrnoException e) {
                throw new IOException("Unable to seek", e);
            }
            mRemaining = fd.getLength();
        }

        @Override
        public void write(byte[] b, int off, int len) throws IOException {
            java.util.Objects.checkFromIndexSize(off, len, b.length);
            if (mRemaining >= 0) len = (int) Math.min(len, mRemaining);
            super.write(b, off, len);
            if (mRemaining > 0) mRemaining -= len;
        }
    }
}
