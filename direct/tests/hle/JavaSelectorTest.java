import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.util.ArrayList;
import java.util.List;
import java.util.Random;

/**
 * A Selector and channels whose own input or output is shut down, before
 * select() or while it waits: compared with a model of what Linux does. The
 * argument is the library with the runtime's natives (java_sockets_test.cpp);
 * without one it tests the JDK alone, which passes on Linux:
 *   java JavaSelectorTest.java
 */
public class JavaSelectorTest {
    private static final int R = SelectionKey.OP_READ, W = SelectionKey.OP_WRITE;
    private static int failures;
    private static ServerSocketChannel listener;

    private static void check(String what, Object got, Object wanted) {
        if (got.equals(wanted)) return;
        if (++failures <= 30) System.out.println("FAILED " + what + ": " + got + " instead of " + wanted);
    }

    private static final class Pair {
        final SocketChannel a, b;
        SelectionKey key;
        String history = "";
        int unread;
        boolean full, inputShut, outputShut, peerEnded;

        Pair() throws IOException {
            a = SocketChannel.open(listener.getLocalAddress());
            b = listener.accept();
            a.configureBlocking(false);
        }

        int ready() {
            return (inputShut || unread > 0 || peerEnded ? R : 0) | (outputShut || !full ? W : 0);
        }

        void fill() throws Exception {
            final ByteBuffer data = ByteBuffer.allocate(1 << 16);
            // (Some goes on into the peer's buffer for a moment.)
            for (int pause = 0; pause < 3; ++pause) {
                while (a.write(data) > 0) data.clear();
                data.clear();
                Thread.sleep(10);
            }
            full = true;
        }

        void close() throws IOException {
            b.socket().setSoLinger(true, 0);  // no TIME_WAIT
            b.close();
            a.close();
        }
    }

    private static String text(int ops) {
        return ops == 0 ? "nothing" : ((ops & R) != 0 ? "R" : "") + ((ops & W) != 0 ? "W" : "");
    }

    /**
     * One thread: random calls, and after each what both selectors find. (Each
     * channel has one of them. With two, Windows loses events.)
     */
    private static void testModel(long seed, int steps) throws Exception {
        final Random random = new Random(seed);
        final Selector[] selectors = {Selector.open(), Selector.open()};
        final List<Pair> pairs = new ArrayList<>();
        for (int step = 0; step < steps && failures < 10; ++step) {
            if (pairs.size() < 6) {
                pairs.add(new Pair());
                continue;
            }
            final int at = random.nextInt(pairs.size());
            final Pair p = pairs.get(at);
            final Selector own = selectors[at % 2];
            switch (random.nextInt(10)) {
                case 0 -> {
                    // Two other matters on Windows: what becomes of unread data
                    // then, and that a full channel counts as ready to write.
                    if (p.unread > 0 || p.full && !p.outputShut) break;
                    p.a.shutdownInput();
                    p.inputShut = true;
                    p.history += " shutdownInput";
                }
                case 1 -> {
                    p.a.shutdownOutput();
                    p.outputShut = true;
                    p.history += " shutdownOutput";
                }
                case 2 -> {
                    if (p.inputShut || p.peerEnded) break;
                    p.b.write(ByteBuffer.allocate(5));
                    p.unread += 5;
                    p.history += " data";
                }
                case 3 -> {
                    if (p.inputShut || p.peerEnded) break;
                    p.b.shutdownOutput();
                    p.peerEnded = true;
                    p.history += " peer.shutdownOutput";
                }
                case 4 -> {
                    final int n = p.a.read(ByteBuffer.allocate(100));
                    check("read() after" + p.history, n, p.inputShut || p.unread == 0 && p.peerEnded ? -1 : p.unread);
                    p.unread = 0;
                    p.history += " read";
                }
                case 5 -> {
                    if (p.outputShut || p.full || p.inputShut || random.nextInt(3) > 0) break;
                    p.fill();
                    p.history += " fill";
                }
                case 6 -> {
                    p.close();
                    pairs.set(at, new Pair());  // often with the same handle
                }
                case 7 -> {
                    if (p.key == null) break;
                    p.key.cancel();
                    own.selectNow();
                    p.key = null;
                    p.history += " cancel";
                }
                default -> {
                    final int ops = (random.nextBoolean() ? W : 0) | (random.nextBoolean() ? R : 0);
                    if (p.key == null) p.key = p.a.register(own, ops);
                    else p.key.interestOps(ops);
                    p.history += " interest=" + text(ops);
                }
            }
            for (Selector selector : selectors) {
                // Data and the peer's end take a moment.
                for (int tries = 0; ; ++tries) {
                    selector.selectedKeys().clear();
                    selector.selectNow();
                    String wrong = null;
                    for (Pair q : pairs) {
                        final SelectionKey key = q.key;
                        if (key == null || key.selector() != selector) continue;
                        final int wanted = q.ready() & key.interestOps(), got = selector.selectedKeys().contains(key) ? key.readyOps() : 0;
                        if (got != wanted) wrong = "after" + q.history + ": " + text(got) + " instead of " + text(wanted);
                    }
                    if (wrong == null) break;
                    if (tries < 100) {
                        Thread.sleep(1 + tries / 10);
                        continue;
                    }
                    ++failures;
                    System.out.println("FAILED seed " + seed + " step " + step + ": " + wrong);
                    break;
                }
            }
        }
        for (Pair p : pairs) p.close();
        for (Selector s : selectors) s.close();
    }

