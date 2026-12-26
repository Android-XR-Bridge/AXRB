package axrb.test.descriptors;

import static axrb.test.descriptors.Appending.same;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.Arrays;
import java.util.Random;

/** FileInputStream and FileOutputStream on descriptors that are no files. All of this holds on Android 16. */
final class Pipes {
    private Pipes() {}

    private static void fails(String reason, int errno, Appending.Call call) throws Exception {
        try {
            call.run();
        } catch (IOException e) {
            if (!String.valueOf(e.getMessage()).contains(reason)) throw new AssertionError("wanted " + reason, e);
            if (errno != 0) same(((ErrnoException) e.getCause()).errno, errno);
            return;
        }
        throw new AssertionError("no error " + reason);
    }

    private static String read(FileInputStream in, int most) throws IOException {
        final byte[] b = new byte[most];
        final int count = in.read(b);
        return count < 0 ? "end" : new String(b, 0, count);
    }

    /** Writes to `to` arrive at `from`. */
    static void both(FileDescriptor from, FileDescriptor to) throws Exception {
        final FileInputStream in = new FileInputStream(from);
        final FileOutputStream out = new FileOutputStream(to);
        same(in.available(), 0);
        out.write('0');
        out.write("123".getBytes());
        out.write("__456789__".getBytes(), 2, 6);
        out.write(new byte[0]);
        same(in.available(), 10);
        same(in.read(), (int) '0');
        final byte[] b = new byte[5];
        same(in.read(b, 1, 3), 3);
        same(Arrays.toString(b), "[0, 49, 50, 51, 0]");
        same(in.skip(2), 2L);
        same(in.skip(0), 0L);
        same(in.skip(-1), 0L);
        same(in.read(new byte[0]), 0);
        same(new String(in.readNBytes(3)), "678");
        same(in.available() > 0, true);
        same(read(in, 20), "9");
        out.write(200);
        same(in.read(), 200);
        same(in.getFD(), from);

        final FileChannel source = in.getChannel(), sink = out.getChannel();
        same(source == in.getChannel(), true);
        same(sink.write(ByteBuffer.wrap("abcdef".getBytes(), 1, 4)), 4);
        same(sink.write(new ByteBuffer[] {ByteBuffer.wrap("g".getBytes()), ByteBuffer.allocateDirect(2).put(0, (byte) 'h').put(1, (byte) 'i')}), 3L);
        final ByteBuffer some = ByteBuffer.allocate(20);
        some.position(2);
        same(source.read(some), 7);
        same(some.position(), 9);
        same(new String(some.array(), 2, 7), "bcdeghi");
        same(source.size(), 0L);
        fails("Illegal seek", 0, source::position);
        fails("Illegal seek", 0, () -> source.read(ByteBuffer.allocate(1), 0));

        // Another stream goes on where the last one was, and a closed one does nothing.
        out.write("xyz".getBytes());
        in.close();
        same(source.isOpen(), false);
        fails("Stream Closed", 0, in::read);
        fails("Stream Closed", 0, () -> in.read(b));
        fails("Stream Closed", 0, in::available);
        fails("Stream Closed", 0, () -> in.skip(1));
        same(from.valid(), true);
        same(new FileInputStream(from).read(), (int) 'x');
        out.close();
        fails("Stream Closed", 0, () -> out.write(1));
        new FileOutputStream(to).write('!');
        same(read(new FileInputStream(from), 9), "yz!");
    }

