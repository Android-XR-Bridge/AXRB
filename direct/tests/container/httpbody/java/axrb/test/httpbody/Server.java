package axrb.test.httpbody;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.GZIPOutputStream;
import javax.net.ServerSocketFactory;

/**
 * An HTTP/1.1 server on this machine. Its text is packed for whoever accepts gzip. The words of a path, separated
 * by slashes, change the answer: a number is its code; "chunked" and "close" (with the connection) say how the
 * body ends, else it has a Content-Length; "cut" ends the connection after half of it; "empty" has none; "wrong"
 * calls plain text gzip; "slow" sends half of it and the rest after `rest`; "to-..." redirects to "/...".
 */
final class Server {
    static final byte[] TEXT = text(), PACKED = pack(TEXT);

    final AtomicInteger connections = new AtomicInteger();
    /** "METHOD path Accept-Encoding" of every request. */
    final List<String> requests = Collections.synchronizedList(new ArrayList<>());
    volatile CountDownLatch rest;
    /** Requests on a connection that the server had ended. */
    final AtomicInteger late = new AtomicInteger();
    private final ServerSocket socket;

    Server(ServerSocketFactory factory) throws IOException {
        socket = factory.createServerSocket(0, 50, InetAddress.getByName("127.0.0.1"));
        start(() -> {
            while (true) {
                final Socket s = socket.accept();
                connections.incrementAndGet();
                start(() -> {
                    try (s) {
                        while (answer(new BufferedInputStream(s.getInputStream()), s.getOutputStream())) {}
                        s.shutdownOutput();
                        if (s.getInputStream().read() >= 0) late.incrementAndGet();
                    }
                });
            }
        });
    }

    int port() {
        return socket.getLocalPort();
    }

    private static byte[] text() {
        final StringBuilder text = new StringBuilder();
        for (int i = 0; text.length() < 100000; ++i) text.append("{\"id\":").append(i * 7919L % 100003).append(",\"name\":\"item ").append(i).append("\"}\n");
        return text.toString().getBytes();
    }

    private static byte[] pack(byte[] plain) {
        final ByteArrayOutputStream packed = new ByteArrayOutputStream();
        try (GZIPOutputStream out = new GZIPOutputStream(packed, 512, true)) {
            // Flushed in the middle, so that the first half can be unpacked without the other.
            out.write(plain, 0, plain.length / 2);
            out.flush();
            out.write(plain, plain.length / 2, plain.length - plain.length / 2);
        } catch (IOException e) {
            throw new AssertionError(e);
        }
        return packed.toByteArray();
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

    private boolean answer(InputStream in, OutputStream out) throws Exception {
        final String[] request = line(in).split(" ");
        String line, accepts = "-";
        int length = 0;
        while (!(line = line(in)).isEmpty()) {
            final String l = line.toLowerCase();
            if (l.startsWith("accept-encoding:")) accepts = l.substring(16).trim();
            if (l.startsWith("content-length:")) length = Integer.parseInt(l.substring(15).trim());
        }
        while (length-- > 0) if (in.read() < 0) throw new EOFException();
        requests.add(request[0] + " " + request[1] + " " + accepts);

        final List<String> words = Arrays.asList(request[1].substring(1).split("/"));
        final StringBuilder head = new StringBuilder();
        int code = 200;
        for (String w : words) {
            if (w.matches("\\d+")) code = Integer.parseInt(w);
            if (w.startsWith("to-")) head.append("Location: /").append(w.substring(3)).append("\r\n");
        }
        final boolean packed = accepts.contains("gzip"), chunked = words.contains("chunked"), close = words.contains("close");
        final boolean none = request[0].equals("HEAD") || code == 204 || code == 304;
        byte[] body = words.contains("empty") ? new byte[0] : packed && !words.contains("wrong") ? PACKED : TEXT;
        if (packed) head.append("Content-Encoding: gzip\r\n");
        if (chunked) head.append("Transfer-Encoding: chunked\r\n");
        else if (!close && code != 204) head.append("Content-Length: ").append(body.length).append("\r\n");
        if (close) head.append("Connection: close\r\n");
        out.write(("HTTP/1.1 " + code + " Text\r\nContent-Type: application/json\r\n" + head + "X-Last: end\r\n\r\n").getBytes());
        if (none) return true;
        // Two parts, each a chunk of its own.
        int middle = body.length / 2;
        if (packed && body == PACKED) middle = half();
        for (int part = 0; part < 2; ++part) {
            final int from = part == 0 ? 0 : middle, size = (part == 0 ? middle : body.length) - from;
            if (chunked && size > 0) out.write((Integer.toHexString(size) + "\r\n").getBytes());
            out.write(body, from, size);
            if (chunked && size > 0) out.write("\r\n".getBytes());
            out.flush();
            if (part == 0 && words.contains("cut")) return false;
            if (part == 0 && words.contains("slow")) rest.await();
        }
        if (chunked) out.write("0\r\n\r\n".getBytes());
        return !close;
    }

    /** Where the packed first half of the text ends: after its flush's empty block. */
    private static int half() {
        for (int i = 100; ; ++i) if (PACKED[i] == 0 && PACKED[i + 1] == 0 && PACKED[i + 2] == (byte) 0xff && PACKED[i + 3] == (byte) 0xff) return i + 4;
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
