import java.io.BufferedInputStream;
import java.io.EOFException;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.net.Authenticator;
import java.net.CookieHandler;
import java.net.CookieManager;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.PasswordAuthentication;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URL;
import java.security.KeyStore;
import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Random;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;
import javax.net.ServerSocketFactory;
import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSession;
import javax.net.ssl.SSLSocketFactory;
import javax.net.ssl.TrustManagerFactory;

/**
 * Conversations of HttpURLConnection with servers that close connections at all sorts of moments, made up from a
 * seed. test_container.py runs it on a plain JVM with AXRB's java.base twice, with extra idle connections (see
 * KeepAliveCache) and without, and compares what the app got and how often the servers did it. The times are shortened:
 * a connection is extra after 0.4 s, not 5.
 *
 * usage: KeepAliveFuzz server.p12 SEED CONVERSATIONS
 */
public final class KeepAliveFuzz {
    private static final int SHORT = 400, LONG = 2000, PAUSE = 700;
    private static final int STEPS = 9;
    private static final boolean EXTRA = !"0".equals(System.getenv("AXRB_DIRECT_HTTP_KEEP_ALIVE"));

    private static SSLContext tls;
    private static final SSLSocketFactory[] factories = new SSLSocketFactory[2];
    private static final HostnameVerifier[] verifiers = {new Verifier(), new Verifier()};
    private static final AtomicInteger connections = new AtomicInteger(), hurried = new AtomicInteger();

    /** Lets every connection in and remembers which. The certificate is 127.0.0.1's, not localhost's, so it is always asked. */
    private static final class Verifier implements HostnameVerifier {
        static final Map<SSLSession, HostnameVerifier> LET_IN = Collections.synchronizedMap(new IdentityHashMap<>());

        @Override
        public boolean verify(String host, SSLSession session) {
            LET_IN.put(session, this);
            return true;
        }
    }

    /** Answers as each request's "X-Do" asks. */
    private static final class Server {
        final ServerSocket socket;
        /** How often it did what the request numbered so asked for. */
        final Map<String, AtomicInteger> done = new ConcurrentHashMap<>();
        /** The requests whose answer the app is through with, and how many connections will be closed after that. */
        final Map<String, CountDownLatch> over = new ConcurrentHashMap<>();
        final AtomicInteger closing = new AtomicInteger();

        Server(ServerSocketFactory factory) throws IOException {
            socket = factory.createServerSocket(0, 50, InetAddress.getByName("127.0.0.1"));
            start(() -> {
                while (true) {
                    final Socket s = socket.accept();
                    connections.incrementAndGet();
                    start(() -> {
                        try (s) {
                            final InputStream in = new BufferedInputStream(s.getInputStream());
                            for (int n = 1; answer(s, in, n); ++n) {}
                        }
                    });
                }
            });
        }

