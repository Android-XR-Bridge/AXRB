package sun.net.www.http;

import java.io.BufferedOutputStream;
import java.io.FilterOutputStream;
import java.io.IOException;
import java.io.PrintStream;
import java.net.Socket;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.WeakHashMap;
import java.util.concurrent.locks.ReentrantLock;
import jdk.internal.misc.InnocuousThread;

/**
 * The idle connections of HttpURLConnection, in place of the JDK's class of this name. The JDK closes a connection
 * after 5 seconds without a request, unless the server names a time, and when the app calls disconnect(). Android
 * keeps the 5 used last for 5 minutes, after disconnect() too, and a request on one of them saves the round trips
 * of a new connection.
 *
 * What the JDK keeps is kept and used as in the JDK. A connection that only Android would still have is "extra" here.
 * A request must not fare worse on it than on the new connection it had without this class:
 *  - Only GET and HEAD go over it, which can be repeated if the connection breaks, and over https only with the
 *    HostnameVerifier that let the connection in.
 *  - If the server has closed it, the socket says so.
 *  - If a router has forgotten it, nobody says so. Probes find that while it is idle, and keep most routers from
 *    forgetting. Else nobody confirms the request within a second, and HttpClient repeats it on a new connection.
 * There are none if the system or the JDK lacks what this needs, or with AXRB_DIRECT_HTTP_KEEP_ALIVE=0.
 */
public class KeepAliveCache implements Runnable {
    private static long SHORT = 5_000, LONG = 300_000;  // ms; KeepAliveFuzz has times and a limit of its own
    private static int MOST_EXTRA = 5;

    /** An idle connection. */
    private static final class Idle {
        final String protocol, host;
        final int port;
        final Object factory;
        final HttpClient client;
        /** The HostnameVerifier that let it in; null for http. */
        final Object verifier;
        final long since = System.currentTimeMillis();
        /** How long the JDK keeps it, and Android. */
        final long time, most;
        /** The app has called disconnect(), for which the JDK closes it. */
        boolean disconnected;
        boolean probed;

        Idle(URL url, Object factory, HttpClient client, Object verifier) {
            protocol = url.getProtocol();
            host = url.getHost();
            port = url.getPort();
            this.factory = factory;
            this.client = client;
            this.verifier = verifier;
            final int seconds = client.getKeepAliveTimeout();  // 0 and -1: the server named none
            time = seconds > 0 ? seconds * 1000L : seconds == -1 && client.getUsingProxy() ? 60_000 : SHORT;
            most = seconds > 0 ? Math.min(time, LONG) : LONG;
        }

        boolean to(URL url, Object factory) {
            return port == url.getPort() && host.equals(url.getHost()) && protocol.equals(url.getProtocol()) && this.factory == factory;
        }

        boolean extra(long now) {
            return disconnected || now - since > time;
        }
    }

    private final ReentrantLock lock = new ReentrantLock();
    private final ArrayDeque<Idle> idle = new ArrayDeque<>();  // the one used last first
    /** Who let the https connections in that are in use again. */
    private final Map<HttpClient, Object> verifiers = new WeakHashMap<>();
    private Thread timer;
    private long looked;

    /** Whether an extra connection can still be used. Not if the timer has paused: then the computer slept. */
    private boolean usable(Idle i, long now) {
        return SocketAccess.READY && now >= i.since && now - i.since <= i.most && now - looked <= 4 * SHORT;
    }

    /** Keeps a connection whose answer was read to its end. `factory`: the SSLSocketFactory, or null. */
    public void put(URL url, Object factory, HttpClient client) {
        HttpClient surplus = null;
        lock.lock();
        try {
            // One used again was not shown to the verifier of the request that used it.
            final Object verifier = client.isCachedConnection() ? verifiers.remove(client) : SocketAccess.verifier(client);
            if (client.getKeepAliveTimeout() == -2 || client.serverOutput instanceof Request r && !r.end()) {  // -2: the server named 0
                surplus = client;
            } else {
                int same = 0;
                Idle oldest = null;
                for (Idle i : idle) {
                    if (!i.to(url, factory)) continue;
                    ++same;
                    oldest = i;
                }
                if (same >= Limit.PER_HOST) {
                    idle.remove(oldest);
                    surplus = oldest.client;
                }
                final Idle added = new Idle(url, factory, client, verifier);
                idle.addFirst(added);
                if (timer == null || !timer.isAlive()) {
                    looked = added.since;
                    timer = InnocuousThread.newSystemThread("Keep-Alive-Timer", this);
                    timer.setDaemon(true);
                    timer.start();
                }
            }
        } finally {
            lock.unlock();
        }
        if (surplus != null) surplus.closeServer();
    }