    static void pipe(File file) throws Exception {
        final FileDescriptor[] ends = Os.pipe();
        both(ends[0], ends[1]);
        final FileDescriptor a = new FileDescriptor(), b = new FileDescriptor();
        Os.socketpair(OsConstants.AF_UNIX, OsConstants.SOCK_STREAM, 0, a, b);
        both(a, b);
        both(b, a);
        Os.close(a);
        same(new FileInputStream(b).read(), -1);
        fails("EPIPE", OsConstants.EPIPE, () -> new FileOutputStream(b).write(1));
        Os.close(b);

        // Between a pipe and a file, "0123456789".
        final FileInputStream in = new FileInputStream(ends[0]);
        final FileOutputStream out = new FileOutputStream(ends[1]);
        try (FileInputStream from = new FileInputStream(file)) {
            same(from.transferTo(out), 10L);
            same(from.getChannel().transferTo(2, 3, out.getChannel()), 3L);
        }
        same(read(in, 20), "0123456789234");
        out.write("abc".getBytes());

        // The end.
        Os.close(ends[1]);
        same(ends[1].valid(), false);
        final File copy = new File(file.getPath() + "-copy");
        try (FileOutputStream to = new FileOutputStream(copy)) {
            same(in.transferTo(to), 3L);
        }
        same(Appending.text(copy), "abc");
        copy.delete();
        same(in.read(), -1);
        same(in.read(new byte[3]), -1);
        same(in.available(), 0);
        same(in.skip(5), 0L);
        same(in.readAllBytes().length, 0);
        same(in.transferTo(new ByteArrayOutputStream()), 0L);
        same(in.getChannel().read(ByteBuffer.allocate(3)), -1);
        Os.close(ends[0]);
        fails("", 0, () -> new FileInputStream(ends[0]).read());

        // Nobody reads.
        final FileDescriptor[] lost = Os.pipe();
        Os.close(lost[0]);
        final FileOutputStream nowhere = new FileOutputStream(lost[1]);
        nowhere.write(new byte[0]);
        fails("EPIPE", OsConstants.EPIPE, () -> nowhere.write(1));
        fails("EPIPE", OsConstants.EPIPE, () -> nowhere.write(new byte[10]));
        Os.close(lost[1]);

        // The wrong end.
        final FileDescriptor[] wrong = Os.pipe();
        fails("EBADF", OsConstants.EBADF, () -> new FileOutputStream(wrong[0]).write(1));
        fails("EBADF", OsConstants.EBADF, () -> new FileInputStream(wrong[1]).read());

        // Text.
        try (FileWriter writer = new FileWriter(wrong[1])) {
            writer.write("\u00e4 text");
        }
        final char[] text = new char[20];
        same(new String(text, 0, new FileReader(wrong[0]).read(text)), "\u00e4 text");
        Os.close(wrong[0]);
        Os.close(wrong[1]);
    }

    /** Descriptors that do not wait. */
    static void notWaiting() throws Exception {
        final FileDescriptor[] ends = Os.pipe();
        for (FileDescriptor end : ends) Os.fcntlInt(end, OsConstants.F_SETFL, Os.fcntlInt(end, OsConstants.F_GETFL, 0) | OsConstants.O_NONBLOCK);
        final FileInputStream in = new FileInputStream(ends[0]);
        final FileOutputStream out = new FileOutputStream(ends[1]);
        same(in.read(), 0);
        same(in.read(new byte[4]), 0);
        same(in.getChannel().read(ByteBuffer.allocate(4)), 0);
        fails("EAGAIN", 0, () -> out.write(new byte[100000]));
        same(in.available(), 65536);
        same(out.getChannel().write(ByteBuffer.allocate(10)), 0);
        same(in.readNBytes(65530).length, 65530);
        Os.close(ends[0]);
        Os.close(ends[1]);
    }

    /** What the kernel makes up. */
    static void devices() throws Exception {
        final FileDescriptor process = Os.open("/proc/self/stat", OsConstants.O_RDONLY, 0);
        final FileInputStream in = new FileInputStream(process);
        same(in.read() > 0, true);
        same(in.skip(2), 2L);
        same(in.readAllBytes().length > 20, true);
        Os.close(process);
        final FileDescriptor nothing = Os.open("/dev/null", OsConstants.O_RDWR, 0);
        new FileOutputStream(nothing).write(new byte[9]);
        same(new FileInputStream(nothing).read(), -1);
        Os.close(nothing);
    }

