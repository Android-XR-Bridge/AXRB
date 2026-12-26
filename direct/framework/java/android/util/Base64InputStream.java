package android.util;

import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;

/** Decodes the Base64 text of another stream while it is read. */
public class Base64InputStream extends FilterInputStream {
    private static final int BLOCK = 2048;

    private final Base64.Coder mCoder;
    private final byte[] mInput = new byte[BLOCK];
    private final byte[] mOutput;
    private int mStart;
    private int mEnd;
    private boolean mAtEnd;

    public Base64InputStream(InputStream in, int flags) {
        this(in, flags, false);
    }

    /** Not part of the public API: with `encode` it makes Base64 of what it reads. */
    public Base64InputStream(InputStream in, int flags, boolean encode) {
        super(in);
        mCoder = encode ? new Base64.Encoder(flags) : new Base64.Decoder(flags);
        mOutput = new byte[mCoder.most(BLOCK)];
    }

    @Override
    public boolean markSupported() {
        return false;
    }

    @Override
    public void mark(int readlimit) {
        throw new UnsupportedOperationException();
    }

    @Override
    public void reset() {
        throw new UnsupportedOperationException();
    }

    @Override
    public int available() {
        return mEnd - mStart;
    }

    @Override
    public long skip(long n) throws IOException {
        if (!fill()) return 0;
        final int skipped = (int) Math.max(0, Math.min(n, mEnd - mStart));
        mStart += skipped;
        return skipped;
    }

    @Override
    public int read() throws IOException {
        return fill() ? mOutput[mStart++] & 0xff : -1;
    }

    @Override
    public int read(byte[] b, int off, int len) throws IOException {
        if (!fill()) return -1;
        final int n = Math.min(len, mEnd - mStart);
        System.arraycopy(mOutput, mStart, b, off, n);
        mStart += n;
        return n;
    }

    /** False at the end. A block without a whole group of text is followed by the next one. */
    private boolean fill() throws IOException {
        while (mStart == mEnd) {
            if (mAtEnd) return false;
            final int n = in.read(mInput);
            mAtEnd = n < 0;
            mStart = mEnd = 0;
            mEnd = mCoder.process(mInput, 0, Math.max(n, 0), mOutput, mAtEnd);
        }
        return true;
    }
}
