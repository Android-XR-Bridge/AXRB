import java.io.BufferedInputStream;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Authenticator;
import java.net.CacheRequest;
import java.net.CacheResponse;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.PasswordAuthentication;
import java.net.ResponseCache;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URI;
import java.net.URL;
import java.net.URLConnection;
import java.security.KeyStore;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Random;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.CRC32;
import java.util.zip.Deflater;
import java.util.zip.DeflaterOutputStream;
import java.util.zip.GZIPOutputStream;
import javax.net.ServerSocketFactory;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManagerFactory;

/**
 * Requests and answers of all sorts, made up from a seed. test_container.py runs it on a plain JVM with AXRB's java.base
 * twice, with gzip (see AndroidBody) and without, and compares what the app got. The servers are on this computer but
 * have another name, "server.test" (jdk.net.hosts.file), because none here is asked for gzip.
 *
 * usage: HttpBodyFuzz server.p12 SEED REQUESTS
 */
public final class HttpBodyFuzz {
    private static final boolean GZIP = !"0".equals(System.getenv("AXRB_DIRECT_HTTP_GZIP"));
    private static final int THREADS = 12;

    /** What each request was answered with in the end, and the Accept-Encoding of all that led there. */
    private static final Map<String, Answer> answers = new ConcurrentHashMap<>();
    private static final Map<String, List<String>> accepted = new ConcurrentHashMap<>();
    private static ServerSocket http, https;

    private static String one(Random r, String... of) {
        return of[r.nextInt(of.length)];
    }

    /** What a server answers. It depends on the path only, and on whether gzip is accepted. */
    private static final class Answer {
        final int code;
        final byte[] plain, sent;
        final String how, packing, framing, label;
        /** Not all of the body arrives, or not as it was. */
        final boolean broken;
        final int cut, length;
        final boolean slow;