    /** One thread writes, another reads, in any pieces. */
    static void through() throws Exception {
        final FileDescriptor[] ends = Os.pipe();
        final byte[] sent = new byte[3000000];
        new Random(69).nextBytes(sent);
        final Throwable[] wrong = new Throwable[1];
        final Thread writer = new Thread(() -> {
            try {
                final Random random = new Random(1);
                final FileOutputStream out = new FileOutputStream(ends[1]);
                for (int at = 0, count; at < sent.length; at += count) {
                    count = Math.min(sent.length - at, random.nextInt(8) == 0 ? 1 + random.nextInt(200000) : 1 + random.nextInt(9000));
                    if (count % 3 == 0) same(out.getChannel().write(ByteBuffer.wrap(sent, at, count)), count);
                    else if (count == 1) out.write(sent[at]);
                    else out.write(sent, at, count);
                }
                Os.close(ends[1]);
            } catch (Throwable e) {
                wrong[0] = e;
            }
        });
        writer.start();
        final Random random = new Random(2);
        final FileInputStream in = new FileInputStream(ends[0]);
        final ByteArrayOutputStream got = new ByteArrayOutputStream();
        while (got.size() < 2000000) {
            final byte[] b = new byte[1 + random.nextInt(100000)];
            final int count = random.nextBoolean() ? in.read(b) : in.getChannel().read(ByteBuffer.wrap(b));
            got.write(b, 0, count);
        }
        in.transferTo(got);
        writer.join();
        if (wrong[0] != null) throw new AssertionError(wrong[0]);
        same(Arrays.equals(got.toByteArray(), sent), true);
        Os.close(ends[0]);
    }

    /** A closed stream does nothing, though its descriptor is still open. */
    static void closed(File file) throws Exception {
        final FileDescriptor fd = Os.open(file.getPath(), OsConstants.O_RDWR, 0);
        final FileInputStream in = new FileInputStream(fd);
        final FileOutputStream out = new FileOutputStream(fd);
        same(in.read(), (int) '0');
        in.close();
        out.close();
        fails("Stream Closed", 0, in::read);
        fails("Stream Closed", 0, () -> in.read(new byte[2], 0, 2));
        fails("Stream Closed", 0, in::available);
        fails("Stream Closed", 0, () -> in.skip(1));
        fails("Stream Closed", 0, () -> out.write(1));
        fails("Stream Closed", 0, () -> out.write(new byte[2]));
        same(in.read(new byte[0]), 0);
        out.write(new byte[0]);
        same(new FileInputStream(fd).read(), (int) '1');
        Os.close(fd);
        same(Appending.text(file), "0123456789");
    }

    /** transferTo writes with the target's own write(). */
    static void counted(File file) throws Exception {
        final File copy = new File(file.getPath() + "-copy");
        final long[] count = {0};
        try (FileInputStream in = new FileInputStream(file); FileOutputStream out = new FileOutputStream(copy) {
            @Override
            public void write(byte[] b, int off, int len) throws IOException {
                count[0] += len;
                super.write(b, off, len);
            }
        }) {
            same(in.transferTo(out), 10L);
        }
        same(count[0], 10L);
        same(Appending.text(copy), "0123456789");
        copy.delete();
    }

    /** A stream made from the descriptor of another one, or of a RandomAccessFile, leaves the file open when it closes. */
    static void shared(File file) throws Exception {
        final RandomAccessFile all = new RandomAccessFile(file, "rw");
        final FileInputStream in = new FileInputStream(all.getFD());
        same(in.read(), (int) '0');
        in.close();
        fails("Stream Closed", 0, in::read);
        same(in.read(new byte[0]), 0);
        same(all.read(), (int) '1');
        final FileOutputStream out = new FileOutputStream(all.getFD());
        out.write('x');
        out.close();
        fails("Stream Closed", 0, () -> out.write(1));
        same(all.getFilePointer(), 3L);
        new FileInputStream(all.getFD()).getChannel().close();
        new FileOutputStream(all.getFD()).getChannel().close();
        same(all.read(), (int) '3');
        // Who opened the file closes it for all.
        final FileInputStream left = new FileInputStream(all.getFD());
        all.close();
        same(all.getFD().valid(), false);
        try {
            left.read();
            throw new AssertionError("reads a closed file");
        } catch (IOException e) {
            // as it should be
        }
        final FileInputStream first = new FileInputStream(file);
        final FileInputStream second = new FileInputStream(first.getFD());
        second.close();
        same(first.read(), (int) '0');
        first.close();
        final FileOutputStream one = new FileOutputStream(file, true);
        try (FileOutputStream other = new FileOutputStream(one.getFD())) {
            other.write('a');
        }
        one.write('b');
        one.close();
        same(Appending.text(file), "01x3456789ab");
    }
}
