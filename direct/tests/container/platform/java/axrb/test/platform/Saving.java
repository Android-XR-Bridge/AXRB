package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.util.AtomicFile;
import android.util.Base64;
import android.util.Base64DataException;
import android.util.Base64InputStream;
import android.util.Base64OutputStream;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;
import java.util.Random;

/** Classes that an app writes its data with: AtomicFile and the streams for Base64. */
final class Saving {
    private Saving() {}

    static void atomicFile(Context context) throws Exception {
        final File dir = new File(context.getFilesDir(), "saving"), base = new File(dir, "deeper/state"), next = new File(base + ".new"), backup = new File(base + ".bak");
        Renames.delete(dir);
        final AtomicFile file = new AtomicFile(base);
        same(file.getBaseFile(), base);
        fails(FileNotFoundException.class, file::openRead);
        same(file.getLastModifiedTime(), 0L);
        for (int i = 1; i <= 3; i++) {  // the first time without the folder
            final FileOutputStream out = file.startWrite();
            out.write(("state " + i).getBytes("UTF-8"));
            if (i > 1) same(Renames.read(base), "state " + (i - 1));  // not touched before the end
            file.finishWrite(out);
            same(new String(file.readFully(), "UTF-8"), "state " + i);
            same(next.exists(), false);
        }
        same(Math.abs(System.currentTimeMillis() - file.getLastModifiedTime()) < 60_000, true);

        // A write that fails, and one that the end of the app cuts off.
        FileOutputStream out = file.startWrite();
        out.write(1);
        file.failWrite(out);
        same(Renames.read(base) + next.exists(), "state 3false");
        out = file.startWrite();
        out.write(1);
        out.close();
        same(next.exists(), true);
        same(new String(file.readFully(), "UTF-8") + next.exists(), "state 3false");
        file.finishWrite(null);
        file.failWrite(null);

        // The old content, from before Android 11: it counts more than the file.
        Renames.write(backup, "old state");
        same(new String(file.readFully(), "UTF-8") + backup.exists(), "old statefalse");
        // More than one buffer, and nothing at all.
        final byte[] much = new byte[300_000];
        new Random(1).nextBytes(much);
        for (byte[] content : new byte[][] {much, new byte[0]}) {
            out = file.startWrite();
            out.write(content);
            file.finishWrite(out);
            same(Arrays.equals(file.readFully(), content), true);
        }
        file.delete();
        same(base.getParentFile().list().length, 0);
        // The path of the folder is taken by a file.
        Renames.write(base, "x");
        fails(IOException.class, () -> new AtomicFile(new File(base, "below")).startWrite());
        Renames.delete(dir);
    }

    static void base64() throws Exception {
        final Random random = new Random(2);
        for (int length : new int[] {0, 1, 2, 3, 56, 57, 58, 1023, 1024, 1025, 5000}) {
            final byte[] bytes = new byte[length];
            random.nextBytes(bytes);
            for (int flags : new int[] {Base64.DEFAULT, Base64.NO_WRAP, Base64.NO_PADDING, Base64.URL_SAFE | Base64.CRLF}) {
                final ByteArrayOutputStream text = new ByteArrayOutputStream();
                try (OutputStream out = new Base64OutputStream(text, flags)) {
                    out.write(bytes, 0, length / 2);
                    for (int i = length / 2; i < length; i++) out.write(bytes[i]);
                }
                // A stream does not end the last line after a complete group of three bytes.
                same(text.toString("UTF-8").trim(), Base64.encodeToString(bytes, flags).trim());
                final Base64InputStream in = new Base64InputStream(new ByteArrayInputStream(text.toByteArray()), flags);
                final ByteArrayOutputStream back = new ByteArrayOutputStream();
                final byte[] part = new byte[777];
                for (int n = in.read(part); n >= 0; n = in.read(part)) back.write(part, 0, n);
                same(Arrays.equals(back.toByteArray(), bytes), true);
            }
        }
        final boolean[] closed = {false};
        final OutputStream target = new ByteArrayOutputStream() {
            @Override
            public void close() {
                closed[0] = true;
            }
        };
        new Base64OutputStream(target, Base64.NO_CLOSE).close();
        same(closed[0], false);
        new Base64OutputStream(target, Base64.DEFAULT).close();
        same(closed[0], true);
        final InputStream broken = new Base64InputStream(new ByteArrayInputStream("QUJ=Q".getBytes("UTF-8")), Base64.DEFAULT);
        fails(Base64DataException.class, broken::read);
        // What is not of the alphabet is left out, and a part of the padding is a mistake.
        same(new String(Base64.decode("QU.JD\u0000,RE U=", Base64.DEFAULT), "UTF-8"), "ABCDE");
        fails(IllegalArgumentException.class, () -> Base64.decode("QQ=", Base64.DEFAULT));
        fails(IllegalArgumentException.class, () -> Base64.decode("QUJDR", Base64.DEFAULT));
    }
}
