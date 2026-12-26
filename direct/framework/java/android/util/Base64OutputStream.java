package android.util;

import java.io.FilterOutputStream;
import java.io.IOException;
import java.io.OutputStream;

/** Writes the Base64 text of what it is given to another stream. The last group follows with close(). */
public class Base64OutputStream extends FilterOutputStream {
    private static final byte[] NOTHING = new byte[0];

    private final Base64.Coder mCoder;
    private final boolean mLeaveOpen;
    private final byte[] mSingle = new byte[1024];  // from write(int)
    private int mSingles;
    private byte[] mOutput = NOTHING;

    public Base64OutputStream(OutputStream out, int flags) {
        this(out, flags, true);
    }

    /** Not part of the public API: without `encode` it is given Base64 and writes what that stands for. */
    public Base64OutputStream(OutputStream out, int flags, boolean encode) {
        super(out);
        mCoder = encode ? new Base64.Encoder(flags) : new Base64.Decoder(flags);
        mLeaveOpen = (flags & Base64.NO_CLOSE) != 0;
    }

    @Override
    public void write(int b) throws IOException {
        if (mSingles == mSingle.length) writeSingles();
        mSingle[mSingles++] = (byte) b;
    }

    @Override
    public void write(byte[] b, int off, int len) throws IOException {
        if (len <= 0) return;
        writeSingles();
        process(b, off, len, false);
    }

    @Override
    public void close() throws IOException {
        IOException failed = null;
        try {
            writeSingles();
            process(NOTHING, 0, 0, true);
        } catch (IOException e) {
            failed = e;
        }
        try {
            if (mLeaveOpen) out.flush();
            else out.close();
        } catch (IOException e) {
            if (failed == null) failed = e;
            else failed.addSuppressed(e);
        }
        if (failed != null) throw failed;
    }

    private void writeSingles() throws IOException {
        final int n = mSingles;
        mSingles = 0;
        if (n > 0) process(mSingle, 0, n, false);
    }

    private void process(byte[] b, int off, int len, boolean last) throws IOException {
        if (mOutput.length < mCoder.most(len)) mOutput = new byte[mCoder.most(len)];
        out.write(mOutput, 0, mCoder.process(b, off, len, mOutput, last));
    }
}
