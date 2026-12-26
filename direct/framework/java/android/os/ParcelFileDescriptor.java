package android.os;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileNotFoundException;
import java.io.IOException;

public class ParcelFileDescriptor implements java.io.Closeable {
    public static final int MODE_READ_ONLY = 0x10000000;
    public static final int MODE_WRITE_ONLY = 0x20000000;
    public static final int MODE_READ_WRITE = 0x30000000;
    public static final int MODE_CREATE = 0x08000000;
    public static final int MODE_TRUNCATE = 0x04000000;
    public static final int MODE_APPEND = 0x02000000;

    private final FileDescriptor mFd;
    private volatile boolean mClosed;

    public ParcelFileDescriptor(FileDescriptor fd) {
        mFd = fd;
    }

    public static ParcelFileDescriptor adoptFd(int fd) {
        FileDescriptor d = new FileDescriptor();
        com.axrb.runtime.FileDescriptors.set(d, fd);
        return new ParcelFileDescriptor(d);
    }

    public static ParcelFileDescriptor open(File file, int mode) throws FileNotFoundException {
        int fd = nativeOpen(file.getPath(), mode);
        if (fd < 0) throw new FileNotFoundException(file.getPath() + ": open failed (errno " + -fd + ")");
        return adoptFd(fd);
    }

    public static int parseMode(String mode) {
        switch (mode) {
            case "r":
                return MODE_READ_ONLY;
            case "w":
            case "wt":
                return MODE_WRITE_ONLY | MODE_CREATE | MODE_TRUNCATE;
            case "wa":
                return MODE_WRITE_ONLY | MODE_CREATE | MODE_APPEND;
            case "rw":
                return MODE_READ_WRITE | MODE_CREATE;
            case "rwt":
                return MODE_READ_WRITE | MODE_CREATE | MODE_TRUNCATE;
            default:
                throw new IllegalArgumentException("Bad mode '" + mode + "'");
        }
    }

    public static ParcelFileDescriptor fromFd(int fd) throws IOException {
        return adoptFd(duplicate(fd));
    }

    public static ParcelFileDescriptor dup(FileDescriptor orig) throws IOException {
        com.axrb.runtime.FileDescriptors.sync(orig);
        return adoptFd(duplicate(com.axrb.runtime.FileDescriptors.get(orig)));
    }

    public ParcelFileDescriptor dup() throws IOException {
        return dup(mFd);
    }

    private static int duplicate(int fd) throws IOException {
        final long copy = com.axrb.runtime.OsHost.call(23, (long) fd);
        if (copy < 0) throw new IOException("dup failed (errno " + -copy + ")");
        return (int) copy;
    }

    /** The end to read from and the end to write to. */
    public static ParcelFileDescriptor[] createPipe() throws IOException {
        try {
            final FileDescriptor[] ends = android.system.Os.pipe();
            return new ParcelFileDescriptor[] {new ParcelFileDescriptor(ends[0]), new ParcelFileDescriptor(ends[1])};
        } catch (android.system.ErrnoException e) {
            throw e.rethrowAsIOException();
        }
    }

    public static ParcelFileDescriptor[] createReliablePipe() throws IOException {
        return createPipe();
    }

    public boolean canDetectErrors() {
        return false;
    }

    public void checkError() throws IOException {}

    public void closeWithError(String msg) throws IOException {
        close();
    }

    public FileDescriptor getFileDescriptor() {
        return mFd;
    }

    public int getFd() {
        if (mClosed) throw new IllegalStateException("Already closed");
        com.axrb.runtime.FileDescriptors.sync(mFd);
        return com.axrb.runtime.FileDescriptors.get(mFd);
    }

    public int detachFd() {
        if (mClosed) throw new IllegalStateException("Already closed");
        final int fd = com.axrb.runtime.FileDescriptors.release(mFd);
        mClosed = true;
        return fd;
    }

    /** -1 if it is not a file. */
    public long getStatSize() {
        try {
            final int mode = android.system.Os.fstat(mFd).st_mode;
            if (!android.system.OsConstants.S_ISREG(mode) && !android.system.OsConstants.S_ISLNK(mode)) return -1;
        } catch (android.system.ErrnoException e) {
            return -1;
        }
        return nativeStatSize(com.axrb.runtime.FileDescriptors.get(mFd));
    }

    public void close() throws IOException {
        release();
    }

