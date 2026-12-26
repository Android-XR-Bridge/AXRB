package axrb.test.descriptors;

import static axrb.test.descriptors.Appending.same;

import android.system.Os;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InterruptedIOException;
import java.nio.ByteBuffer;
import java.nio.channels.AsynchronousCloseException;
import java.nio.channels.ClosedByInterruptException;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.FileChannel;
import java.util.concurrent.Callable;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

/** What ends the waiting of a thread that reads or writes a pipe. All of this holds on Android 16. */
final class Waking {
    interface Closer {
        void close(int end) throws Exception;
    }

    /** Two ends, to read and to write, and what closes one of them. */
    static final class Pipe {
        final FileDescriptor[] ends;
        final Closer closer;

        Pipe(FileDescriptor from, FileDescriptor to, Closer closer) {
            ends = new FileDescriptor[] {from, to};
            this.closer = closer;
        }
    }

    private Waking() {}

    /** A thread that waits by the time the constructor is done. */
    private static final class Waiter<T> {
        final FutureTask<T> result;
        final Thread thread;
        private volatile boolean interrupted;

        Waiter(Callable<T> call) throws Exception {
            result = new FutureTask<>(() -> {
                try {
                    return call.call();
                } finally {
                    interrupted = Thread.currentThread().isInterrupted();
                }
            });
            thread = new Thread(result);
            thread.setDaemon(true);
            thread.start();
            Thread.sleep(60);
            same(result.isDone(), false);
        }

        void waits() throws Exception {
            thread.join(100);
            same(result.isDone(), false);
        }

        T returns() throws Exception {
            return result.get(10, TimeUnit.SECONDS);
        }

        void fails(Class<? extends Exception> with, boolean stillInterrupted) throws Exception {
            try {
                throw new AssertionError("returned " + returns() + ", wanted " + with);
            } catch (java.util.concurrent.ExecutionException e) {
                if (e.getCause().getClass() != with) throw new AssertionError("wanted " + with, e.getCause());
            }
            same(interrupted, stillInterrupted);
        }
    }

    /** Interrupting the thread closes its channel; closing the channel, or its stream, ends the waiting. */
    static void channels() throws Exception {
        final FileDescriptor[] ends = Os.pipe();
        final byte[] much = new byte[200000];
        for (int how = 0; how < 3; how++) {
            final FileInputStream in = new FileInputStream(ends[0]);
            final FileChannel source = in.getChannel();
            final Waiter<Integer> reader = new Waiter<>(() -> source.read(ByteBuffer.allocate(4)));
            if (how == 0) reader.thread.interrupt();
            else if (how == 1) source.close();
            else in.close();
            reader.fails(how == 0 ? ClosedByInterruptException.class : AsynchronousCloseException.class, how == 0);
            same(source.isOpen(), false);
        }
        // The descriptor is still open, and nothing is lost.
        same(ends[0].valid(), true);
        Os.write(ends[1], new byte[] {7}, 0, 1);
        same(new FileInputStream(ends[0]).read(), 7);

        Thread.currentThread().interrupt();
        try {
            new FileInputStream(ends[0]).getChannel().read(ByteBuffer.allocate(4));
            throw new AssertionError("reads although it is interrupted");
        } catch (ClosedByInterruptException e) {
            same(Thread.interrupted(), true);
        }

        for (int how = 0; how < 2; how++) {
            final FileChannel sink = new FileOutputStream(ends[1]).getChannel();
            final Waiter<Integer> writer = new Waiter<>(() -> sink.write(ByteBuffer.wrap(much)));
            if (how == 0) {
                writer.thread.interrupt();
                writer.fails(ClosedByInterruptException.class, true);
            } else {
                sink.close();
                final int written = writer.returns();
                same(written > 0 && written < much.length, true);
            }
            same(sink.isOpen(), false);
            for (int left; (left = new FileInputStream(ends[0]).available()) > 0;) Os.read(ends[0], new byte[left], 0, left);
        }
        Os.close(ends[0]);
        Os.close(ends[1]);
    }

    /** A ParcelFileDescriptor that closes: whoever waits in its descriptor gets an exception. */
    static void streams(Callable<Pipe> pipes) throws Exception {
        final byte[] four = new byte[4], much = new byte[200000];
        for (int how = 0; how < 3; how++) {
            final Pipe pipe = pipes.call();
            final FileDescriptor[] ends = pipe.ends;
            final FileInputStream in = new FileInputStream(ends[0]);
            final FileOutputStream out = new FileOutputStream(ends[1]);
            final int way = how;
            final Waiter<Object> waiter = new Waiter<>(() -> {
                if (way == 0) return in.read(four);
                if (way == 1) return Os.read(ends[0], four, 0, 4);
                out.write(much);
                return "all";
            });
            pipe.closer.close(how < 2 ? 0 : 1);
            waiter.fails(InterruptedIOException.class, false);
            pipe.closer.close(how < 2 ? 1 : 0);
        }
    }

    /** What must not end the waiting in a stream: an interrupt, and closing the stream or a channel of the same pipe. */
    static void goesOn() throws Exception {
        final FileDescriptor[] ends = Os.pipe();
        final FileInputStream in = new FileInputStream(ends[0]);
        final byte[] b = new byte[4];
        final Waiter<Integer> reader = new Waiter<>(() -> in.read(b));
        reader.thread.interrupt();
        reader.waits();
        final FileChannel other = new FileInputStream(ends[0]).getChannel();
        final Waiter<Integer> second = new Waiter<>(() -> other.read(ByteBuffer.allocate(4)));
        other.close();
        second.fails(AsynchronousCloseException.class, false);
        reader.waits();
        in.close();
        reader.waits();
        Os.write(ends[1], new byte[] {1, 2, 3}, 0, 3);
        same(reader.returns(), 3);
        same(b[2], (byte) 3);
        Os.close(ends[0]);
        Os.close(ends[1]);
    }

    /** Closed at any moment: just before the thread waits, too. */
    static void anyMoment() throws Exception {
        final FileDescriptor[] ends = Os.pipe();
        for (int round = 0; round < 300; round++) {
            final FileChannel source = new FileInputStream(ends[0]).getChannel();
            final CountDownLatch started = new CountDownLatch(1);
            final FutureTask<Integer> read = new FutureTask<>(() -> {
                started.countDown();
                return source.read(ByteBuffer.allocate(4));
            });
            final Thread thread = new Thread(read);
            thread.setDaemon(true);
            thread.start();
            started.await();
            for (final long end = System.nanoTime() + round % 50 * 4000L; System.nanoTime() < end;) Thread.onSpinWait();
            if (round % 2 == 0) source.close();
            else thread.interrupt();
            try {
                throw new AssertionError("returned " + read.get(10, TimeUnit.SECONDS));
            } catch (java.util.concurrent.ExecutionException e) {
                if (!(e.getCause() instanceof ClosedChannelException)) throw new AssertionError(e.getCause());
            }
        }
        Os.write(ends[1], new byte[] {5}, 0, 1);
        same(new FileInputStream(ends[0]).read(), 5);
        Os.close(ends[0]);
        Os.close(ends[1]);
    }
}