        private boolean answer(Socket s, InputStream in, int n) throws Exception {
            final String[] first = line(in).split(" ");
            String line, todo = "", number = "", headers = "";
            boolean known = false;
            int length = 0;
            boolean chunked = false;
            while (!(line = line(in)).isEmpty()) {
                final String[] h = line.split(": ", 2);
                headers += h[0] + (h[0].equals("Cookie") ? "=" + h[1] : "") + ",";
                switch (h[0].toLowerCase()) {
                    case "x-do" -> todo = h[1];
                    case "x-number" -> number = h[1];
                    case "content-length" -> length = Integer.parseInt(h[1]);
                    case "transfer-encoding" -> chunked = true;
                    case "authorization" -> known = true;
                }
            }
            final List<String> what = List.of(todo.split(" "));
            // As a server that gives up an idle connection when the next request is on its way.
            if (n > 1 && what.contains("gone")) return false;
            int body = length;
            in.skipNBytes(length);
            while (chunked) {
                length = Integer.parseInt(line(in), 16);
                in.skipNBytes(length);
                line(in);
                body += length;
                chunked = length != 0;
            }
            final boolean ask = what.contains("auth") && !known, move = what.contains("moved") && !first[1].endsWith("/moved");
            if (!ask && !move) done.computeIfAbsent(number, k -> new AtomicInteger()).incrementAndGet();
            if (n > 1 && what.contains("slow")) Thread.sleep(1200);
            // As a server that dies after it did what it was asked.
            if (n > 1 && what.contains("dies")) return false;

            int code = 200;
            for (String w : what) if (w.matches("\\d\\d\\d")) code = Integer.parseInt(w);
            if (move) code = 302;
            if (ask) code = 401;
            final boolean none = code == 204 || code == 304 || first[0].equals("HEAD");
            final byte[] text = ("answer to " + number + " " + first[0] + " " + body + " " + headers + " ").repeat(what.contains("long") ? 3000 : 1).getBytes();
            final StringBuilder head = new StringBuilder("HTTP/1.1 " + code + " Text\r\n");
            if (!number.startsWith("crowd")) head.append("Set-Cookie: last=" + number + "\r\n");  // the JDK is slow with thousands
            if (ask) head.append("WWW-Authenticate: Basic realm=\"" + number + "\"\r\n");
            if (move) head.append("Location: moved\r\n");
            final boolean close = what.contains("close");
            if (close) head.append("Connection: close\r\n");
            if (what.contains("named")) head.append("Connection: keep-alive\r\nKeep-Alive: timeout=1\r\n");
            if (what.contains("zero")) head.append("Connection: keep-alive\r\nKeep-Alive: timeout=0\r\n");
            if (what.contains("chunked")) head.append("Transfer-Encoding: chunked\r\n");
            else if (code != 204) head.append("Content-Length: ").append(text.length).append("\r\n");
            final String end = ask || move ? null : what.stream().filter(w -> w.matches("(fin|reset)\\d+")).findFirst().orElse(null);
            if (end != null) closing.incrementAndGet();
            try {
                final OutputStream out = s.getOutputStream();
                out.write((head + "\r\n").getBytes());
                if (!none && what.contains("chunked")) {
                    out.write((Integer.toHexString(text.length) + "\r\n").getBytes());
                    out.write(text);
                    out.write("\r\n0\r\n\r\n".getBytes());
                } else if (!none) {
                    out.write(text);
                }
                if (end == null) return !close;
                if (!end.equals("fin0")) {
                    over(number).await();
                    Thread.sleep(Integer.parseInt(end.replaceAll("\\D", "")));
                }
                if (end.startsWith("reset")) s.setSoLinger(true, 0);
                s.close();
                return false;
            } finally {
                if (end != null) closing.decrementAndGet();
            }
        }

        CountDownLatch over(String number) {
            return over.computeIfAbsent(number, k -> new CountDownLatch(1));
        }
    }

    private interface Work {
        void run() throws Exception;
    }

    private static Thread start(Work work) {
        final Thread t = new Thread(() -> {
            try {
                work.run();
            } catch (IOException | NumberFormatException e) {
                // the other side is gone
            } catch (Exception e) {
                e.printStackTrace();
            }
        });
        t.setDaemon(true);
        t.start();
        return t;
    }

    private static String line(InputStream in) throws IOException {
        final StringBuilder text = new StringBuilder();
        for (int c; (c = in.read()) != '\n';) {
            if (c < 0) throw new EOFException();
            if (c != '\r') text.append((char) c);
        }
        return text.toString();
    }

    private static String one(Random r, String... of) {
        return of[r.nextInt(of.length)];
    }