        Answer(String path, boolean accepts, boolean last) throws IOException {
            final Random r = new Random(path.hashCode() * 7919L);
            framing = one(r, "length", "length", "length", "chunked", "chunked", "chunked", "close", "old", "long", "short", "twice");
            final double arrives = r.nextInt(10) == 0 ? r.nextDouble() : 1;
            slow = r.nextInt(15) == 0;
            final int kind = r.nextInt(last ? 26 : 34);
            code = kind < 16 ? 200 : new int[] {201, 203, 204, 206, 304, 400, 403, 404, 410, 503, 301, 302, 303, 307, 308, 401, 302, 401}[kind - 16];
            final String always = r.nextInt(8) == 0 ? one(r, "unasked", "unasked", "x-gzip", "deflate", "br", "gzip, gzip", "identity", "unlabelled") : null;
            final String asked = one(r, "gzip", "gzip", "gzip", "gzip", "gzip", "GZIP", "members", "garbage", "zeros", "names", "stored", "flushed", "refused", "false", "nothing", "bad sum", "bad size");
            packing = always != null ? always : accepts ? asked : "none";
            byte[] text = new byte[packing.equals("nothing") || asked.equals("nothing") || r.nextInt(12) == 0 ? 0 : 1 + r.nextInt(new int[] {10, 1000, 9000, 9000, 150000}[r.nextInt(5)])];
            if (r.nextInt(4) == 0) r.nextBytes(text);
            else for (int i = 0; i < text.length; ++i) text[i] = (byte) ("{\"id\": 1234567, \"name\": \"text\"}\n".charAt(i % 32) + (i % 97 == 0 ? r.nextInt(3) : 0));
            if (r.nextInt(12) == 0 && !asked.equals("false") && !asked.equals("nothing")) text = pack(text, 6, false);  // a file that is gzip itself
            plain = text;

            label = switch (packing) {
                case "none", "refused", "unlabelled" -> null;
                case "x-gzip", "deflate", "br", "gzip, gzip", "identity", "GZIP" -> packing;
                default -> "gzip";
            };
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            switch (packing) {
                case "none", "refused", "false", "identity" -> out.write(plain);
                case "nothing" -> {}
                case "members" -> {
                    for (int at = 0, next; at < plain.length || at == 0; at = next) {
                        next = Math.min(plain.length, at + 1 + r.nextInt(plain.length + 1));
                        out.write(pack(Arrays.copyOfRange(plain, at, next), 6, false));
                        if (plain.length == 0) break;
                    }
                }
                case "garbage", "zeros" -> {
                    out.write(pack(plain, 6, false));
                    final byte[] more = new byte[1 + r.nextInt(60)];
                    if (packing.equals("garbage")) Arrays.fill(more, (byte) 'x');
                    out.write(more);
                }
                case "names" -> {
                    // Every optional part of the header: a checksum, an extra field, a name and a comment.
                    final ByteArrayOutputStream head = new ByteArrayOutputStream();
                    head.write(new byte[] {0x1f, (byte) 0x8b, 8, 2 + 4 + 8 + 16, 1, 2, 3, 4, 0, 3, 5, 0, 1, 2, 3, 4, 5});
                    head.write("name\0comment\0".getBytes());
                    final CRC32 sum = new CRC32();
                    sum.update(head.toByteArray());
                    out.write(head.toByteArray());
                    out.write((int) sum.getValue());
                    out.write((int) sum.getValue() >> 8);
                    final byte[] rest = pack(plain, 9, false);
                    out.write(rest, 10, rest.length - 10);
                }
                case "stored" -> out.write(pack(plain, 0, false));
                case "flushed" -> out.write(pack(plain, 6, true));
                case "bad sum", "bad size" -> {
                    final byte[] bad = pack(plain, 6, false);
                    bad[bad.length - (packing.equals("bad sum") ? 7 : 3)] ^= 0x55;
                    out.write(bad);
                }
                case "gzip, gzip" -> out.write(pack(pack(plain, 6, false), 6, false));
                case "deflate" -> {
                    try (DeflaterOutputStream d = new DeflaterOutputStream(out)) {
                        d.write(plain);
                    }
                }
                default -> out.write(pack(plain, 6, false));
            }
            sent = out.toByteArray();
            cut = (int) (sent.length * arrives);
            broken = cut < sent.length || framing.equals("short") && sent.length > 1 || packing.startsWith("bad");
            length = framing.equals("long") ? sent.length + 5 : framing.equals("short") ? sent.length - sent.length / 2 : sent.length;
            how = code + " " + plain.length + " " + packing + " " + framing + (cut < sent.length ? " cut" : "") + (slow ? " slow" : "");
        }

        /** The body ends before the server's Content-Length, or before its last chunk. */
        boolean early() {
            return switch (framing) {
                case "close", "old" -> false;  // nobody can tell
                case "chunked", "twice" -> cut < sent.length;
                default -> cut < length;
            };
        }

        private static byte[] pack(byte[] plain, int level, boolean flush) throws IOException {
            final ByteArrayOutputStream packed = new ByteArrayOutputStream();
            try (GZIPOutputStream out = new GZIPOutputStream(packed, 512, flush) {{ def.setLevel(level); }}) {
                for (int at = 0; at < plain.length; at += 4000) {
                    out.write(plain, at, Math.min(4000, plain.length - at));
                    if (flush) out.flush();
                }
            }
            return packed.toByteArray();
        }

