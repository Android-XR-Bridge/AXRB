package axrb.test.httpbody;

import java.io.BufferedReader;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.ProtocolException;
import java.net.URL;
import java.security.KeyStore;
import java.util.Arrays;
import java.util.Collections;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.GZIPInputStream;
import javax.net.ServerSocketFactory;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLException;
import javax.net.ssl.TrustManagerFactory;

/** Android's rules: gzip is asked for and unpacked unseen, unless the app asks for an encoding or a range itself. */
final class Bodies {
    interface Report {
        void result(String name, String result);
    }

    private interface Test {
        void run() throws Exception;
    }

    private static final String TEXT = new String(Server.TEXT);
    /** This computer by another name (test_container.py); by its own, none is asked for gzip. */
    private static final String HOST = "server.test";

    private final Server server;
    private final String base;

    private Bodies(Server server, String scheme) {
        this.server = server;
        base = scheme + "://" + HOST + ":" + server.port() + "/";
    }

    static void run(InputStream key, Report report) throws Exception {
        final KeyStore keys = KeyStore.getInstance("PKCS12"), trusted = KeyStore.getInstance("PKCS12");
        final char[] password = "password".toCharArray();
        keys.load(key, password);
        trusted.load(null, null);
        trusted.setCertificateEntry("server", keys.getCertificate(Collections.list(keys.aliases()).get(0)));
        final KeyManagerFactory own = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        own.init(keys, password);
        final TrustManagerFactory others = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        others.init(trusted);
        final SSLContext context = SSLContext.getInstance("TLS");
        context.init(own.getKeyManagers(), others.getTrustManagers(), null);

        final Server http = new Server(ServerSocketFactory.getDefault()), https = new Server(context.getServerSocketFactory());
        test(report, "https", () -> tls(https, context));
        HttpsURLConnection.setDefaultSSLSocketFactory(context.getSocketFactory());
        HttpsURLConnection.setDefaultHostnameVerifier((host, session) -> host.equals(HOST) || host.equals("127.0.0.1"));
        for (Server s : new Server[] {http, https}) {
            final Bodies b = new Bodies(s, s == http ? "http" : "https");
            final String after = s == http ? "" : "_https";
            test(report, "unseen" + after, b::unseen);
            test(report, "app_asks" + after, b::appAsks);
            test(report, "no_body" + after, b::noBody);
            test(report, "errors" + after, b::errors);
            test(report, "redirects" + after, b::redirects);
            test(report, "ways_to_read" + after, b::waysToRead);
            test(report, "ways_to_ask" + after, b::waysToAsk);
            test(report, "broken" + after, b::broken);
            test(report, "cut_short" + after, b::cutShort);
            test(report, "local" + after, b::local);
            test(report, "reuse" + after, b::reuse);
            test(report, "disconnect" + after, b::disconnect);
            test(report, "slow" + after, b::slow);
        }
    }

    private static void test(Report report, String name, Test test) {
        String result = "ok";
        try {
            test.run();
        } catch (Throwable e) {
            result = e.toString();
            for (StackTraceElement t : e.getStackTrace()) {
                if (!t.getClassName().endsWith("Bodies") || t.getMethodName().equals("same")) continue;
                result += " at " + t.getMethodName() + ":" + t.getLineNumber();
                break;
            }
        }
        report.result(name, result);
    }

    private static void same(Object got, Object want) {
        if (got == null ? want != null : !got.equals(want)) throw new AssertionError("got <" + brief(got) + ">, want <" + brief(want) + ">");
    }

    private static String brief(Object value) {
        final String text = String.valueOf(value);
        return text.length() > 80 ? text.length() + " characters: " + text.substring(0, 40) : text;
    }

    private static void fails(Class<? extends Exception> how, Test test) throws Exception {
        try {
            test.run();
        } catch (Exception e) {
            if (!how.isInstance(e)) throw e;
            return;
        }
        throw new AssertionError("did not throw " + how.getName());
    }