    /** One conversation; everything about it comes from `seed`. Prints a line per request. */
    private static void talk(long seed) throws Exception {
        final Random r = new Random(seed);
        final boolean https = r.nextInt(3) == 0;
        final Server server = new Server(https ? tls.getServerSocketFactory() : ServerSocketFactory.getDefault());
        final URL url = new URL((https ? "https" : "http") + "://localhost:" + server.socket.getLocalPort() + "/" + seed + "/");  // its cookies are its own
        final StringBuilder lines = new StringBuilder();
        boolean extra = false;
        for (int i = 0; i < STEPS; ++i) {
            final String number = seed + "." + i, method = one(r, "GET", "GET", "GET", "GET", "GET", "GET", "HEAD", "POST", "POST", "PUT", "DELETE");
            final String sent = method.equals("POST") || method.equals("PUT") ? one(r, "whole", "whole", "fixed", "chunked") : "";
            final int size = r.nextInt(3) == 0 ? 0 : r.nextInt(3) == 0 ? 70000 : r.nextInt(100), verifier = r.nextInt(5), factory = r.nextInt(8) == 0 ? 1 : 0;
            final int patience = r.nextInt(5) == 0 ? 1900 : r.nextBoolean() ? 0 : 20000;
            final String read = one(r, "all", "all", "all", "all", "part", "nothing"), end = one(r, "close", "close", "close and disconnect", "disconnect", "disconnect", "disconnect", "nothing");
            // Far enough from the times above for a busy computer. What happens at once is the same with and without extra connections only
            // if the connection is certainly back, or certainly closed.
            final int pause = r.nextInt(8) == 0 ? LONG + 700 : read.equals("all") && r.nextInt(3) == 0 ? 0 : PAUSE;
            final String kind = one(r, "", "", "", "", "", "chunked", "chunked", "named", "close", "zero");
            final String todo = one(r, "200", "200", "200", "204", "304", "404", "500") + " " + kind + " " + one(r, "", "long")
                    + " " + one(r, "", "", "", "", "gone", "dies", "slow") + " " + one(r, "", "", "", "", "", "", "auth", "moved") + (pause == 0 ? "" : " " + one(r, "", "", "", "", "", "", "", "", "", "fin0", "fin300", "fin600", "reset300", "reset600"));

            final HttpURLConnection c = (HttpURLConnection) url.openConnection();
            c.setRequestMethod(method);
            c.setReadTimeout(patience);
            c.setRequestProperty("X-Do", todo);
            c.setRequestProperty("X-Number", number);
            if (c instanceof HttpsURLConnection s) {
                s.setSSLSocketFactory(factories[factory]);
                s.setHostnameVerifier(verifier < 4 ? verifiers[verifier / 3] : new Verifier());
            }
            String result, wrong = "";
            try {
                if (!sent.isEmpty()) {
                    c.setDoOutput(true);
                    if (sent.equals("fixed")) c.setFixedLengthStreamingMode(size);
                    if (sent.equals("chunked")) c.setChunkedStreamingMode(1000);
                    try (OutputStream out = c.getOutputStream()) {
                        out.write(new byte[size]);
                    }
                }
                final int code = c.getResponseCode();
                result = "" + code;
                if (EXTRA && hurried(c)) {  // on an extra connection
                    hurried.incrementAndGet();
                    if (!method.equals("GET") && !method.equals("HEAD")) wrong += "hurried ";
                    if (c instanceof HttpsURLConnection s && stranger(s)) wrong += "stranger's ";
                }
                final InputStream in = code >= 400 ? c.getErrorStream() : c.getInputStream();
                if (in == null) result += " no stream";
                else if (read.equals("all")) result += " " + new String(in.readAllBytes()).hashCode();
                else if (read.equals("part")) result += " " + in.read();
                if (in != null && end.startsWith("close")) in.close();
                if (end.endsWith("disconnect")) c.disconnect();
            } catch (IOException e) {
                result = e.getClass().getSimpleName();
            }
            final AtomicInteger times = server.done.get(number);
            lines.append(String.join(";", number, https ? "https" : "http", method, sent + " " + size, read, end, todo, "timeout " + patience, "then " + pause,
                    result, "" + (times == null ? 0 : times.get()), extra ? "extra" : "", wrong)).append('\n');
            server.over(number).countDown();
            Thread.sleep(pause);
            // The server never gets to it if the app leaves a long answer unread.
            for (int waited = 0; server.closing.get() != 0 && waited < 200; ++waited) Thread.sleep(10);
            extra = (pause != 0 && !kind.equals("named")) || end.equals("disconnect");
        }
        synchronized (System.out) {
            System.out.print(lines);
        }
        server.socket.close();
    }