    /** Another thread shuts the channel down at any moment. */
    private static void testWaiting(long seed, int rounds) throws Exception {
        final Random random = new Random(seed);
        Selector selector = Selector.open();
        for (int round = 0; round < rounds && failures < 10; ++round) {
            if (random.nextInt(20) == 0) {
                selector.close();
                selector = Selector.open();
            }
            final Pair p = new Pair();
            final boolean input = random.nextInt(4) > 0;
            if (!input) p.fill();
            final SelectionKey key = p.a.register(selector, input ? R : W);
            final int delay = random.nextInt(round % 10 == 0 ? 20_000_000 : 200_000);
            final Thread other = new Thread(() -> {
                final long until = System.nanoTime() + delay;
                while (System.nanoTime() < until) Thread.onSpinWait();
                try {
                    if (input) p.a.shutdownInput();
                    else p.a.shutdownOutput();
                } catch (IOException e) {
                    check("shutdown", e, "");
                }
            });
            other.start();
            final long start = System.nanoTime();
            final int found = selector.select(random.nextBoolean() ? 3000 : 100_000);
            final String what = (input ? "shutdownInput" : "shutdownOutput") + " in round " + round + " of seed " + seed;
            check("select() with " + what, found, 1);
            check("select() with " + what + " is late", System.nanoTime() - start > 1_500_000_000L, false);
            check("the key with " + what, text(key.readyOps()), input ? "R" : "W");
            other.join();
            selector.selectedKeys().clear();
            check("select() again with " + what, selector.selectNow(), 1);
            // A channel that waits for nothing is not found, and ends no wait.
            selector.selectedKeys().clear();
            if (round % 10 == 0) {
                key.interestOps(0);
                final long from = System.nanoTime();
                check("select() without interest", selector.select(20), 0);
                check("select() without interest ends early", System.nanoTime() - from < 15_000_000, false);
            }
            p.close();
            selector.selectNow();
        }
        selector.close();
    }

    /** What did wake a selector still does. */
    private static void testOthers() throws Exception {
        try (Selector selector = Selector.open()) {
            final Pair p = new Pair();
            p.a.shutdownOutput();
            p.a.register(selector, R);
            long start = System.nanoTime();
            check("select(100)", selector.select(100), 0);
            check("select(100) lasts", System.nanoTime() - start >= 95_000_000, true);
            selector.wakeup();
            check("select() after wakeup()", selector.select(3000), 0);
            p.b.write(ByteBuffer.allocate(1));
            check("select() with data", selector.select(3000), 1);
            p.close();
        }
    }

    public static void main(String[] arguments) throws Exception {
        if (arguments.length > 0) System.load(arguments[0]);
        final long seed = arguments.length > 1 ? Long.parseLong(arguments[1]) : 1;
        listener = ServerSocketChannel.open().bind(new InetSocketAddress(InetAddress.getLoopbackAddress(), 0));
        testOthers();
        for (int i = 0; i < 10; ++i) testModel(seed * 100 + i, 300);
        testWaiting(seed, 400);
        System.out.println("java selector test: " + failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