    private static byte[] bytes(InputStream in) throws IOException {
        final ByteArrayOutputStream all = new ByteArrayOutputStream();
        final byte[] part = new byte[3000];
        for (int n; (n = in.read(part)) >= 0;) all.write(part, 0, n);
        return all.toByteArray();
    }

    private static String text(InputStream in) throws IOException {
        return new String(bytes(in));
    }

    private HttpURLConnection open(String path) throws IOException {
        final HttpURLConnection c = (HttpURLConnection) new URL(base + path).openConnection();
        c.setConnectTimeout(10000);
        c.setReadTimeout(10000);
        return c;
    }

    private String asked() {
        final String all = String.join(", ", server.requests);
        server.requests.clear();
        return all;
    }

    /** The app gets the text and nothing tells it that it came packed. */
    private void unseen() throws Exception {
        final HttpURLConnection c = open("plain");
        same(c.getContentLength(), -1);
        same(c.getResponseCode(), 200);
        same(c.getContentEncoding(), null);
        same(c.getHeaderField("content-length"), null);
        same(c.getHeaderFields().containsKey("Content-Encoding"), false);
        same(c.getContentType(), "application/json");
        String names = "";
        for (int i = 1; c.getHeaderFieldKey(i) != null; ++i) names += c.getHeaderFieldKey(i) + "=" + c.getHeaderField(i) + " ";
        same(names, "Content-Type=application/json X-Last=end ");
        same(c.getRequestProperty("Accept-Encoding"), null);
        same(c.getInputStream() == c.getInputStream(), true);
        same(text(c.getInputStream()), TEXT);
        same(c.getInputStream().read(), -1);
        same(asked(), "GET /plain gzip");
    }

    private void appAsks() throws Exception {
        HttpURLConnection c = open("plain");
        c.setRequestProperty("Accept-Encoding", "gzip");
        same(c.getContentEncoding(), "gzip");
        same(c.getContentLength(), Server.PACKED.length);
        final byte[] packed = bytes(c.getInputStream());
        same(Arrays.equals(packed, Server.PACKED), true);
        same(text(new GZIPInputStream(new ByteArrayInputStream(packed))), TEXT);
        same(c.getRequestProperty("Accept-Encoding"), "gzip");
        c = open("plain");
        c.setRequestProperty("accept-encoding", "identity");
        same(c.getContentLength(), TEXT.length());
        same(text(c.getInputStream()), TEXT);
        c = open("206");
        c.setRequestProperty("Range", "bytes=0-");
        same(c.getContentLength(), TEXT.length());
        same(text(c.getInputStream()), TEXT);
        same(asked(), "GET /plain gzip, GET /plain identity, GET /206 -");
    }

    private void noBody() throws Exception {
        final HttpURLConnection head = open("plain");
        head.setRequestMethod("HEAD");
        same(head.getContentLength(), TEXT.length());
        same(head.getInputStream().read(), -1);
        for (String path : new String[] {"204", "304", "empty", "empty/chunked", "empty/close"}) {
            final HttpURLConnection c = open(path);
            same(path + text(c.getInputStream()), path);
        }
        asked();
    }

    private void errors() throws Exception {
        for (String path : new String[] {"404", "500/chunked", "403/close"}) {
            final HttpURLConnection c = open(path);
            final int code = Integer.parseInt(path.split("/")[0]);
            fails(code == 404 ? FileNotFoundException.class : IOException.class, c::getInputStream);
            same(c.getResponseCode(), code);
            same(c.getContentEncoding(), null);
            same(text(c.getErrorStream()), TEXT);
        }
        final HttpURLConnection c = open("404");
        c.setRequestProperty("Accept-Encoding", "gzip");
        same(c.getResponseCode(), 404);
        same(bytes(c.getErrorStream()).length, Server.PACKED.length);
        same(open("plain").getErrorStream(), null);
        asked();
    }

