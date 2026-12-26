package axrb.test.descriptors;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.Arrays;
import java.util.Random;

/** Descriptors with O_APPEND: whatever writes to one writes at the end of the file. All of this holds on Android 16. */
final class Appending {
    interface Call {
        void run() throws Exception;
    }

    private Appending() {}

    static void same(Object got, Object want) {
        if (!want.equals(got)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    private static void fails(int errno, Call call) throws Exception {
        try {
            call.run();
        } catch (ErrnoException e) {
            same(e.errno, errno);
            return;
        }
        throw new AssertionError("no error " + errno);
    }

    static byte[] content(File file) throws IOException {
        try (InputStream in = new FileInputStream(file)) {
            return in.readAllBytes();
        }
    }

    static String text(File file) throws IOException {
        return new String(content(file));
    }

    private static void write(File file, String text, boolean append) throws IOException {
        try (FileOutputStream out = new FileOutputStream(file, append)) {
            out.write(text.getBytes());
        }
    }

    private static long position(FileDescriptor fd) throws ErrnoException {
        return Os.lseek(fd, 0, OsConstants.SEEK_CUR);
    }

    private static int appending(FileDescriptor fd, boolean on) throws ErrnoException {
        final int flags = Os.fcntlInt(fd, OsConstants.F_GETFL, 0);
        return Os.fcntlInt(fd, OsConstants.F_SETFL, on ? flags | OsConstants.O_APPEND : flags & ~OsConstants.O_APPEND);
    }

    /** `fd` appends to `file`, which holds "0123456789", and was not used yet. */
    static void appends(File file, FileDescriptor fd) throws Exception {
        final FileOutputStream one = new FileOutputStream(fd), two = new FileOutputStream(fd);
        one.write('a');
        same(text(file), "0123456789a");
        same(position(fd), 11L);
        two.write("bc".getBytes());
        same(position(fd), 13L);
        same(Os.write(fd, "d".getBytes(), 0, 1), 1);
        same(position(fd), 14L);
        one.write("e".getBytes());
        same(position(fd), 15L);
        write(file, "XYZ", true);  // somebody else
        two.write("f".getBytes());
        same(position(fd), 19L);
        write(file, "+", true);
        same(Os.write(fd, "g".getBytes(), 0, 1), 1);
        same(position(fd), 21L);
        one.write('h');
        same(text(file), "0123456789abcdeXYZf+gh");
        same(position(fd), 22L);

        // Neither the position nor an offset changes that.
        Os.ftruncate(fd, 3);
        same(position(fd), 22L);
        one.write("i".getBytes());
        same(position(fd), 4L);
        same(Os.lseek(fd, 1, OsConstants.SEEK_SET), 1L);
        two.write("j".getBytes());
        same(position(fd), 5L);
        same(Os.lseek(fd, 1, OsConstants.SEEK_SET), 1L);
        same(Os.write(fd, new byte[0], 0, 0), 0);
        same(position(fd), 1L);
        same(Os.pwrite(fd, "kl".getBytes(), 0, 2, 0), 2);
        same(position(fd), 1L);
        same(text(file), "012ijkl");
        same(Os.writev(fd, new Object[] {"m".getBytes(), "n".getBytes()}, new int[] {0, 0}, new int[] {1, 1}), 2);
        same(position(fd), 9L);
        final File other = new File(file.getPath() + "-other");
        write(other, "opqrst", false);
        final FileDescriptor in = Os.open(other.getPath(), OsConstants.O_RDONLY, 0);
        fails(OsConstants.EINVAL, () -> Os.sendfile(fd, in, null, 2));
        Os.close(in);
        same(text(file), "012ijklmn");

        final FileChannel channel = one.getChannel();
        same(channel.write(ByteBuffer.wrap("o".getBytes())), 1);
        same(channel.position(), 10L);
        same(position(fd), 10L);
        write(file, "-", true);
        same(channel.write(ByteBuffer.wrap("p".getBytes())), 1);
        same(channel.position(), 12L);
        channel.position(2);
        same(channel.write(ByteBuffer.wrap("q".getBytes())), 1);
        same(text(file), "012ijklmno-pq");
        channel.truncate(4);
        same(position(fd), 4L);
        same(channel.write(ByteBuffer.wrap("r".getBytes())), 1);
        same(text(file), "012ir");
        try (FileInputStream from = new FileInputStream(other)) {
            same(from.transferTo(one), 6L);
        }
        same(text(file), "012iropqrst");
        same(position(fd), 11L);
        try (FileInputStream from = new FileInputStream(other)) {
            same(from.getChannel().transferTo(4, 2, channel), 2L);
        }
        same(text(file), "012iropqrstst");
        one.write("!".getBytes());
        same(text(file), "012iropqrstst!");
        same(position(fd), 14L);
        other.delete();
    }

    /** O_APPEND comes and goes with fcntl, which all copies of a descriptor see. */
    static void switched(File file) throws Exception {
        final FileDescriptor fd = Os.open(file.getPath(), OsConstants.O_RDWR, 0), copy = Os.dup(fd);
        final FileOutputStream out = new FileOutputStream(fd);
        out.write("A".getBytes());
        appending(fd, true);
        out.write("B".getBytes());
        same(text(file), "A123456789B");
        same(position(fd), 11L);
        new FileOutputStream(copy).write("C".getBytes());
        same(text(file), "A123456789BC");
        same(Os.lseek(copy, 0, OsConstants.SEEK_END), 12L);
        appending(fd, false);
        Os.lseek(fd, 2, OsConstants.SEEK_SET);
        out.write("D".getBytes());
        same(Os.write(fd, "E".getBytes(), 0, 1), 1);
        same(Os.pwrite(fd, "F".getBytes(), 0, 1, 5), 1);
        same(text(file), "A1DE4F6789BC");
        same(position(fd), 4L);
        appending(copy, true);
        new FileOutputStream(fd).write("G".getBytes());
        same(text(file), "A1DE4F6789BCG");
        out.write("H".getBytes());
        final byte[] all = new byte[20];
        Os.lseek(fd, 0, OsConstants.SEEK_SET);
        same(new FileInputStream(fd).read(all), 14);
        same(new String(all, 0, 14), "A1DE4F6789BCGH");
        Os.close(copy);
        Os.close(fd);
    }

    /** Any calls, against an array. */
    static void any(File file, int seed, int rounds) throws Exception {
        final Random random = new Random(seed);
        for (int round = 0; round < rounds; round++) {
            byte[] want = new byte[random.nextInt(50)];
            random.nextBytes(want);
            try (FileOutputStream out = new FileOutputStream(file)) {
                out.write(want);
            }
            boolean append = random.nextInt(4) != 0;
            final FileDescriptor fd = Os.open(file.getPath(), OsConstants.O_RDWR | (append ? OsConstants.O_APPEND : 0), 0);
            FileOutputStream out = new FileOutputStream(fd);
            long position = 0;
            final StringBuilder calls = new StringBuilder("append " + append + " size " + want.length);
            try {
                for (int i = 0; i < 40; i++) {
                    final byte[] b = new byte[random.nextInt(9) + 1];
                    random.nextBytes(b);
                    final int call = random.nextInt(11);
                    calls.append(", ").append(call).append(':').append(b.length);
                    long at = append ? want.length : position;
                    boolean moves = true;
                    switch (call) {
                        case 0:
                            out.write(b);
                            break;
                        case 1:
                            same(out.getChannel().write(ByteBuffer.wrap(b)), b.length);
                            break;
                        case 2:
                            same(Os.write(fd, b, 0, b.length), b.length);
                            break;
                        case 3: {
                            final int offset = random.nextInt(60);
                            if (!append) at = offset;
                            moves = false;
                            same(Os.pwrite(fd, b, 0, b.length, offset), b.length);
                            break;
                        }
                        case 4:
                            at = want.length;
                            moves = false;
                            try (RandomAccessFile other = new RandomAccessFile(file, "rw")) {
                                other.seek(at);
                                other.write(b);
                            }
                            break;
                        case 5: {
                            final int size = random.nextInt(60);
                            Os.ftruncate(fd, size);
                            want = Arrays.copyOf(want, size);
                            continue;
                        }
                        case 6:
                            position = random.nextInt(60);
                            same(Os.lseek(fd, position, OsConstants.SEEK_SET), position);
                            continue;
                        case 7:
                            append = !append;
                            appending(fd, append);
                            continue;
                        case 8:
                            out = new FileOutputStream(fd);
                            continue;
                        case 9: {
                            final int got = new FileInputStream(fd).read(b), left = (int) Math.min(b.length, want.length - position);
                            same(got, left <= 0 ? -1 : left);
                            if (got < 0) continue;
                            same(Arrays.equals(Arrays.copyOf(b, got), Arrays.copyOfRange(want, (int) position, (int) position + got)), true);
                            position += got;
                            continue;
                        }
                        default:
                            same(position(fd), position);
                            continue;
                    }
                    if (at + b.length > want.length) want = Arrays.copyOf(want, (int) at + b.length);
                    System.arraycopy(b, 0, want, (int) at, b.length);
                    if (moves) position = at + b.length;
                }
                same(position(fd), position);
                same(Arrays.toString(content(file)), Arrays.toString(want));
            } catch (Throwable e) {
                throw new AssertionError("round " + round + ": " + calls, e);
            }
            Os.close(fd);
        }
    }

    /** Several at once, each through a descriptor of its own: nobody writes over another's line. */
    static void atOnce(File file) throws Exception {
        write(file, "", false);
        final int lines = 1500;
        final Thread[] threads = new Thread[4];
        final Throwable[] wrong = new Throwable[1];
        for (int k = 0; k < threads.length; k++) {
            final int id = k;
            threads[k] = new Thread(() -> {
                try {
                    final FileDescriptor fd = Os.open(file.getPath(), OsConstants.O_WRONLY | OsConstants.O_APPEND, 0);
                    final FileOutputStream out = new FileOutputStream(fd);
                    for (int i = 0; i < lines; i++) {
                        final byte[] line = String.format("%d %05d\n", id, i).getBytes();
                        if (id % 2 == 0) out.write(line);
                        else same(Os.write(fd, line, 0, line.length), line.length);
                    }
                    Os.close(fd);
                } catch (Throwable e) {
                    wrong[0] = e;
                }
            });
            threads[k].start();
        }
        for (Thread thread : threads) thread.join();
        if (wrong[0] != null) throw new AssertionError(wrong[0]);
        final int[] next = new int[threads.length];
        for (String line : text(file).split("\n")) {
            final int id = line.charAt(0) - '0';
            same(line, String.format("%d %05d", id, next[id]++));
        }
        for (int count : next) same(count, lines);
    }
}