    /** One of many threads that ask the same servers, which close connections all the time. Every request must arrive once and get its own answer. */
    private static void crowd(long seed, Server[] servers) throws Exception {
        final Random r = new Random(seed);
        String wrong = "";
        for (int i = 0; i < 60; ++i) {
            final Server server = servers[r.nextInt(servers.length)];
            final String number = "crowd " + seed + "." + i, method = one(r, "GET", "GET", "POST");
            final HttpURLConnection c = (HttpURLConnection) new URL((server == servers[0] ? "https" : "http") + "://localhost:" + server.socket.getLocalPort() + "/" + number.replace(' ', '/') + "/").openConnection();
            c.setRequestProperty("X-Do", one(r, "", "long", "chunked", "long chunked") + " " + one(r, "", "", "", "fin0", "fin20", "fin300", "reset20", "reset300"));
            c.setRequestProperty("X-Number", number);
            if (c instanceof HttpsURLConnection s) {
                s.setSSLSocketFactory(factories[0]);
                s.setHostnameVerifier(verifiers[0]);
            }
            try {
                if (method.equals("POST")) {
                    c.setDoOutput(true);
                    c.getOutputStream().write(new byte[10]);
                }
                final String text = new String(c.getInputStream().readAllBytes());
                if (!text.startsWith("answer to " + number + " " + method)) wrong += number + " got " + text.substring(0, Math.min(60, text.length())) + "; ";
            } catch (IOException e) {
                wrong += number + " " + method + " " + e + "; ";
            }
            server.over(number).countDown();
            final AtomicInteger times = server.done.get(number);
            if (times == null || times.get() != 1) wrong += number + " " + method + " arrived " + times + " times; ";
            if (r.nextBoolean()) c.disconnect();
            if (r.nextInt(3) == 0) Thread.sleep(r.nextInt(900));
        }
        if (!wrong.isEmpty()) System.out.println("crowd: " + wrong);
    }

    /** The HttpClient of a request with a body in its answer, which is not yet read; else null. */
    private static Object client(HttpURLConnection c) throws Exception {
        final Object on = c instanceof HttpsURLConnection ? field(c.getClass(), "delegate").get(c) : c;
        return field(Class.forName("sun.net.www.protocol.http.HttpURLConnection"), "http").get(on);
    }

    /** Whether the connection was let in by another verifier than the request's. */
    private static boolean stranger(HttpsURLConnection c) throws Exception {
        final Object client = client(c);
        return client != null && Verifier.LET_IN.get(field(client.getClass(), "session").get(client)) != c.getHostnameVerifier();
    }

    /** Whether the connection breaks if what it sends is not confirmed at once. */
    private static boolean hurried(HttpURLConnection c) throws Exception {
        final Object client = client(c);
        if (client == null) return false;
        final Class<?> access = Class.forName("sun.net.www.http.SocketAccess");
        final Method socket = access.getDeclaredMethod("socket", Class.forName("sun.net.www.http.HttpClient")), get = access.getDeclaredMethod("get", Socket.class, int.class);
        socket.setAccessible(true);
        get.setAccessible(true);
        return get.invoke(null, socket.invoke(null, client), field(access, "PATIENCE").get(null)).equals(field(access, "SECOND").get(null));
    }

    private static Field field(Class<?> of, String name) throws Exception {
        final Field f = of.getDeclaredField(name);
        f.setAccessible(true);
        return f;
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

    public static void main(String[] args) throws Exception {
        final Class<?> cache = Class.forName("sun.net.www.http.KeepAliveCache");
        field(cache, "SHORT").setLong(null, SHORT);
        field(cache, "LONG").setLong(null, LONG);
        field(cache, "MOST_EXTRA").setInt(null, 1000);
        tls = context(args[0]);
        CookieHandler.setDefault(new CookieManager());
        Authenticator.setDefault(new Authenticator() {
            @Override
            protected PasswordAuthentication getPasswordAuthentication() {
                return new PasswordAuthentication("name", new char[] {'x'});
            }
        });
        for (int i = 0; i < factories.length; ++i) factories[i] = tls.getSocketFactory();
        final long seed = Long.parseLong(args[1]);
        final List<Thread> all = new ArrayList<>();
        for (int i = 0; i < Integer.parseInt(args[2]); ++i) {
            final long own = seed + i;
            all.add(start(() -> talk(own)));
            Thread.sleep(10);
        }
        final Server[] shared = {new Server(tls.getServerSocketFactory()), new Server(ServerSocketFactory.getDefault()), new Server(ServerSocketFactory.getDefault())};
        for (int i = 0; i < 24; ++i) {
            final long own = seed + i;
            all.add(start(() -> crowd(own, shared)));
        }
        for (Thread t : all) t.join();
        System.out.println("connections=" + connections + " hurried=" + hurried);
    }
}