        /** False if the connection is over. */
        boolean send(OutputStream out, String next, boolean head, String realm) throws Exception {
            final StringBuilder h = new StringBuilder((framing.equals("old") ? "HTTP/1.0 " : "HTTP/1.1 ") + code + " Text\r\nX-Twice: a\r\nX-Twice: b\r\n");
            if (plain.length % 3 != 0) h.append("Content-Type: ").append(plain.length % 3 == 1 ? "text/plain" : "application/octet-stream").append("\r\n");
            if (code == 401) h.append("WWW-Authenticate: Basic realm=\"" + realm + "\"\r\n");
            else if (code / 100 == 3 && code != 304) h.append("Location: " + next + "\r\n");
            if (label != null) h.append("Content-Encoding: " + label + "\r\n");
            final boolean none = head || code == 204 || code == 304, chunked = framing.equals("chunked") || framing.equals("twice");
            if (chunked) h.append("Transfer-Encoding: chunked\r\n");
            // Not both with a length of 0: the JDK takes the last chunk for the next answer then.
            if (!framing.equals("close") && !framing.equals("old") && !framing.equals("chunked") && !(chunked && length == 0) && code != 204) h.append("Content-Length: " + length + "\r\n");
            final boolean close = !framing.equals("length") && !chunked;
            if (close) h.append("Connection: close\r\n");
            out.write((h + "\r\n").getBytes());
            if (none) return !close;
            final Random r = new Random(sent.length);
            for (int from = 0, to; from < cut; from = to) {
                to = Math.min(cut, slow || chunked ? from + 1 + r.nextInt(8000) : cut);
                if (chunked) out.write((Integer.toHexString(to - from) + (to % 5 == 0 ? ";name=value" : "") + "\r\n").getBytes());
                out.write(sent, from, to - from);
                if (chunked) out.write("\r\n".getBytes());
                if (slow) {
                    out.flush();
                    Thread.sleep(2);
                }
            }
            if (cut < sent.length) return false;
            if (chunked) out.write("0\r\n\r\n".getBytes());
            return !close;
        }
    }

    private interface Work {
        void run() throws Exception;
    }

    private static Thread start(Work work) {
        final Thread t = new Thread(() -> {
            try {
                work.run();
            } catch (IOException e) {
                // the other side is gone
            } catch (Exception e) {
                e.printStackTrace();
            }
        });
        t.setDaemon(true);
        t.start();
        return t;
    }

    private static ServerSocket serve(ServerSocketFactory factory) throws IOException {
        final ServerSocket socket = factory.createServerSocket(0, 50, InetAddress.getByName("127.0.0.1"));
        start(() -> {
            while (true) {
                final Socket s = socket.accept();
                start(() -> {
                    try (s) {
                        final InputStream in = new BufferedInputStream(s.getInputStream());
                        while (answer(in, s.getOutputStream())) {}
                    }
                });
            }
        });
        return socket;
    }

    /** Paths are /NUMBER/STEP; a redirect or a login leads to the next step. */
    private static boolean answer(InputStream in, OutputStream socket) throws Exception {
        final String[] first = line(in).split(" ");
        final String[] path = first[1].split("/");
        String line, accepts = "-";
        int length = 0, step = Integer.parseInt(path[2]);
        boolean chunked = false, login = false;
        while (!(line = line(in)).isEmpty()) {
            final String[] h = line.split(": *", 2);
            switch (h[0].toLowerCase()) {
                case "accept-encoding" -> accepts = h[1];
                case "content-length" -> length = Integer.parseInt(h[1]);
                case "transfer-encoding" -> chunked = true;
                case "authorization" -> login = true;
            }
        }
        in.skipNBytes(length);
        while (chunked) {
            length = Integer.parseInt(line(in), 16);
            in.skipNBytes(length);
            line(in);
            chunked = length != 0;
        }
        // One that was not asked for changes nothing. The JDK sends what it knows along if it has to write a request a
        // second time, as KeepAliveCache makes it do for all but GET and HEAD on a connection it has kept for longer.
        if (login && new Answer("/" + path[1] + "/" + step, accepts.contains("gzip"), step >= 3).code == 401) ++step;
        final Answer a = new Answer("/" + path[1] + "/" + step, accepts.contains("gzip"), step >= 3);
        accepted.computeIfAbsent(path[1], k -> Collections.synchronizedList(new ArrayList<>())).add(accepts);
        answers.put(path[1], a);
        final ByteArrayOutputStream together = new ByteArrayOutputStream();
        final OutputStream out = a.slow ? socket : together;
        final boolean more = a.send(out, "/" + path[1] + "/" + (step + 1), first[0].equals("HEAD"), first[1]);
        together.writeTo(socket);
        socket.flush();
        return more;
    }

    private static String line(InputStream in) throws IOException {
        final StringBuilder text = new StringBuilder();
        for (int c; (c = in.read()) != '\n';) {
            if (c < 0) throw new EOFException();
            if (c != '\r') text.append((char) c);
        }
        return text.toString();
    }

