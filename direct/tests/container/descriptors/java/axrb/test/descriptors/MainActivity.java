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
            test("provider", this::provider);
            test("media", this::media);
            test("two_close", this::twoClose);
            test("forgotten", this::forgotten);
            runOnUiThread(this::finish);
        }).start();
    }
}
