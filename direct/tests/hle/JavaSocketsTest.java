import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.util.List;
import java.util.Random;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/**
 * What a thread that waits in read() or write() sees when another one shuts the
 * socket down, closes it, or the peer does something. The argument is the
 * library with the runtime's natives (java_sockets_test.cpp); without one it
 * tests the JDK alone, which passes on Linux:
 *   java JavaSocketsTest.java
 */
public class JavaSocketsTest {
    private static final int LIMIT_MS = 1500;
    private static final String WAITS = "still waits";
    /** Any exception that says that the socket is of no more use. */
    private static final String FAILS = "fails";
    private static int failures;

    private static final class Pair implements Closeable {
        final Socket a, b;
        final SocketChannel channel;
        final InputStream in;

        /** kind: "socket", "socket with a timeout" (which waits in another way) or "channel". */
        Pair(String kind) throws IOException {
            final InetAddress local = InetAddress.getLoopbackAddress();
            try (ServerSocketChannel listener = ServerSocketChannel.open().bind(new InetSocketAddress(local, 0))) {
                final int port = ((InetSocketAddress) listener.getLocalAddress()).getPort();
                channel = kind.equals("channel") ? SocketChannel.open(new InetSocketAddress(local, port)) : null;
                a = channel != null ? channel.socket() : new Socket(local, port);
                in = channel != null ? null : a.getInputStream();
                b = listener.accept().socket();
            }
            if (kind.endsWith("timeout")) {
                a.setSoTimeout(60_000);
                b.getOutputStream().write(1);
                read();  // from now on write() waits in the other way, too
            }
        }

        Object read() throws IOException {
            return channel != null ? channel.read(ByteBuffer.allocate(100)) : in.read(new byte[100]);
        }

        /** Until the socket is full, and then until something ends it. */
        Object fill() throws IOException {
            final byte[] data = new byte[1 << 16];
            for (;;) {
                if (channel != null) channel.write(ByteBuffer.wrap(data));
                else a.getOutputStream().write(data);
            }
        }

        /** Without TIME_WAIT: there are many of these. */
        void reset() throws IOException {
            b.setSoLinger(true, 0);
            b.close();
        }

        @Override
        public void close() throws IOException {
            b.close();
            a.close();
        }
    }

    private static String outcome(Future<Object> call) throws InterruptedException {
        try {
            return "" + call.get(LIMIT_MS, TimeUnit.MILLISECONDS);
        } catch (TimeoutException e) {
            return WAITS;
        } catch (ExecutionException e) {
            return e.getCause() instanceof IOException ? FAILS : "" + e.getCause();
        }
    }

    private static void check(String what, Object got, Object wanted) {
        if (got.equals(wanted)) return;
        ++failures;
        System.out.println("FAILED " + what + ": " + got + " instead of " + wanted);
    }

    private static void test(ExecutorService threads, String kind) throws Exception {
        try (Pair p = new Pair(kind)) {
            final Future<Object> read = threads.submit(p::read);
            Thread.sleep(100);
            p.a.shutdownInput();
            check(kind + ", shutdownInput: read()", outcome(read), "-1");
            p.a.getOutputStream().write(7);
            check(kind + ", shutdownInput: the peer still reads", p.b.getInputStream().read(), 7);
        }
        try (Pair p = new Pair(kind)) {
            final Future<Object> read = threads.submit(p::read), write = threads.submit(p::fill);
            Thread.sleep(300);
            p.a.shutdownOutput();
            check(kind + ", shutdownOutput: write()", outcome(write), FAILS);
            Thread.sleep(50);
            check(kind + ", shutdownOutput: read() goes on", read.isDone(), false);
            final byte[] data = new byte[1 << 16];
            long sent = 0;
            for (int n; (n = p.b.getInputStream().read(data)) >= 0; ) sent += n;
            check(kind + ", shutdownOutput: the peer gets what was sent, and the end", sent >= data.length, true);
            p.b.getOutputStream().write(new byte[3]);
            check(kind + ", shutdownOutput: read() of what comes later", outcome(read), "3");
        }
        try (Pair p = new Pair(kind)) {
            final Future<Object> read = threads.submit(p::read), write = threads.submit(p::fill);
            Thread.sleep(300);
            p.a.shutdownInput();
            Thread.sleep(50);
            check(kind + ", shutdownInput: write() goes on", write.isDone(), false);
            // (On Windows read() may have to wait until the one write() is through.)
            final byte[] data = new byte[1 << 16];
            for (long n = 0; n < 20_000_000; ) n += p.b.getInputStream().read(data);
            check(kind + ", shutdownInput while another thread writes: read()", outcome(read), "-1");
            p.a.close();
            check(kind + ", close: write()", outcome(write), FAILS);
        }
        final String[] ends = {"close", "reset by the peer", "end of the peer", "data"};
        final String[] outcomes = {FAILS, FAILS, "-1", "5"};
        for (int i = 0; i < ends.length; ++i) {
            try (Pair p = new Pair(kind)) {
                final Future<Object> read = threads.submit(p::read);
                Thread.sleep(50);
                if (i == 0) p.a.close();
                else if (i == 1) p.reset();
                else if (i == 2) p.b.close();
                else p.b.getOutputStream().write(new byte[5]);
                check(kind + ", " + ends[i] + ": read()", outcome(read), outcomes[i]);
            }
        }
    }

    private static void testTimeout() throws Exception {
        try (Pair p = new Pair("socket")) {
            p.a.setSoTimeout(200);
            final long start = System.nanoTime();
            Object got;
            try {
                got = p.read();
            } catch (SocketTimeoutException e) {
                got = "timeout";
            }
            final long ms = (System.nanoTime() - start) / 1_000_000;
            check("a timeout of 200 ms", got, "timeout");
            check("a timeout of 200 ms, " + ms + " ms", ms >= 199 && ms < 1000, true);
            p.b.getOutputStream().write(new byte[4]);
            check("read() after it", p.read(), 4);
        }
        try (ServerSocket listener = new ServerSocket(0, 1, InetAddress.getLoopbackAddress())) {
            listener.setSoTimeout(100);
            Object got;
            try {
                got = listener.accept();
            } catch (SocketTimeoutException e) {
                got = "timeout";
            }
            check("accept() with a timeout", got, "timeout");
        }
    }

    /** A shutdown at any moment ends the read. */
    private static void race(ExecutorService threads, long seed) throws Exception {
        final Random random = new Random(seed);
        final String[] kinds = {"socket", "socket with a timeout", "channel"};
        for (int i = 0; i < 600 && failures < 25; ++i) {
            final String kind = kinds[i % kinds.length];
            try (Pair p = new Pair(kind)) {
                final Future<Object> read = threads.submit(p::read);
                final long until = System.nanoTime() + random.nextInt(150_000);
                while (System.nanoTime() < until) Thread.onSpinWait();
                p.a.shutdownInput();
                check(kind + ", race " + i + " of seed " + seed, outcome(read), "-1");
                p.reset();
            }
        }
    }

    public static void main(String[] arguments) throws Exception {
        if (arguments.length > 0) System.load(arguments[0]);
        final ExecutorService threads = Executors.newCachedThreadPool(task -> {
            final Thread thread = new Thread(task);
            thread.setDaemon(true);
            return thread;
        });
        for (String kind : List.of("socket", "socket with a timeout", "channel")) test(threads, kind);
        testTimeout();
        race(threads, arguments.length > 1 ? Long.parseLong(arguments[1]) : 1);
        System.out.println("java sockets test: " + failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