    private static String brief(byte[] bytes) {
        return bytes.length + ":" + Arrays.hashCode(bytes);
    }

    /** One request; everything about it comes from its number. Returns its line. */
    private static String request(int number, boolean cached) throws Exception {
        final Random r = new Random(number * 104729L);
        final boolean tls = r.nextInt(4) == 0;
        final String host = one(r, "server.test", "server.test", "server.test", "server.test", "server.test", "server.test", "server.test", "server.test", "server.test", "server.test", "server.test", "127.0.0.1", "localhost");
        final String method = cached ? "GET" : one(r, "GET", "GET", "GET", "GET", "GET", "GET", "GET", "POST", "POST", "PUT", "DELETE", "HEAD");
        final String encoding = one(r, null, null, null, null, null, null, null, null, null, null, null, null, "gzip", "gzip", "identity", "");
        final String range = r.nextInt(12) == 0 ? "bytes=0-" : null;
        final boolean caches = r.nextInt(4) != 0;
        final String way = one(r, "stream", "stream", "code", "code", "content");
        final String read = one(r, "all", "all", "all", "bytes", "pieces", "pieces", "skip", "lines", "part", "none");
        final String end = one(r, "close", "close", "close", "disconnect", "nothing");
        String how = (tls ? "https " : "http ") + host + " " + method;

        final HttpURLConnection c = (HttpURLConnection) new URL((tls ? "https://" : "http://") + host + ":" + (tls ? https : http).getLocalPort() + "/" + number + "/0").openConnection();
        c.setConnectTimeout(30000);
        c.setReadTimeout(30000);
        c.setRequestMethod(method);
        c.setUseCaches(caches);
        if (encoding != null) c.setRequestProperty(r.nextBoolean() ? "Accept-Encoding" : "accept-encoding", encoding);
        if (range != null) c.setRequestProperty("Range", range);
        if (r.nextInt(10) == 0) c.setInstanceFollowRedirects(false);
        how += " " + encoding + " " + range + " " + way + " " + read + " " + end;

        String wrong = "", fails = "", got = "", last = "";
        try {
            if (method.equals("POST") || method.equals("PUT")) {
                final int size = r.nextInt(3000), streamed = r.nextInt(4);
                c.setDoOutput(true);
                if (streamed == 0) c.setFixedLengthStreamingMode(size);
                if (streamed == 1) c.setChunkedStreamingMode(100);
                try (OutputStream out = c.getOutputStream()) {
                    out.write(new byte[size]);
                }
            } else if (r.nextInt(4) == 0) {
                c.connect();
            }
            // In any order, and as in the map of all of them.
            for (int i = r.nextInt(4); i > 0; --i) {
                final String name = one(r, "Content-Encoding", "Content-Length", "Content-Type", "X-Twice"), value = c.getHeaderField(name);
                final List<String> all = c.getHeaderFields().getOrDefault(name, List.of());
                if (value == null ? !all.isEmpty() : !all.contains(value)) wrong += name + " is " + value + " and " + all + " ";
            }
            InputStream in = null;
            if (way.equals("code")) {
                in = c.getResponseCode() >= 400 ? c.getErrorStream() : c.getInputStream();
            } else {
                try {
                    in = way.equals("stream") ? c.getInputStream() : c.getContent() instanceof InputStream content ? content : null;
                    if (way.equals("stream") && c.getInputStream() != in) wrong += "another stream ";
                } catch (IOException e) {
                    fails = name(e);
                    in = c.getErrorStream();
                }
            }
            if (in == null) {
                last = "no stream";
            } else {
                final ByteArrayOutputStream body = new ByteArrayOutputStream();
                try {
                    read(in, read, r, body);
                    last = "end";
                } catch (IOException e) {
                    last = name(e);
                }
                got = brief(body.toByteArray());
                final Answer sent = answers.get("" + number);
                if (!cached && !read.equals("skip") && !startsWith(sent.plain, body.toByteArray()) && !startsWith(sent.sent, body.toByteArray())) wrong += "not what was sent ";
                if (end.equals("close")) in.close();
            }
        } catch (IOException e) {
            fails = name(e) + " at once";
        }

        final Map<String, List<String>> headers = new TreeMap<>();
        for (Map.Entry<String, List<String>> h : c.getHeaderFields().entrySet()) headers.put(h.getKey() == null ? "" : h.getKey(), h.getValue());
        int code = -1;
        try {
            code = c.getResponseCode();
        } catch (IOException e) {
            if (fails.isEmpty()) fails = name(e) + " in the end";
        }
        final long length = c.getContentLengthLong();
        if (!headers.getOrDefault("Content-Length", List.of("-1")).get(0).equals("" + length)) wrong += "getContentLengthLong " + length + " ";
        if (end.equals("disconnect")) c.disconnect();
        final String property = c.getRequestProperty("Accept-Encoding");  // the JDK forgets the app's in some redirects
        if (property != null && !property.equals(encoding)) wrong += "getRequestProperty " + property + " ";
        final boolean asks = GZIP && host.equals("server.test") && !method.equals("HEAD") && encoding == null && range == null && !(cached && caches);
        final List<String> accepts = accepted.getOrDefault("" + number, List.of("nothing"));
        if (!accepts.get(0).equals(asks ? "gzip" : encoding == null ? "-" : encoding)) wrong += "asked for " + accepts + " ";
        if (asks && !accepts.stream().allMatch("gzip"::equals)) wrong += "asked for " + accepts + " ";

        final Answer a = answers.get("" + number);
        if (a == null) return String.join(";", "" + number, how, "", "", "", read, "", "" + code, fails, got, last, "", wrong + "no answer");
        final boolean hidden = asks && a.label != null && a.label.equalsIgnoreCase("gzip");
        // With another code, the server's last answer was a redirect to one that came from the cache.
        final boolean early = a.early() && a.code == code && !method.equals("HEAD") && code != 204 && code != 304;
        // What the whole answer is unpacked, as far as this request reads it.
        final ByteArrayOutputStream plain = new ByteArrayOutputStream();
        if (!got.isEmpty() && code != 204 && code != 304) read(new ByteArrayInputStream(a.plain), read, new Random(number), plain);
        // An error if and only if something is missing where the app has read to, or a gzip body is bad. What follows
        // one is not its text. A server may send more than it has announced.
        final boolean enough = read.equals("none") || read.equals("part") && got.startsWith("500:")
                || hidden && (a.packing.equals("garbage") || a.packing.equals("zeros")) && got.equals(brief(plain.toByteArray()));
        if (early && last.equals("end") && !enough) wrong += "a part for the whole ";
        if (!early && !(hidden && a.broken) && !last.isEmpty() && !last.equals("end") && !last.equals("no stream")) wrong += "an error at the end ";
        return String.join(";", "" + number, how, a.how, early ? "early" : a.broken ? "broken" : "whole", hidden ? "hidden" : "", read, brief(plain.toByteArray()), "" + code, fails, got, last, headers.toString().replace(';', ','), wrong);
    }

