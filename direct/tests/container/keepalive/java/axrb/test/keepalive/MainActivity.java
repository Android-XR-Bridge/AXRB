package axrb.test.keepalive;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.KeyStore;
import java.util.Collections;
import java.util.concurrent.CountDownLatch;
import javax.net.ServerSocketFactory;
import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocketFactory;
import javax.net.ssl.TrustManagerFactory;

/**
 * What HttpURLConnection does with a connection after a request. Android's keeps the 5 used last for minutes, after
 * disconnect() too; the JDK's closes one after 5 seconds or by disconnect(). Each area reports "ok" or what went wrong.
 */
public class MainActivity extends Activity {
    /** Longer than the JDK keeps a connection. */
    private static final int PAUSE = 6000;

    private interface Test {
        void run() throws Exception;
    }

    private static Thread test(String name, Test test) {
        final Thread t = new Thread(() -> {
            String result = "ok";
            try {
                test.run();
            } catch (Throwable e) {
                result = e.toString();
                Log.e("Test", name, e);
            }
            Log.i("Test", "RESULT " + name + "=" + result);
        });
        t.start();
        return t;
    }

    private static void same(Object got, Object want) {
        if (!got.equals(want)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    /** One request with a body of `size` bytes (GET: none), which is sent while it is written if `streamed`. */
    private static void send(String scheme, Server server, String method, int size, boolean streamed) throws Exception {
        final HttpURLConnection c = (HttpURLConnection) new URL(scheme + "://127.0.0.1:" + server.port() + "/").openConnection();
        c.setReadTimeout(15000);
        c.setRequestMethod(method);
        if (size > 0) {
            c.setDoOutput(true);
            if (streamed) c.setFixedLengthStreamingMode(size);
            try (OutputStream out = c.getOutputStream()) {
                out.write(new byte[size]);
            }
        }
        try (InputStream in = c.getInputStream()) {
            same(in.read(), (int) 'o');
            same(in.read(), (int) 'k');
            same(in.read(), -1);
        }
    }

    private static void get(String scheme, Server server) throws Exception {
        send(scheme, server, "GET", 0, false);
    }

    /** A pause between two requests: one connection does for both. */
    private static void reused(String scheme, Server server) throws Exception {
        get(scheme, server);
        Thread.sleep(PAUSE);
        get(scheme, server);
        same(server.connections.get(), 1);
    }

    /** disconnect() after the answer, without closing its stream, as in the example in HttpURLConnection's documentation. */
    private static void disconnected(String scheme, Server server) throws Exception {
        for (int i = 0; i < 5; ++i) {
            final HttpURLConnection c = (HttpURLConnection) new URL(scheme + "://127.0.0.1:" + server.port() + "/").openConnection();
            try {
                final InputStream in = c.getInputStream();
                while (in.read() >= 0) {}
            } finally {
                c.disconnect();
            }
        }
        same(server.connections.get(), 1);
        // Not for a request that must not be repeated.
        send(scheme, server, "POST", 10, false);
        same(server.connections.get(), 2);
    }

    /** A connection belongs to the SSLSocketFactory and, after a pause, to the HostnameVerifier that made it. */
    private static void strangers(Server server, SSLContext context) throws Exception {
        final HostnameVerifier one = (host, session) -> true, two = (host, session) -> true, three = (host, session) -> true;
        final SSLSocketFactory factory = context.getSocketFactory();
        int connections = 0;
        // Who asks, new connections, pause. Without a pause the JDK does not look at the verifier; two's connection stays two's.
        for (Object[] c : new Object[][] {{one, factory, 1, PAUSE}, {one, factory, 0, PAUSE}, {two, factory, 1, 0},
                {two, context.getSocketFactory(), 1, 0}, {three, factory, 0, PAUSE}, {three, factory, 1, 0}}) {
            final HttpsURLConnection next = (HttpsURLConnection) new URL("https://127.0.0.1:" + server.port() + "/").openConnection();
            next.setHostnameVerifier((HostnameVerifier) c[0]);
            next.setSSLSocketFactory((SSLSocketFactory) c[1]);
            try (InputStream in = next.getInputStream()) {
                while (in.read() >= 0) {}
            }
            same(server.connections.get(), connections += (Integer) c[2]);
            Thread.sleep((Integer) c[3]);
        }
    }

    /** The server closes the connection in the pause: the second request arrives all the same, and once. */
    private static void closed(String scheme, Server server, String method, boolean streamed) throws Exception {
        get(scheme, server);
        Thread.sleep(PAUSE);
        same(server.open.get(), 0);
        send(scheme, server, method, 100000, streamed);
        same(server.requests.toString(), "[GET 0, " + method + " 100000]");
        same(server.connections.get(), 2);
    }

    private static void limits(ServerSocketFactory plain) throws Exception {
        // 7 requests to one server at the same time: 5 of the connections stay.
        final Server busy = new Server(plain, "", 0);
        busy.gate = new CountDownLatch(1);
        final Thread[] all = new Thread[7];
        for (int i = 0; i < all.length; ++i) all[i] = test("parallel_" + i, () -> get("http", busy));
        for (int i = 0; i < 200 && busy.requests.size() < all.length; ++i) Thread.sleep(50);
        busy.gate.countDown();
        for (Thread t : all) t.join();
        for (int i = 0; i < 100 && busy.open.get() > 5; ++i) Thread.sleep(20);
        same(busy.connections.get() + " " + busy.open.get(), "7 5");
        // Then one to each of 7 others: of all of them, the 5 used last stay.
        final Server[] others = new Server[7];
        for (int i = 0; i < others.length; ++i) {
            others[i] = new Server(plain, "", 0);
            get("http", others[i]);
            same(others[i].open.get(), 1);
        }
        String open = "";
        for (int i = 0; i < 300 && !open.equals("0 0011111"); ++i) {
            Thread.sleep(50);
            open = busy.open.get() + " ";
            for (Server s : others) open += s.open.get();
        }
        same(open, "0 0011111");
    }

    private void all() throws Exception {
        final KeyStore keys = KeyStore.getInstance("PKCS12"), trusted = KeyStore.getInstance("PKCS12");
        final char[] password = "password".toCharArray();
        try (InputStream in = getAssets().open("server.p12")) {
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
        HttpsURLConnection.setDefaultSSLSocketFactory(context.getSocketFactory());

        final ServerSocketFactory plain = ServerSocketFactory.getDefault(), tls = context.getServerSocketFactory();
        final Server http = new Server(plain, "", 0), https = new Server(tls, "Connection: keep-alive\r\n", 0);
        final Server named = new Server(plain, "Connection: keep-alive\r\nKeep-Alive: timeout=60\r\n", 0);
        final Server brief = new Server(plain, "Connection: keep-alive\r\nKeep-Alive: timeout=1\r\n", 0);
        final Server put = new Server(plain, "", 1000), puts = new Server(tls, "", 1000), post = new Server(plain, "", 1000);
        final Server posts = new Server(plain, "", 0), left = new Server(plain, "", 0), lefts = new Server(tls, "", 0), strange = new Server(tls, "", 0);
        // One after the other, so that never more than 5 connections, all the app may keep, have to last through a pause.
        together(test("disconnect", () -> disconnected("http", left)), test("disconnect_https", () -> disconnected("https", lefts)));
        together(
                test("http", () -> reused("http", http)),
                test("https", () -> reused("https", https)),
                test("post_after_pause", () -> {
                    get("http", posts);
                    Thread.sleep(PAUSE);
                    send("http", posts, "POST", 100, false);
                    same(posts.connections.get() + " " + posts.requests, "2 [GET 0, POST 100]");
                }),
                test("strangers", () -> strangers(strange, context)));
        together(
                test("named_time", () -> reused("http", named)),
                test("named_time_over", () -> {
                    get("http", brief);
                    Thread.sleep(PAUSE);
                    get("http", brief);
                    same(brief.connections.get(), 2);
                }),
                test("closed_put", () -> closed("http", put, "PUT", true)),
                test("closed_put_https", () -> closed("https", puts, "PUT", true)),
                test("closed_post", () -> closed("http", post, "POST", false)));
        together(test("limits", () -> limits(plain)));
    }

    private static void together(Thread... tests) throws InterruptedException {
        for (Thread t : tests) t.join();
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try {
                all();
            } catch (Exception e) {
                Log.e("Test", "setup", e);
            }
            runOnUiThread(this::finish);
        }).start();
    }
}