    /** Takes an idle connection to the URL's server, or null. */
    public HttpClient get(URL url, Object factory) {
        // disconnect() comes here for a connection to close.
        final boolean disconnect = SocketAccess.READY && StackWalker.getInstance()
                .walk(frames -> frames.skip(1).findFirst().filter(f -> f.getMethodName().equals("closeIdleConnection")).isPresent());
        for (;;) {
            Idle found = null;
            boolean extra = false;
            final long now = System.currentTimeMillis();
            lock.lock();
            try {
                for (Iterator<Idle> i = idle.iterator(); found == null && i.hasNext();) {
                    final Idle next = i.next();
                    if (!next.to(url, factory)) continue;
                    extra = next.extra(now);
                    if (extra && !usable(next, now)) continue;
                    if (disconnect) {
                        next.disconnected = true;
                        return null;
                    }
                    found = next;
                    i.remove();
                    if (next.verifier != null) verifiers.put(next.client, next.verifier);
                }
            } finally {
                lock.unlock();
            }
            if (found == null) return null;
            if (!extra || Request.prepare(found)) return found.client;
            found.client.closeServer();
        }
    }

    /** Closes what has been idle for too long, while there is anything idle. */
    @Override
    public void run() {
        for (boolean more = true; more;) {
            try {
                Thread.sleep(SHORT);
            } catch (InterruptedException e) {
                // only makes it look earlier
            }
            final List<HttpClient> old = new ArrayList<>();
            lock.lock();
            try {
                final long now = System.currentTimeMillis();
                int kept = 0;
                for (Iterator<Idle> i = idle.iterator(); i.hasNext();) {
                    final Idle next = i.next();
                    if (!next.extra(now)) continue;
                    if (kept < MOST_EXTRA && usable(next, now) && (next.probed || (next.probed = SocketAccess.probe(next.client)))) {
                        ++kept;
                    } else {
                        old.add(next.client);
                        i.remove();
                    }
                }
                looked = now;
                more = !idle.isEmpty();
                if (!more) timer = null;
            } finally {
                lock.unlock();
            }
            for (HttpClient client : old) client.closeServer();
        }
    }

    /**
     * Where the next request on an extra connection is written to. One that may not go there fails before a byte is
     * sent, and for that HttpURLConnection opens a new connection.
     */
    private static final class Request extends PrintStream {
        private final Socket socket;
        private final int patience;

        private Request(Idle on, Socket socket) throws IOException {
            super(new BufferedOutputStream(new FilterOutputStream(socket.getOutputStream()) {
                private boolean begun, allowed;

                @Override
                public void write(byte[] b, int off, int len) throws IOException {
                    if (!begun) {
                        begun = true;
                        if (mayGo(on, new String(b, off, Math.min(len, 5), StandardCharsets.ISO_8859_1))) {
                            SocketAccess.set(socket, SocketAccess.PATIENCE, SocketAccess.SECOND);
                            allowed = true;
                        }
                    }
                    if (!allowed) throw new IOException("needs a new connection");  // every time: the streams above try again
                    out.write(b, off, len);
                }
            }), false, on.client.serverOutput.charset());
            this.socket = socket;
            patience = SocketAccess.get(socket, SocketAccess.PATIENCE);
        }

        private static boolean mayGo(Idle on, String start) {
            final int timeout = on.client.getReadTimeout();  // too short for a second attempt?
            return (start.startsWith("GET ") || start.equals("HEAD ")) && (timeout <= 0 || timeout >= 2000) && SocketAccess.verifier(on.client) == on.verifier;
        }

        /** False if the connection is closed or cannot be used here. */
        static boolean prepare(Idle on) {
            try {
                final Socket socket = SocketAccess.socket(on.client);
                if (SocketAccess.readable(socket)) return false;  // all an idle connection has to say is its end
                if (on.probed) socket.setKeepAlive(false);
                on.client.serverOutput = new Request(on, socket);
                return true;
            } catch (IOException e) {
                return false;
            }
        }

        /** After the answer: a next request, which may be of any kind, has as much time as before. */
        boolean end() {
            try {
                SocketAccess.set(socket, SocketAccess.PATIENCE, patience);
                return true;
            } catch (IOException e) {
                return false;
            }
        }
    }

    /** Read when the first connection is kept, as the JDK does: an app may set it when it starts. */
    private static final class Limit {
        private static final int ASKED = Integer.getInteger("http.maxConnections", 5);
        static final int PER_HOST = ASKED > 0 ? ASKED : 5;
    }
}
