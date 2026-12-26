package axrb.test.descriptors;

import android.app.Activity;
import android.content.res.AssetFileDescriptor;
import android.media.MediaExtractor;
import android.media.MediaMetadataRetriever;
import android.media.MediaPlayer;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CyclicBarrier;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Every way in which Java gets a descriptor and lets go of it. Each works in a directory of its own. When all are
 * closed, nothing below it is open any more: only then can it be renamed (on Windows; elsewhere always).
 */
public class MainActivity extends Activity {
    private interface Test {
        void run(File directory) throws Exception;
    }

    private interface Action {
        void run() throws Exception;
    }

    private static final String TEXT = "0123456789";

    private void test(String name, Test test) {
        String result = "ok";
        try {
            final File directory = new File(getFilesDir(), name);
            directory.mkdirs();
            write(new File(directory, "file"), TEXT);
            test.run(directory);
            nothingIsOpen(directory, 0);
        } catch (Throwable e) {
            Log.e("Test", name, e);
            result = String.valueOf(e).replace('\n', ' ');
        }
        Log.i("Test", "RESULT " + name + "=" + result);
    }

    private static void same(Object got, Object want) {
        if (!want.equals(got)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    private static void fails(Class<? extends Throwable> wanted, Action action) {
        try {
            action.run();
        } catch (Throwable e) {
            if (wanted.isInstance(e)) return;
            throw new AssertionError("wanted " + wanted, e);
        }
        throw new AssertionError("no " + wanted);
    }

    private static void write(File file, String text) throws IOException {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(text.getBytes());
        }
    }

    /** A virus scanner may still look at the files that were written last. */
    private static void nothingIsOpen(File directory, int milliseconds) throws Exception {
        final File other = new File(directory.getParentFile(), directory.getName() + "-renamed");
        for (final long end = System.nanoTime() + (2000L + milliseconds) * 1000000; !directory.renameTo(other); Thread.sleep(20)) {
            if (System.nanoTime() > end) throw new AssertionError("something in " + directory.getName() + " is still open");
        }
        same(other.renameTo(directory), true);
    }

    private static FileDescriptor open(File directory) throws ErrnoException {
        return Os.open(directory + "/file", OsConstants.O_RDWR, 0);
    }

    private static ParcelFileDescriptor parcel(File directory) throws IOException {
        return ParcelFileDescriptor.open(new File(directory, "file"), ParcelFileDescriptor.MODE_READ_WRITE);
    }

    /** What a stream and a system call read from a descriptor's beginning. */
    private static void reads(FileDescriptor fd) throws Exception {
        final byte[] text = new byte[20];
        same(Os.pread(fd, text, 0, 20, 0), 10);
        same(new String(text, 0, 10), TEXT);
        final FileInputStream in = new FileInputStream(fd);
        in.getChannel().position(0);
        same(in.read(text), 10);
        same(new String(text, 0, 10), TEXT);
    }

    // ------------------------------------------------------------------------------

    private void system(File d) throws Exception {
        for (int i = 0; i < 200; i++) Os.close(open(d));
        final FileDescriptor made = Os.open(d + "/new", OsConstants.O_CREAT | OsConstants.O_WRONLY, 0600);
        same(Os.write(made, TEXT.getBytes(), 0, 10), 10);
        same(made.valid(), true);
        Os.close(made);
        same(made.valid(), false);
        fails(ErrnoException.class, () -> Os.close(made));
        fails(ErrnoException.class, () -> Os.write(made, new byte[1], 0, 1));
        same(new File(d, "new").length(), 10L);
    }

    private void copies(File d) throws Exception {
        final FileDescriptor a = open(d), b = Os.dup(a), c = Os.dup2(a, 300), e = Os.dup2(b, 300);
        reads(a);
        Os.close(a);
        reads(b);
        Os.close(b);
        // Both are number 300: closed once, like on Android.
        reads(c);
        reads(e);
        Os.close(c);
        fails(ErrnoException.class, () -> Os.close(e));
    }

    private void parcels(File d) throws Exception {
        for (int i = 0; i < 200; i++) parcel(d).close();
        final ParcelFileDescriptor a = parcel(d), b = a.dup(), c = ParcelFileDescriptor.dup(a.getFileDescriptor()), e = ParcelFileDescriptor.fromFd(a.getFd());
        for (ParcelFileDescriptor p : new ParcelFileDescriptor[] {a, b, c, e}) {
            reads(p.getFileDescriptor());
            same(p.getStatSize(), 10L);
            p.close();
            p.close();
            same(p.getFileDescriptor().valid(), false);
            fails(IllegalStateException.class, p::getFd);
        }
    }

    private void detached(File d) throws Exception {
        final ParcelFileDescriptor a = parcel(d);
        final int number = a.detachFd();
        a.close();
        fails(IllegalStateException.class, a::detachFd);
        final ParcelFileDescriptor b = ParcelFileDescriptor.adoptFd(number);
        same(b.getFd(), number);
        reads(b.getFileDescriptor());
        b.close();
    }

    private void parcelStreams(File d) throws Exception {
        final ParcelFileDescriptor a = parcel(d);
        final OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(a);
        out.write("ABC".getBytes());
        out.write('D');
        out.close();
        out.close();
        a.close();
        fails(IOException.class, () -> out.write(1));
        final ParcelFileDescriptor b = parcel(d);
        final InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(b);
        same(in.read(), (int) 'A');
        same(in.skip(4), 4L);
        same(in.available(), 5);
        same(new String(in.readAllBytes()), "56789");
        in.close();
        b.close();
        fails(IOException.class, in::read);
        // The descriptor goes while the stream is still there, and the other way round.
        final ParcelFileDescriptor c = parcel(d);
        final InputStream late = new ParcelFileDescriptor.AutoCloseInputStream(c);
        same(late.read(), (int) 'A');
        c.close();
        fails(IOException.class, late::read);
        late.close();
    }

    /** Java's own streams on a descriptor that somebody else closes. */
    private void streams(File d) throws Exception {
        final FileDescriptor a = open(d), b = open(d), c = open(d);
        final FileInputStream first = new FileInputStream(a);
        same(first.read(), (int) '0');
        first.close();
        Os.close(a);
        final FileInputStream in = new FileInputStream(b);
        final FileOutputStream out = new FileOutputStream(b);
        final FileChannel channel = new FileInputStream(c).getChannel();
        same(in.read(), (int) '0');
        same(channel.read(ByteBuffer.allocate(4)), 4);
        final ByteBuffer[] mapped = {channel.map(FileChannel.MapMode.READ_ONLY, 0, 10)};
        Os.close(b);
        Os.close(c);
        // Windows gives the numbers to these.
        final List<FileInputStream> others = new ArrayList<>();
        for (int i = 0; i < 100; i++) others.add(new FileInputStream(new File(d, "file")));
        fails(IOException.class, in::read);
        fails(IOException.class, () -> out.write(1));
        fails(IOException.class, () -> channel.read(ByteBuffer.allocate(4)));
        same((char) mapped[0].get(9), '9');
        mapped[0] = null;
        System.gc();  // Java has no other way to end a mapping, which keeps the file open
        in.close();
        out.close();
        channel.close();
        for (FileInputStream other : others) {
            same(new String(other.readAllBytes()), TEXT);
            other.close();
        }
    }

    private void assets(File d) throws Exception {
        final AssetFileDescriptor a = new AssetFileDescriptor(parcel(d), 2, 8);
        final InputStream in = a.createInputStream();
        same(new String(in.readAllBytes()), "23456789");
        in.close();
        a.close();
        final AssetFileDescriptor b = new AssetFileDescriptor(parcel(d), 0, AssetFileDescriptor.UNKNOWN_LENGTH);
        same(b.getLength(), 10L);
        b.close();
        try (InputStream all = new AssetFileDescriptor(parcel(d), 0, AssetFileDescriptor.UNKNOWN_LENGTH).createInputStream()) {
            same(new String(all.readAllBytes()), TEXT);
        }
    }

    private static AssetFileDescriptor middle(File d) throws IOException {
        return new AssetFileDescriptor(parcel(d), 2, 5);
    }

    /** The stream of a part of a file has only that part: "23456". */
    private void assetPart(File d) throws Exception {
        final byte[] b = new byte[20];
        try (InputStream in = middle(d).createInputStream()) {
            same(in.available(), 5);
            same(in.read(), (int) '2');
            same(in.skip(2), 2L);
            same(in.available(), 2);
            same(in.read(b, 3, 0), 0);
            same(in.read(b), 2);
            same(new String(b, 0, 2), "56");
            same(in.available(), 0);
            same(in.read(), -1);
            same(in.read(b), -1);
            same(in.read(b, 0, 3), -1);
            same(in.skip(1), -1L);  // Android's answer at the end
        }
        try (InputStream in = middle(d).createInputStream()) {
            same(in.skip(100), 5L);
            same(in.read(), -1);
        }
        try (InputStream in = middle(d).createInputStream()) {
            same(new String(in.readNBytes(3)), "234");
            same(new String(in.readAllBytes()), "56");
            same(in.readAllBytes().length, 0);
        }
        try (InputStream in = middle(d).createInputStream(); OutputStream out = new FileOutputStream(new File(d, "copy"))) {
            same(in.transferTo(out), 5L);
        }
        same(new File(d, "copy").length(), 5L);
        try (InputStream in = middle(d).createInputStream()) {
            same(in.markSupported(), false);
        }
        // Longer than the file.
        try (InputStream in = new AssetFileDescriptor(parcel(d), 8, 100).createInputStream()) {
            same(in.available(), 100);
            same(new String(in.readAllBytes()), "89");
            same(in.read(), -1);
        }
        try (InputStream in = new AssetFileDescriptor(parcel(d), 4, 0).createInputStream()) {
            same(in.read(), -1);
        }
        final InputStream gone = middle(d).createInputStream();
        gone.close();
        gone.close();
        fails(IOException.class, gone::read);
        // Many times what is copied at once.
        final byte[] big = new byte[3000000];
        new java.util.Random(1).nextBytes(big);
        try (FileOutputStream out = new FileOutputStream(new File(d, "file"))) {
            out.write(big);
        }
        final byte[] part = java.util.Arrays.copyOfRange(big, 1001, 2501001);
        try (InputStream in = new AssetFileDescriptor(parcel(d), 1001, 2500000).createInputStream()) {
            final byte[] all = new byte[3000000];
            same(in.read(all), 2500000);
            same(java.util.Arrays.equals(java.util.Arrays.copyOf(all, 2500000), part), true);
        }
        try (InputStream in = new AssetFileDescriptor(parcel(d), 1001, 2500000).createInputStream()) {
            same(java.util.Arrays.equals(in.readAllBytes(), part), true);
        }
        // Any calls, against a stream of only these bytes.
        final java.util.Random random = new java.util.Random(62);
        for (int round = 0; round < 200; round++) {
            final int start = random.nextInt(500), size = random.nextInt(300);
            final InputStream want = new java.io.ByteArrayInputStream(big, start, size);
            final FileInputStream in = new AssetFileDescriptor(parcel(d), start, size).createInputStream();
            for (int i = 0; i < 30; i++) {
                final int left = want.available(), count = random.nextInt(60), at = random.nextInt(5);
                final byte[] got = new byte[70], expected = new byte[70];
                switch (random.nextInt(6)) {
                    case 0:
                        same(in.read(), want.read());
                        break;
                    case 1:
                        same(in.read(got, at, count), left == 0 ? -1 : want.read(expected, at, count));
                        break;
                    case 2:
                        same(in.skip(count), left == 0 ? -1L : want.skip(count));
                        break;
                    case 3:
                        same(java.util.Arrays.equals(in.readNBytes(count), want.readNBytes(count)), true);
                        break;
                    case 4: {
                        final int read = in.getChannel().read(ByteBuffer.wrap(got, at, count + 1));
                        same(read, want.read(expected, at, count + 1));
                        break;
                    }
                    default:
                        same(in.getChannel().position(), (long) start + size - left);
                }
                same(java.util.Arrays.equals(got, expected), true);
                same(in.available(), want.available());
            }
            in.close();
        }
        final AssetFileDescriptor none = new AssetFileDescriptor(parcel(d), 0, 1);
        fails(IllegalArgumentException.class, () -> new AssetFileDescriptor(none.getParcelFileDescriptor(), 1, AssetFileDescriptor.UNKNOWN_LENGTH));
        fails(IllegalArgumentException.class, () -> new AssetFileDescriptor(null, 0, 1));
        none.close();
    }

    /** Two streams of one descriptor do not disturb each other, nor whoever else uses it. */
    private void assetTwice(File d) throws Exception {
        final AssetFileDescriptor a = middle(d);
        final InputStream first = a.createInputStream(), second = new AssetFileDescriptor.AutoCloseInputStream(a);
        same(first.read(), (int) '2');
        same(first.read(), (int) '3');
        same(second.read(), (int) '2');
        same(first.read(), (int) '4');
        same(second.skip(1), 1L);
        same(new FileInputStream(a.getFileDescriptor()).read(), (int) '0');
        same(first.read(), (int) '5');
        same(new String(second.readAllBytes()), "456");
        second.close();
        fails(IOException.class, first::read);
        first.close();
        a.close();
    }

    /** Its positions are the file's, its size is the part's. */
    private void assetChannel(File d) throws Exception {
        final FileInputStream in = middle(d).createInputStream();
        same(in.read(), (int) '2');
        final FileChannel channel = in.getChannel();
        same(channel == in.getChannel(), true);
        same(channel.position(), 3L);
        same(channel.size(), 5L);
        final ByteBuffer two = ByteBuffer.allocate(2);
        same(channel.read(two), 2);
        same(new String(two.array()), "34");
        same(in.read(), (int) '5');
        same(channel.position(), 6L);
        same(channel.read(ByteBuffer.allocate(10)), 1);
        same(channel.read(ByteBuffer.allocate(10)), -1);
        same(channel.position(2).position(), 2L);
        same(in.available(), 5);
        same(channel.read(new ByteBuffer[] {ByteBuffer.allocate(2), ByteBuffer.allocate(9)}), 5L);
        same(channel.read(ByteBuffer.allocate(9), 4), 3);
        same(channel.read(ByteBuffer.allocate(9), 7), -1);
        try (FileOutputStream out = new FileOutputStream(new File(d, "copy"))) {
            same(channel.transferTo(3, 100, out.getChannel()), 4L);
        }
        same((char) channel.map(FileChannel.MapMode.READ_ONLY, 3, 4).get(3), '6');
        same(channel.map(FileChannel.MapMode.READ_ONLY, 3, 100).remaining(), 4);
        fails(IOException.class, () -> channel.map(FileChannel.MapMode.READ_ONLY, 100, 1));
        fails(UnsupportedOperationException.class, () -> channel.write(two));
        System.gc();  // ends the mappings
        channel.position(2);
        channel.close();
        fails(IOException.class, in::read);
    }

    private void assetPipe(File d) throws Exception {
        final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        try (OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
            out.write(TEXT.getBytes());
        }
        final InputStream in = new AssetFileDescriptor(pipe[0], 2, 5).createInputStream();
        same(in.available(), 5);
        same(in.read(), (int) '2');
        same(in.skip(1), 1L);
        same(new String(in.readAllBytes()), "456");
        same(in.read(), -1);
        in.close();
        final ParcelFileDescriptor[] other = ParcelFileDescriptor.createPipe();
        final AssetFileDescriptor all = new AssetFileDescriptor(other[0], 0, AssetFileDescriptor.UNKNOWN_LENGTH);
        same(all.getLength(), AssetFileDescriptor.UNKNOWN_LENGTH);
        other[1].close();
        same(all.createInputStream().read(), -1);
        all.close();
    }

    private void assetOutput(File d) throws Exception {
        try (OutputStream out = middle(d).createOutputStream()) {
            out.write('a');
            out.write("bc".getBytes());
            out.write("-defg".getBytes(), 1, 4);  // two too many
            out.write('h');
        }
        same(text(d), "01abcde789");
        try (OutputStream out = new AssetFileDescriptor(parcel(d), 0, AssetFileDescriptor.UNKNOWN_LENGTH).createOutputStream()) {
            out.write("0123456789AB".getBytes());
        }
        same(text(d), "0123456789AB");
    }

    private static String text(File directory) throws IOException {
        try (InputStream in = new FileInputStream(new File(directory, "file"))) {
            return new String(in.readAllBytes());
        }
    }

    /** A stream made from a descriptor does not own it. */
    private void secondStreams(File d) throws Exception {
        final FileDescriptor a = open(d);
        for (int i = 0; i < 5; i++) {
            final FileInputStream in = new FileInputStream(a);
            same(in.read(), '0' + 2 * i);
            in.close();
            same(a.valid(), true);
            final FileChannel channel = new FileInputStream(a).getChannel();
            same(channel.read(ByteBuffer.allocate(1)), 1);
            channel.close();
        }
        same(new FileInputStream(a).read(), -1);
        final FileOutputStream out = new FileOutputStream(a);
        out.write("AB".getBytes());
        out.close();
        try (FileOutputStream more = new FileOutputStream(a)) {
            more.write("CD".getBytes());
        }
        same(text(d), TEXT + "ABCD");
        // Closing one leaves the others alone.
        final FileInputStream one = new FileInputStream(a), two = new FileInputStream(a);
        one.getChannel().position(3);
        one.close();
        same(two.read(), (int) '3');
        Os.close(a);
        fails(IOException.class, two::read);
        two.close();
        fails(IOException.class, () -> new FileInputStream(a).read());

        final ParcelFileDescriptor p = parcel(d);
        new FileInputStream(p.getFileDescriptor()).close();
        try (InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(p)) {
            same(in.read(), (int) '0');
        }
        same(p.getFileDescriptor().valid(), false);
    }

    /** Streams and system calls move the same position. */
    private void positions(File d) throws Exception {
        final FileDescriptor a = open(d);
        final byte[] b = new byte[4];
        same(Os.lseek(a, 3, OsConstants.SEEK_SET), 3L);
        final FileInputStream in = new FileInputStream(a);
        same(in.read(), (int) '3');
        same(Os.lseek(a, 0, OsConstants.SEEK_CUR), 4L);
        same(Os.read(a, b, 0, 2), 2);
        same(b[1], (byte) '5');
        same(in.read(), (int) '6');
        same(Os.lseek(a, -1, OsConstants.SEEK_END), 9L);
        same(in.read(), (int) '9');
        in.close();
        same(Os.lseek(a, 1, OsConstants.SEEK_SET), 1L);
        try (FileInputStream next = new FileInputStream(a)) {
            same(next.read(), (int) '1');
        }
        same(Os.write(a, "ab".getBytes(), 0, 2), 2);
        try (FileOutputStream out = new FileOutputStream(a)) {
            out.write("cd".getBytes());
        }
        same(Os.write(a, "ef".getBytes(), 0, 2), 2);
        same(text(d), "01abcdef89");
        final FileDescriptor copy = Os.dup(a);
        same(new FileInputStream(copy).read(), (int) '8');
        Os.close(copy);
        Os.close(a);

        final ParcelFileDescriptor p = parcel(d);
        same(new FileInputStream(p.getFileDescriptor()).skip(6), 6L);
        final FileDescriptor adopted = ParcelFileDescriptor.adoptFd(p.detachFd()).getFileDescriptor();
        same(Os.read(adopted, b, 0, 4), 4);
        same(new String(b), "ef89");
        Os.close(adopted);

        final FileDescriptor from = open(d), to = Os.open(d + "/copy", OsConstants.O_CREAT | OsConstants.O_RDWR, 0600);
        final FileOutputStream out = new FileOutputStream(to);
        same(new FileInputStream(from).skip(4), 4L);
        out.write('<');
        same(Os.sendfile(to, from, null, 3), 3L);
        out.write('>');
        same(new FileInputStream(from).read(), (int) 'f');
        same(Os.pread(to, new byte[9], 0, 9, 0), 5);
        same(Os.pread(to, b, 0, 4, 1), 4);
        same(new String(b), "cde>");
        Os.close(from);
        Os.close(to);
    }

    /** Any calls, against an array with one position. */
    private void anyPositions(File d) throws Exception {
        final java.util.Random random = new java.util.Random(63);
        for (int round = 0; round < 60; round++) {
            final byte[] file = new byte[200];
            random.nextBytes(file);
            try (FileOutputStream out = new FileOutputStream(new File(d, "file"))) {
                out.write(file);
            }
            final FileDescriptor fd = open(d);
            FileInputStream in = null;
            FileOutputStream out = null;
            int position = 0;
            for (int i = 0; i < 60; i++) {
                final byte[] b = new byte[random.nextInt(9) + 1];
                int left = 200 - position, read = -2;
                switch (random.nextInt(9)) {
                    case 0: {
                        if (in != null && random.nextBoolean()) in.close();
                        in = new FileInputStream(fd);
                        break;
                    }
                    case 1: {
                        if (out != null && random.nextBoolean()) out.close();
                        out = new FileOutputStream(fd);
                        break;
                    }
                    case 2:
                        if (in == null) continue;
                        same(in.available(), left);
                        read = in.read(b);
                        break;
                    case 3:
                        if (in == null) continue;
                        read = in.getChannel().read(ByteBuffer.wrap(b));
                        break;
                    case 4:
                        read = Os.read(fd, b, 0, b.length) - (left == 0 ? 1 : 0);
                        break;
                    case 5:
                    case 6: {
                        if (left < b.length) continue;
                        random.nextBytes(b);
                        if (out != null && random.nextBoolean()) out.write(b);
                        else same(Os.write(fd, b, 0, b.length), b.length);
                        System.arraycopy(b, 0, file, position, b.length);
                        position += b.length;
                        break;
                    }
                    case 7: {
                        position = random.nextInt(201);
                        final int whence = random.nextInt(2) * 2;
                        same(Os.lseek(fd, whence == 0 ? position : position - 200, whence), (long) position);
                        break;
                    }
                    default:
                        same(Os.lseek(fd, 0, OsConstants.SEEK_CUR), (long) position);
                }
                if (read == -2) continue;
                same(read, left == 0 ? -1 : Math.min(left, b.length));
                for (int k = 0; k < read; k++) same(b[k], file[position + k]);
                position += Math.max(read, 0);
            }
            Os.close(fd);
            try (InputStream all = new FileInputStream(new File(d, "file"))) {
                same(java.util.Arrays.equals(all.readAllBytes(), file), true);
            }
        }
    }

    /** How AndroidX's ExifInterface replaces what is in a file: rewinds, copies it, rewinds, writes and cuts it off. */
    private void rewritten(File d) throws Exception {
        try (ParcelFileDescriptor p = parcel(d)) {
            final FileDescriptor fd = p.getFileDescriptor();
            final byte[] old;
            Os.lseek(fd, 0, OsConstants.SEEK_SET);
            try (FileInputStream in = new FileInputStream(fd)) {
                old = in.readAllBytes();
            }
            same(new String(old), TEXT);
            Os.lseek(fd, 0, OsConstants.SEEK_SET);
            try (FileOutputStream out = new FileOutputStream(fd)) {
                out.write("new ".getBytes());
                out.write(old, 0, 3);
            }
            Os.ftruncate(fd, Os.lseek(fd, 0, OsConstants.SEEK_CUR));
        }
        same(text(d), "new 012");
    }

    /** Every way in which an app gets a descriptor that appends. */
    private void append(File d) throws Exception {
        final File file = new File(d, "file");
        final Uri provided = Uri.parse("content://axrb.test.descriptors/" + d.getName() + "/file");
        for (int flags : new int[] {OsConstants.O_WRONLY, OsConstants.O_RDWR}) {
            final FileDescriptor fd = Os.open(file.getPath(), flags | OsConstants.O_APPEND, 0);
            Appending.appends(file, fd);
            Os.close(fd);
            write(file, TEXT);
        }
        for (int way = 0; way < 5; way++) {
            final int mode = way == 0 ? ParcelFileDescriptor.MODE_WRITE_ONLY : ParcelFileDescriptor.MODE_READ_WRITE;
            final ParcelFileDescriptor p = way < 2 ? ParcelFileDescriptor.open(file, mode | ParcelFileDescriptor.MODE_APPEND)
                    : way == 2 ? getContentResolver().openFileDescriptor(Uri.fromFile(file), "wa")
                    : way == 3 ? getContentResolver().openFileDescriptor(provided, "wa")
                    : ParcelFileDescriptor.dup(ParcelFileDescriptor.open(file, mode | ParcelFileDescriptor.MODE_APPEND).getFileDescriptor());
            Appending.appends(file, p.getFileDescriptor());
            p.close();
            write(file, TEXT);
        }
        for (Uri uri : new Uri[] {Uri.fromFile(file), provided}) {
            for (int i = 0; i < 2; i++) {
                try (OutputStream out = getContentResolver().openOutputStream(uri, "wa")) {
                    out.write('x');
                    out.write("yz".getBytes());
                }
            }
        }
        same(text(d), TEXT + "xyzxyzxyzxyz");
        System.gc();  // the one that was copied above
    }

    /** transferTo keeps to what the stream it writes to does. */
    private void counted(File d) throws Exception {
        final File file = new File(d, "file"), other = new File(d, "other");
        Pipes.counted(file);
        write(other, "ab");
        final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        try (FileInputStream from = new FileInputStream(other); OutputStream to = new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
            same(from.transferTo(to), 2L);
        }
        try (InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(pipe[0]); OutputStream to = new FileOutputStream(other)) {
            same(in.transferTo(to), 2L);
        }
        write(other, "abcdefghijkl");
        try (FileInputStream from = new FileInputStream(other); OutputStream to = middle(d).createOutputStream()) {
            from.transferTo(to);
        }
        same(text(d), "01abcde789");
        other.delete();
    }

    private void provider(File d) throws Exception {
        final Uri uri = Uri.parse("content://axrb.test.descriptors/" + d.getName() + "/file");
        try (OutputStream out = getContentResolver().openOutputStream(uri)) {
            out.write('x');
            out.write("yz".getBytes());
        }
        try (InputStream in = getContentResolver().openInputStream(uri)) {
            same(new String(in.readAllBytes()), "xyz");
        }
        try (ParcelFileDescriptor p = getContentResolver().openFileDescriptor(uri, "r")) {
            same(p.getStatSize(), 3L);
        }
        try (AssetFileDescriptor a = getContentResolver().openAssetFileDescriptor(uri, "r")) {
            same(a.getLength(), 3L);
        }
    }

    /** They read what is no media, and keep nothing of it. */
    private void media(File d) throws Exception {
        final ParcelFileDescriptor p = parcel(d);
        final FileDescriptor fd = p.getFileDescriptor();
        final MediaExtractor extractor = new MediaExtractor();
        fails(IOException.class, () -> extractor.setDataSource(fd));
        extractor.release();
        final MediaMetadataRetriever retriever = new MediaMetadataRetriever();
        fails(RuntimeException.class, () -> retriever.setDataSource(fd, 0, 10));
        retriever.release();
        final MediaPlayer player = new MediaPlayer();
        fails(Exception.class, () -> {
            player.setDataSource(fd);
            player.prepare();
        });
        player.release();
        reads(fd);
        p.close();
    }

    /**
     * Two threads close the same descriptor at the same moment while others open, read and close files of their own:
     * whoever is second must not close what has got the number since.
     */
    private void twoClose(File d) throws Exception {
        final AtomicInteger closed = new AtomicInteger();
        final List<Throwable> wrong = new ArrayList<>();
        final FileDescriptor[] system = new FileDescriptor[1];
        final ParcelFileDescriptor[] parcel = new ParcelFileDescriptor[1];
        final InputStream[] stream = new InputStream[1];
        final AtomicInteger rounds = new AtomicInteger();
        final AtomicBoolean ended = new AtomicBoolean();
        final long end = System.nanoTime() + 6000000000L;
        final CyclicBarrier start = new CyclicBarrier(2, () -> {
            if (System.nanoTime() > end) ended.set(true);
            if (ended.get()) return;
            rounds.incrementAndGet();
            try {
                system[0] = open(d);
                parcel[0] = parcel(d);
                stream[0] = new ParcelFileDescriptor.AutoCloseInputStream(parcel[0]);
            } catch (Exception e) {
                throw new RuntimeException(e);
            }
        });
        final List<Thread> threads = new ArrayList<>();
        for (int t = 0; t < 5; t++) {
            final int number = t;
            final Thread thread = new Thread(() -> {
                try {
                    if (number < 2) {
                        while (true) {
                            start.await(20, TimeUnit.SECONDS);
                            if (ended.get()) return;
                            try {
                                Os.close(system[0]);
                                closed.incrementAndGet();
                            } catch (ErrnoException e) {
                                same(e.errno, OsConstants.EBADF);
                            }
                            if (number == 0) parcel[0].close();
                            else stream[0].close();
                        }
                    }
                    final byte[] text = new byte[20];
                    while (!ended.get()) {
                        final FileDescriptor fd = open(d);
                        try (FileInputStream in = new FileInputStream(new File(d, "file"))) {
                            same(in.read(text), 10);
                            same(Os.read(fd, text, 0, 20), 10);
                            same(new String(text, 0, 10), TEXT);
                        }
                        Os.close(fd);
                    }
                } catch (Throwable e) {
                    ended.set(true);
                    start.reset();
                    synchronized (wrong) {
                        wrong.add(e);
                    }
                }
            });
            threads.add(thread);
            thread.start();
        }
        for (Thread thread : threads) thread.join();
        for (Throwable e : wrong) Log.e("Test", "two_close", e);
        same(wrong.toString(), "[]");
        same(closed.get(), rounds.get());
    }

    /** A ParcelFileDescriptor that nobody has any more is closed, as on Android. */
    private void forgotten(File d) throws Exception {
        for (int i = 0; i < 20; i++) parcel(d);
        new AssetFileDescriptor(parcel(d), 0, 10).getLength();
        for (int i = 0; i < 20; i++) {
            System.gc();
            System.runFinalization();
            Thread.sleep(20);
        }
        // One that a stream still reads is not.
        final InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(parcel(d));
        System.gc();
        System.runFinalization();
        same(new String(in.readAllBytes()), TEXT);
        in.close();
        nothingIsOpen(d, 8000);
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            test("system", this::system);
            test("copies", this::copies);
            test("parcels", this::parcels);
            test("detached", this::detached);
            test("parcel_streams", this::parcelStreams);
            test("streams", this::streams);
            test("assets", this::assets);
            test("asset_part", this::assetPart);
            test("asset_twice", this::assetTwice);
            test("asset_channel", this::assetChannel);
            test("asset_pipe", this::assetPipe);
            test("asset_output", this::assetOutput);
            test("second_streams", this::secondStreams);
            test("positions", this::positions);
            test("any_positions", this::anyPositions);
            test("rewritten", this::rewritten);
            test("append", this::append);
            test("append_switched", d -> Appending.switched(new File(d, "file")));
            test("append_any", d -> Appending.any(new File(d, "file"), 68, 200));
            test("append_at_once", d -> Appending.atOnce(new File(d, "file")));
            test("pipe", d -> Pipes.pipe(new File(d, "file")));
            test("pipe_not_waiting", d -> Pipes.notWaiting());
            test("pipe_through", d -> Pipes.through());
            test("wake_channels", d -> Waking.channels());
            test("wake_streams", d -> Waking.streams(() -> {
                final ParcelFileDescriptor[] ends = ParcelFileDescriptor.createPipe();
                return new Waking.Pipe(ends[0].getFileDescriptor(), ends[1].getFileDescriptor(), end -> ends[end].close());
            }));
            test("wake_not", d -> Waking.goesOn());
            test("wake_any_moment", d -> Waking.anyMoment());
            test("devices", d -> Pipes.devices());
            test("closed", d -> Pipes.closed(new File(d, "file")));
            test("shared", d -> Pipes.shared(new File(d, "file")));
            test("counted", this::counted);
            test("provider", this::provider);
            test("media", this::media);
            test("two_close", this::twoClose);
            test("forgotten", this::forgotten);
            runOnUiThread(this::finish);
        }).start();
    }
}