    private void redirects() throws Exception {
        HttpURLConnection c = open("302/to-plain");
        same(text(c.getInputStream()), TEXT);
        same(c.getURL().getPath(), "/plain");
        same(asked(), "GET /302/to-plain gzip, GET /plain gzip");
        c = open("302/to-plain");
        c.setInstanceFollowRedirects(false);
        same(c.getResponseCode(), 302);
        same(c.getHeaderField("Location"), "/plain");
        same(text(c.getInputStream()), TEXT);
        same(asked(), "GET /302/to-plain gzip");
        // The JDK makes the request after a POST a GET with new headers.
        c = open("302/to-plain");
        c.setDoOutput(true);
        c.getOutputStream().write(1);
        same(text(c.getInputStream()), TEXT);
        same(c.getContentEncoding(), null);
        same(asked(), "POST /302/to-plain gzip, GET /plain gzip");
        c = open("302/to-plain");
        c.setRequestProperty("Accept-Encoding", "identity");
        same(text(c.getInputStream()), TEXT);
        same(asked(), "GET /302/to-plain identity, GET /plain identity");
    }

    private void waysToRead() throws Exception {
        for (String path : new String[] {"plain", "chunked", "close"}) {
            for (boolean packed : new boolean[] {true, false}) {
                HttpURLConnection c = open(path);
                if (!packed) c.setRequestProperty("Accept-Encoding", "identity");
                final StringBuilder all = new StringBuilder();
                try (InputStream in = c.getInputStream()) {
                    for (int b; (b = in.read()) >= 0;) all.append((char) b);
                }
                same(all.toString(), TEXT);
                c = open(path);
                if (!packed) c.setRequestProperty("Accept-Encoding", "identity");
                try (InputStream in = c.getInputStream()) {
                    long skipped = 0;
                    while (skipped < 90000) skipped += in.skip(90000 - skipped);
                    same(text(in), TEXT.substring(90000));
                }
            }
        }
        asked();
    }

    private void waysToAsk() throws Exception {
        HttpURLConnection c = open("plain");
        c.connect();
        same(text(c.getInputStream()), TEXT);
        c = open("plain");
        c.setUseCaches(false);
        same(text(c.getInputStream()), TEXT);
        c = open("plain");
        c.setDoOutput(true);
        c.setFixedLengthStreamingMode(3);
        try (OutputStream out = c.getOutputStream()) {
            out.write(new byte[3]);
        }
        same(text(c.getInputStream()), TEXT);
        same(asked(), "GET /plain gzip, GET /plain gzip, POST /plain gzip");
        same(text(new URL(base + "plain").openStream()), TEXT);
        asked();
    }

    /** Not gzip although the server says so, and packed text whose end is missing. */
    private void broken() throws Exception {
        for (String path : new String[] {"wrong", "wrong/chunked"}) same(text(open(path).getInputStream()), TEXT);
        for (String path : new String[] {"cut", "cut/chunked", "cut/close"}) {
            final HttpURLConnection c = open(path);
            same(c.getResponseCode(), 200);
            fails(IOException.class, () -> text(c.getInputStream()));
        }
        asked();
    }

    /** Plain text that ends before its Content-Length: the app gets what has come, then an error. */
    private void cutShort() throws Exception {
        final String half = TEXT.substring(0, TEXT.length() / 2);
        for (String path : new String[] {"cut", "404/cut", "cut/chunked"}) {
            final HttpURLConnection c = open(path);
            c.setRequestProperty("Accept-Encoding", "identity");
            final InputStream in = c.getResponseCode() == 404 ? c.getErrorStream() : c.getInputStream();
            same(new String(in.readNBytes(half.length())), half);
            for (int i = 0; i < 2; ++i) fails(path.equals("cut/chunked") ? IOException.class : ProtocolException.class, in::read);
            in.close();
        }
        // Without a length nobody can tell, and an app that has enough does not hear of it.
        final HttpURLConnection close = open("cut/close");
        close.setRequestProperty("Accept-Encoding", "identity");
        same(text(close.getInputStream()), half);
        final HttpURLConnection enough = open("cut");
        enough.setRequestProperty("Accept-Encoding", "identity");
        try (InputStream in = enough.getInputStream()) {
            same(new String(in.readNBytes(half.length())), half);
        }
        for (int i = 0; i < 5; ++i) same(text(open("plain").getInputStream()), TEXT);
        same(server.late.get(), 0);
        asked();
    }

