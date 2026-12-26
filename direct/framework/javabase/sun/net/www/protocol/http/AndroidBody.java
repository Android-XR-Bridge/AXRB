package sun.net.www.protocol.http;

import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PushbackInputStream;
import java.lang.reflect.Field;
import java.net.InetAddress;
import java.net.ResponseCache;
import java.net.UnknownHostException;
import java.util.zip.GZIPInputStream;
import sun.net.util.IPAddressUtil;
import sun.net.www.MessageHeader;
import sun.net.www.WholeBody;

/**
 * The body of an answer as Android's HttpURLConnection gives it, for one connection (AndroidHttpURLConnection,
 * DelegateHttpsURLConnection): the server is asked for gzip if the app set neither Accept-Encoding nor Range, and
 * what comes is unpacked. The app does not see it: Content-Encoding and Content-Length are gone from the headers.
 * An app that asks for an encoding itself gets the server's bytes and headers.
 *
 * Nothing is asked for from a server on this computer, where packing takes longer than sending, and with
 * AXRB_DIRECT_HTTP_GZIP=0.
 *
 * Packed or not, a body that ends before its Content-Length is an error (WholeBody).
 */
public final class AndroidBody {
    /** An object of its own, by which the header is known as this class's. */
    private static final String GZIP = new String("gzip");
    /** HttpURLConnection's headers of the answer. Null: nothing is asked for. */
    private static final Field RESPONSES = "0".equals(System.getenv("AXRB_DIRECT_HTTP_GZIP")) ? null : responses();
    private static boolean told;

    private final HttpURLConnection connection;
    private boolean decided, asked;
    private boolean answered, packed;
    private InputStream raw, body;

    public AndroidBody(HttpURLConnection connection) {
        this.connection = connection;
    }

    private static Field responses() {
        try {
            final Field field = HttpURLConnection.class.getDeclaredField("responses");
            field.setAccessible(true);
            return field;
        } catch (ReflectiveOperationException | RuntimeException e) {
            System.err.println("HTTP: servers are not asked for gzip, because this JDK is different: " + e);
            return null;
        }
    }

    /** A request property as the app may see it. */
    public static String seen(String value) {
        return value == GZIP ? null : value;
    }

    /** Before a request is sent, also the next one after a redirect, whose headers can be new ones. */
    public synchronized void ask() {
        if (!decided) {
            decided = true;
            // Not for HEAD, which has no body: the app may want the plain one's length. Nor with a cache, which
            // would get the headers and the packed bytes.
            asked = RESPONSES != null && !connection.getRequestMethod().equals("HEAD") && connection.getRequestProperty("Range") == null
                    && (ResponseCache.getDefault() == null || !connection.getUseCaches()) && !local(connection.getURL().getHost());
        }
        asked = asked && connection.getRequestProperty("Accept-Encoding") == null;
        // setRequestProperty refuses once HttpURLConnection has begun to connect.
        if (asked) connection.setAuthenticationProperty("Accept-Encoding", GZIP);
    }

    /** Whether a host is this computer or on its cable, going by the name: nothing is looked up. */
    private static boolean local(String host) {
        if (host.equalsIgnoreCase("localhost")) return true;
        byte[] address = IPAddressUtil.textToNumericFormatV4(host);
        if (address == null && host.startsWith("[")) address = IPAddressUtil.textToNumericFormatV6(host.substring(1, host.length() - 1));
        try {
            final InetAddress numbers = address == null ? null : InetAddress.getByAddress(address);
            return numbers != null && (numbers.isLoopbackAddress() || numbers.isLinkLocalAddress());
        } catch (UnknownHostException e) {
            throw new AssertionError(e);  // it has 4 or 16 bytes
        }
    }

    /** After the last answer (not a redirect's), or an error: the body for the app, made from HttpURLConnection's, which may be null. */
    public synchronized InputStream of(InputStream stream) {
        WholeBody.check(stream);
        if (!asked) return stream;
        if (!answered) readHeaders();
        if (stream != raw) {
            raw = stream;
            body = packed && stream != null ? new Unpacked(stream) : stream;
        }
        return body;
    }

    private void readHeaders() {
        final MessageHeader headers;
        try {
            headers = (MessageHeader) RESPONSES.get(connection);
        } catch (IllegalAccessException e) {
            throw new AssertionError(e);  // it was made accessible
        }
        if (headers.getValue(0) == null) return;  // no answer
        answered = true;
        packed = "gzip".equalsIgnoreCase(headers.findValue("Content-Encoding"));
        if (packed) {
            headers.remove("Content-Encoding");
            headers.remove("Content-Length");
        }
    }

    /** A gzip body, unpacked. Begins with the first read: the headers can be there long before the body. */
    private static final class Unpacked extends FilterInputStream {
        private final byte[] start = new byte[2];
        private int got;
        private boolean begun;
        private IOException failed, last;

        Unpacked(InputStream packed) {
            super(packed);
        }

        private InputStream plain() throws IOException {
            if (failed != null) throw new IOException("the gzip body has no beginning", failed);
            if (begun) return in;
            for (int b; got < 2 && (b = in.read()) >= 0;) start[got++] = (byte) b;  // goes on here after a timeout
            begun = true;
            final InputStream packed = in;
            final boolean gzip = got > 0 && start[0] == 0x1f && (got == 1 || start[1] == (byte) 0x8b);
            final PushbackInputStream all = new PushbackInputStream(packed, 2) {
                // GZIPInputStream looks for more after its end only if something is available. It always shall: the
                // connection can be used again when the body was read to its end, a chunked one with its last chunk.
                @Override
                public int available() throws IOException {
                    return gzip ? 1 : super.available();
                }

                @Override
                public int read() throws IOException {
                    final byte[] one = new byte[1];
                    return read(one, 0, 1) < 0 ? -1 : one[0] & 0xff;
                }

                @Override
                public int read(byte[] b, int off, int len) throws IOException {
                    last = null;
                    try {
                        return super.read(b, off, len);
                    } catch (IOException e) {
                        last = e;
                        throw e;
                    }
                }
            };
            all.unread(start, 0, got);
            if (gzip) {
                try {
                    in = new GZIPInputStream(all, 8192) {
                        @Override
                        public int available() throws IOException {
                            // Without waiting for the server: BufferedInputStream reads on as long as this is not 0.
                            return super.available() == 0 || inf.needsInput() && packed.available() == 0 ? 0 : 1;
                        }
                    };
                } catch (IOException e) {
                    failed = e;
                    throw e;
                }
            } else {
                in = all;
                if (got > 0 && !told) {
                    told = true;
                    System.err.println("HTTP: a server calls a body gzip that is not. The app gets it as it is.");
                }
            }
            return in;
        }

        /** GZIPInputStream takes an error where more could follow for the end. It is not: something may be missing. */
        private int unlessBroken(int n) throws IOException {
            if (n < 0 && last != null) throw last;
            return n;
        }

        @Override
        public int read() throws IOException {
            return unlessBroken(plain().read());
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            return unlessBroken(plain().read(b, off, len));
        }

        @Override
        public long skip(long n) throws IOException {
            return plain().skip(n);
        }

        @Override
        public boolean markSupported() {
            return false;
        }
    }
}