    private static String name(IOException e) {
        return e.getClass().getSimpleName() + " " + String.valueOf(e.getMessage()).replaceAll(":\\d+/", "/");
    }

    private static boolean startsWith(byte[] all, byte[] start) {
        return start.length <= all.length && Arrays.equals(all, 0, start.length, start, 0, start.length);
    }

    private static void read(InputStream in, String how, Random r, OutputStream body) throws IOException {
        switch (how) {
            case "all" -> {
                for (int b; (b = in.read()) >= 0;) {
                    body.write(b);
                    in.transferTo(body);
                }
            }
            case "bytes" -> {
                for (int b, n = 0; (b = in.read()) >= 0;) {
                    body.write(b);
                    if (++n == 3000) in.transferTo(body);
                }
            }
            case "pieces" -> {
                final byte[] piece = new byte[20000];
                for (int n; (n = in.read(piece, 0, 1 + r.nextInt(piece.length))) >= 0;) body.write(piece, 0, n);
            }
            case "skip" -> {
                // Always the same bytes, however many each skip() takes.
                for (long left = 700, n; left > 0; left -= n) {
                    n = in.skip(left);
                    if (n == 0) {
                        if (in.read() < 0) break;
                        n = 1;
                    }
                }
                in.transferTo(body);
            }
            case "lines" -> {
                final BufferedInputStream lines = new BufferedInputStream(in, 100);
                for (int b; (b = lines.read()) >= 0;) body.write(b);
            }
            case "part" -> body.write(in.readNBytes(500));
        }
    }