    /** A server on this computer is not asked: packing would take longer than sending. */
    private void local() throws Exception {
        for (String host : new String[] {"127.0.0.1", "localhost"}) {
            final HttpURLConnection c = (HttpURLConnection) new URL(base.replace(HOST, host) + "plain").openConnection();
            same(c.getContentLength(), TEXT.length());
            same(text(c.getInputStream()), TEXT);
        }
        same(asked(), "GET /plain -, GET /plain -");
    }

    /** A body read to its end leaves its connection for the next request, also if nobody closes the stream. */
    private void reuse() throws Exception {
        text(open("plain").getInputStream());
        final int before = server.connections.get();
        for (int i = 0; i < 5; ++i) {
            text(open("plain").getInputStream());
            text(open("chunked").getInputStream());
            final HttpURLConnection error = open("404");
            same(error.getResponseCode(), 404);
            text(error.getErrorStream());
        }
        same(server.connections.get(), before);
        asked();
    }

    private void disconnect() throws Exception {
        for (String path : new String[] {"plain", "chunked"}) {
            final HttpURLConnection c = open(path);
            final InputStream in = c.getInputStream();
            same(in.read(), (int) '{');
            c.disconnect();
            fails(IOException.class, () -> text(in));
            in.close();
            same(text(open(path).getInputStream()), TEXT);
        }
        asked();
    }

    /** What the server has sent can be read before the rest is there. */
    private void slow() throws Exception {
        for (String path : new String[] {"slow", "slow/chunked"}) {
            server.rest = new CountDownLatch(1);
            final BufferedReader lines = new BufferedReader(new InputStreamReader(open(path).getInputStream()));
            final StringBuilder all = new StringBuilder();
            while (all.length() < TEXT.length() / 2 - 100) all.append(lines.readLine()).append('\n');
            server.rest.countDown();
            for (String line; (line = lines.readLine()) != null;) all.append(line).append('\n');
            same(all.toString(), TEXT);
        }
        asked();
    }

    /** The https connection an app gets: its factory, verifier and certificates. */
    private static void tls(Server server, SSLContext context) throws Exception {
        final URL url = new URL("https://" + HOST + ":" + server.port() + "/plain");
        final HttpsURLConnection stranger = (HttpsURLConnection) url.openConnection();
        fails(SSLException.class, stranger::getInputStream);  // nobody vouches for the certificate
        final HttpsURLConnection other = (HttpsURLConnection) url.openConnection();
        other.setSSLSocketFactory(context.getSocketFactory());
        fails(IOException.class, other::getInputStream);  // it is localhost's, not HOST's
        same(server.requests.isEmpty(), true);

        final AtomicInteger asked = new AtomicInteger();
        final HttpsURLConnection c = (HttpsURLConnection) url.openConnection();
        c.setSSLSocketFactory(context.getSocketFactory());
        c.setHostnameVerifier((host, session) -> host.equals(HOST) && asked.incrementAndGet() > 0);
        same(text(c.getInputStream()), TEXT);
        same(asked.get(), 1);
        same(c.getServerCertificates().length, 1);
        same(c.getCipherSuite().startsWith("TLS_"), true);
        same(String.join(", ", server.requests), "GET /plain gzip");
        server.requests.clear();
    }
}
