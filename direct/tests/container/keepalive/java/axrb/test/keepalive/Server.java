package axrb.test.keepalive;

import java.io.BufferedInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;
import javax.net.ServerSocketFactory;

/** An HTTP/1.1 server on this machine that answers everything with "ok" and counts its connections. */
final class Server {
    final AtomicInteger connections = new AtomicInteger(), open = new AtomicInteger();
    /** "METHOD bytes of the body" of every request. */
    final List<String> requests = Collections.synchronizedList(new ArrayList<>());
    /** Answers wait for it. */
    volatile CountDownLatch gate = new CountDownLatch(0);
    private final ServerSocket socket;
    private final String header;
    private final int patience;

    /** `header`: a line for every answer, or "". `patience`: closes a connection after so many ms without a request; 0: never. */
    Server(ServerSocketFactory factory, String header, int patience) throws IOException {
        socket = factory.createServerSocket(0, 50, InetAddress.getByName("127.0.0.1"));
        this.header = header;
        this.patience = patience;
        start(() -> {
            while (true) {
                final Socket s = socket.accept();
                connections.incrementAndGet();
                open.incrementAndGet();
                start(() -> {
                    try (s) {
                        serve(s);
                    } finally {
                        open.decrementAndGet();
                    }
                });
            }
        });
    }

    int port() {
        return socket.getLocalPort();
    }

    private interface Work {
        void run() throws Exception;
    }

    private static void start(Work work) {
        final Thread t = new Thread(() -> {
            try {
                work.run();
            } catch (Exception e) {
                // the other side is gone
            }
        });
        t.setDaemon(true);
        t.start();
    }

    private void serve(Socket s) throws Exception {
        final InputStream in = new BufferedInputStream(s.getInputStream());
        while (true) {
            String line;
            try {
                line = line(in);
            } catch (SocketTimeoutException e) {
                return;
            }
            final String method = line.split(" ")[0];
            int length = 0;
            boolean chunked = false;
            while (!(line = line(in)).isEmpty()) {
                final String l = line.toLowerCase();
                if (l.startsWith("content-length:")) length = Integer.parseInt(l.substring(15).trim());
                if (l.equals("transfer-encoding: chunked")) chunked = true;
            }
            int body = length;
            skip(in, length);
            while (chunked) {
                length = Integer.parseInt(line(in), 16);
                skip(in, length);
                line(in);
                body += length;
                chunked = length != 0;
            }
            requests.add(method + " " + body);
            gate.await();
            s.getOutputStream().write(("HTTP/1.1 200 OK\r\n" + header + "Content-Length: 2\r\n\r\nok").getBytes("US-ASCII"));
            s.setSoTimeout(patience);
        }
    }

    private static void skip(InputStream in, int n) throws IOException {
        while (n-- > 0) {
            if (in.read() < 0) throw new EOFException();
        }
    }

    private static String line(InputStream in) throws IOException {
        final StringBuilder text = new StringBuilder();
        for (int c; (c = in.read()) != '\n';) {
            if (c < 0) throw new EOFException();
            if (c != '\r') text.append((char) c);
        }
        return text.toString();
    }
}