    /** Keeps everything it is given. */
    private static final class Cache extends ResponseCache {
        final Map<URI, CacheResponse> kept = new ConcurrentHashMap<>();
        final AtomicInteger used = new AtomicInteger();

        @Override
        public CacheResponse get(URI uri, String method, Map<String, List<String>> headers) {
            final CacheResponse found = kept.get(uri);
            if (found != null) used.incrementAndGet();
            return found;
        }

        @Override
        public CacheRequest put(URI uri, URLConnection from) {
            final Map<String, List<String>> headers = from.getHeaderFields();
            return new CacheRequest() {
                @Override
                public OutputStream getBody() {
                    return new ByteArrayOutputStream() {
                        @Override
                        public void close() {
                            final byte[] body = toByteArray();
                            kept.put(uri, new CacheResponse() {
                                @Override
                                public Map<String, List<String>> getHeaders() {
                                    return headers;
                                }

                                @Override
                                public InputStream getBody() {
                                    return new ByteArrayInputStream(body);
                                }
                            });
                        }
                    };
                }

                @Override
                public void abort() {}
            };
        }
    }

    private static SSLContext context(String file) throws Exception {
        final KeyStore keys = KeyStore.getInstance("PKCS12"), trusted = KeyStore.getInstance("PKCS12");
        final char[] password = "password".toCharArray();
        try (InputStream in = new FileInputStream(file)) {
            keys.load(in, password);
        }
        trusted.load(null, null);
        trusted.setCertificateEntry("server", keys.getCertificate(Collections.list(keys.aliases()).get(0)));
        final KeyManagerFactory own = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        own.init(keys, password);
        final TrustManagerFactory others = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        others.init(trusted);
        final SSLContext context = SSLContext.getInstance("TLS");
        context.init(own.getKeyManagers(), others.getTrustManagers(), null);
        return context;
    }

    private static void all(int from, int to, boolean cached) throws InterruptedException {
        final AtomicInteger next = new AtomicInteger(from);
        final List<Thread> threads = new ArrayList<>();
        for (int i = 0; i < THREADS; ++i) {
            threads.add(start(() -> {
                final StringBuilder lines = new StringBuilder();
                for (int n; (n = next.getAndIncrement()) < to;) {
                    lines.append(request(n, cached)).append('\n');
                    if (cached) lines.append("again ").append(request(n, true)).append('\n');
                }
                synchronized (System.out) {
                    System.out.print(lines);
                }
            }));
        }
        for (Thread t : threads) t.join();
    }

    public static void main(String[] args) throws Exception {
        final SSLContext tls = context(args[0]);
        HttpsURLConnection.setDefaultSSLSocketFactory(tls.getSocketFactory());
        HttpsURLConnection.setDefaultHostnameVerifier((host, session) -> true);
        Authenticator.setDefault(new Authenticator() {
            @Override
            protected PasswordAuthentication getPasswordAuthentication() {
                return new PasswordAuthentication("name", new char[] {'x'});
            }
        });
        http = serve(ServerSocketFactory.getDefault());
        https = serve(tls.getServerSocketFactory());
        final int seed = Integer.parseInt(args[1]), requests = Integer.parseInt(args[2]), cached = requests / 10;
        all(seed, seed + requests - cached, false);
        final Cache cache = new Cache();
        ResponseCache.setDefault(cache);
        all(seed + requests - cached, seed + requests, true);
        System.out.println("from the cache: " + cache.used);
    }
}
