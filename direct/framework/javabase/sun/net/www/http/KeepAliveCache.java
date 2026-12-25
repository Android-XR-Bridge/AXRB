package sun.net.www.http;

import java.net.URL;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.concurrent.locks.ReentrantLock;
import jdk.internal.misc.InnocuousThread;

/**
 * The idle connections of HttpURLConnection, in place of the JDK's class of this name. The JDK closes a
 * connection after 5 seconds without a request unless the server names a time; Android keeps the 5 used last
 * for 5 minutes, and a request on one of them saves the round trips of a new connection.
 *
 * So up to 5 seconds everything is as in the JDK, and so is a time the server names. Of the others, the 5 used
 * last stay for 3 minutes. Not for 5: some load balancers and routers forget a connection after 4 without
 * telling anyone, and a request sent into such a one waits until its read timeout.
 */
public class KeepAliveCache implements Runnable {
    private static final long SHORT = 5_000, LONG = 180_000;  // ms
    private static final int MOST_LONG = 5;

    /** An idle connection; `named` is the time in ms the server allows it, 0 if it said nothing. */
    private record Idle(String protocol, String host, int port, Object factory, HttpClient client, long since, long named) {
        boolean to(URL url, Object factory) {
            return port == url.getPort() && host.equals(url.getHost()) && protocol.equals(url.getProtocol()) && this.factory == factory;
        }

        boolean usable(long now) {
            return now - since <= (named > 0 ? named : LONG);
        }
    }

    private final ReentrantLock lock = new ReentrantLock();
    private final ArrayDeque<Idle> idle = new ArrayDeque<>();  // the one used last first
    private Thread timer;

    /** Keeps a connection whose answer was read to its end. `factory`: the SSLSocketFactory, or null. */
    public void put(URL url, Object factory, HttpClient client) {
        int seconds = client.getKeepAliveTimeout();  // 0 and -1: the server named none; -2: it named 0
        Idle added = new Idle(url.getProtocol(), url.getHost(), url.getPort(), factory, client, System.currentTimeMillis(), Math.max(seconds, 0) * 1000L);
        HttpClient surplus = seconds == -2 ? client : null;
        lock.lock();
        try {
            if (surplus == null) {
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
                idle.addFirst(added);
                if (timer == null || !timer.isAlive()) {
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
        for (;;) {
            Idle found = null;
            long now = System.currentTimeMillis();
            lock.lock();
            try {
                for (Iterator<Idle> i = idle.iterator(); found == null && i.hasNext();) {
                    Idle next = i.next();
                    if (!next.to(url, factory) || !next.usable(now)) continue;
                    found = next;
                    i.remove();
                }
            } finally {
                lock.unlock();
            }
            if (found == null) return null;
            // HttpClient repeats a request if the server had closed the connection, but not one whose body the
            // app streams. So look first (1 ms) if there was time for that.
            if (now - found.since <= SHORT || found.client.available()) return found.client;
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
            List<HttpClient> old = new ArrayList<>();
            lock.lock();
            try {
                long now = System.currentTimeMillis();
                int kept = 0;
                for (Iterator<Idle> i = idle.iterator(); i.hasNext();) {
                    Idle next = i.next();
                    if (next.usable(now) && (next.named > 0 || now - next.since <= SHORT || kept++ < MOST_LONG)) continue;
                    old.add(next.client);
                    i.remove();
                }
                more = !idle.isEmpty();
                if (!more) timer = null;
            } finally {
                lock.unlock();
            }
            for (HttpClient client : old) client.closeServer();
        }
    }

    /** Read when the first connection is kept, as the JDK does: an app may set it when it starts. */
    private static final class Limit {
        private static final int ASKED = Integer.getInteger("http.maxConnections", 5);
        static final int PER_HOST = ASKED > 0 ? ASKED : 5;
    }
}