    private void release() {
        if (mClosed) return;
        mClosed = true;
        final int fd = com.axrb.runtime.FileDescriptors.release(mFd);
        if (fd >= 0) nativeClose(fd);
    }

    /** Android closes one that was dropped, too. */
    @Override
    protected void finalize() throws Throwable {
        try {
            release();
        } finally {
            super.finalize();
        }
    }

    public String toString() {
        return "{ParcelFileDescriptor: " + mFd + "}";
    }

    /** Reads the descriptor and closes the ParcelFileDescriptor when the stream is closed. */
    public static class AutoCloseInputStream extends java.io.FileInputStream {
        private final ParcelFileDescriptor mPfd;

        public AutoCloseInputStream(ParcelFileDescriptor pfd) {
            super(pfd.getFileDescriptor());
            mPfd = pfd;
        }

        // The JDK reads files; a pipe or socket is the system-call layer's.
        @Override
        public int read() throws IOException {
            if (com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd)) return super.read();
            final byte[] one = new byte[1];
            return read(one, 0, 1) == 1 ? one[0] & 0xff : -1;
        }

        @Override
        public int read(byte[] b) throws IOException {
            return read(b, 0, b.length);
        }

        @Override
        public byte[] readNBytes(int len) throws IOException {
            if (com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd)) return super.readNBytes(len);
            final java.io.ByteArrayOutputStream all = new java.io.ByteArrayOutputStream();
            final byte[] part = new byte[8192];
            for (int count; len > 0 && (count = read(part, 0, Math.min(len, part.length))) > 0; len -= count) all.write(part, 0, count);
            return all.toByteArray();
        }

        @Override
        public byte[] readAllBytes() throws IOException {
            return com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd) ? super.readAllBytes() : readNBytes(Integer.MAX_VALUE);
        }

        @Override
        public long transferTo(java.io.OutputStream out) throws IOException {
            if (com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd)) return super.transferTo(out);
            final byte[] all = readAllBytes();
            out.write(all);
            return all.length;
        }

        @Override
        public long skip(long n) throws IOException {
            if (com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd)) return super.skip(n);
            return readNBytes((int) Math.min(n, Integer.MAX_VALUE)).length;
        }

        @Override
        public int available() throws IOException {
            if (com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd)) return super.available();
            final byte[] count = new byte[4];
            final long result = com.axrb.runtime.OsHost.call(29, (long) com.axrb.runtime.FileDescriptors.get(mPfd.mFd), (long) android.system.OsConstants.FIONREAD, count);
            return result < 0 ? 0 : java.nio.ByteBuffer.wrap(count).order(java.nio.ByteOrder.LITTLE_ENDIAN).getInt();
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            if (com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd)) return super.read(b, off, len);
            if (len == 0) return 0;
            try {
                final int count = android.system.Os.read(mPfd.mFd, b, off, len);
                return count == 0 ? -1 : count;
            } catch (android.system.ErrnoException e) {
                throw e.rethrowAsIOException();
            }
        }

        @Override
        public void close() throws IOException {
            // The descriptor is closed (and cleared) once, by its owner.
            try {
                mPfd.close();
            } finally {
                super.close();
            }
        }
    }

    /** Writes the descriptor and closes the ParcelFileDescriptor when the stream is closed. */
    public static class AutoCloseOutputStream extends java.io.FileOutputStream {
        private final ParcelFileDescriptor mPfd;

        public AutoCloseOutputStream(ParcelFileDescriptor pfd) {
            super(pfd.getFileDescriptor());
            mPfd = pfd;
        }

        @Override
        public void write(int b) throws IOException {
            write(new byte[] {(byte) b}, 0, 1);
        }

        @Override
        public void write(byte[] b) throws IOException {
            write(b, 0, b.length);
        }

        @Override
        public void write(byte[] b, int off, int len) throws IOException {
            if (com.axrb.runtime.FileDescriptors.isFile(mPfd.mFd)) {
                super.write(b, off, len);
                return;
            }
            try {
                while (len > 0) {
                    final int count = android.system.Os.write(mPfd.mFd, b, off, len);
                    off += count;
                    len -= count;
                }
            } catch (android.system.ErrnoException e) {
                throw e.rethrowAsIOException();
            }
        }

        @Override
        public void close() throws IOException {
            try {
                mPfd.close();
            } finally {
                super.close();
            }
        }
    }

    static native int nativeOpen(String path, int mode);

    static native long nativeStatSize(int fd);

    static native void nativeClose(int fd);
}
