package sun.net.www.protocol.http;

import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PushbackInputStream;
import java.lang.reflect.Field;
import java.net.ProtocolException;
import java.net.ResponseCache;
import java.util.zip.GZIPInputStream;
import sun.net.www.MessageHeader;

/**
 * The body of an answer as Android's HttpURLConnection gives it, for one connection (AndroidHttpURLConnection,
 * DelegateHttpsURLConnection). Two things differ from the JDK's:
 *
 * The server is asked for gzip if the app set neither Accept-Encoding nor Range, and what comes is unpacked. The
 * app does not see it: Content-Encoding and Content-Length are gone from the headers. An app that asks for an
 * encoding itself gets the server's bytes and headers.
 *
 * A body that ends before its Content-Length is an error, not a short body.
 */
public final class AndroidBody {
    /** HttpURLConnection's headers of the answer; null (then nothing is asked for) if this JDK has no such field. */
    private static final Field RESPONSES = responses();

    private final HttpURLConnection connection;
    private boolean decided, asked;
    private boolean answered, packed;
    private long length = -1;
    private InputStream raw, body;

    public AndroidBody(HttpURLConnection connection) {
        this.connection = connection;
    }

    private static Field responses() {
        try {
            final Field field = HttpURLConnection.class.getDeclaredField("responses");
            field.setAccessible(true);
            return field;
        } catch (ReflectiveOperationException e) {
            return null;
        }
    }

    /** Before a request is sent, also the next one after a redirect, whose headers can be new ones. */
    public synchronized void ask() {
        if (!decided) {
            decided = true;
            // Not for HEAD, which has no body: the app may want the plain one's length. Nor with a cache, which
            // would get the headers and the packed bytes.
            asked = RESPONSES != null && !connection.getRequestMethod().equals("HEAD") && connection.getRequestProperty("Accept-Encoding") == null
                    && connection.getRequestProperty("Range") == null && (ResponseCache.getDefault() == null || !connection.getUseCaches());
        }
        // setRequestProperty refuses once HttpURLConnection has begun to connect.
        if (asked) connection.setAuthenticationProperty("Accept-Encoding", "gzip");
    }

    /** After the last answer (not a redirect's): the body for the app, made from HttpURLConnection's, which may be null. `code` is -1 without an answer. */
    public synchronized InputStream of(InputStream stream, int code) {
        if (!answered && code != -1 && RESPONSES != null) {
            answered = true;
            readHeaders(code);
        }
        if (stream == null) return null;
        if (stream != raw) {
            raw = body = stream;
            if (length > 0) body = new Counted(body, length);
            if (packed) body = new Unpacked(body);
        }
        return body;
    }

    private void readHeaders(int code) {
        final MessageHeader headers;
        try {
            headers = (MessageHeader) RESPONSES.get(connection);
        } catch (IllegalAccessException e) {
            throw new AssertionError(e);  // it was made accessible
        }
        if (connection.getRequestMethod().equals("HEAD") || code == HttpURLConnection.HTTP_NO_CONTENT || code == HttpURLConnection.HTTP_NOT_MODIFIED) return;
        final String text = headers.findValue("Content-Length");
        if (text != null && !"chunked".equalsIgnoreCase(headers.findValue("Transfer-Encoding"))) {
            try {
                length = Long.parseLong(text);
            } catch (NumberFormatException e) {
                // HttpClient ignores it too
            }
        }
        packed = asked && "gzip".equalsIgnoreCase(headers.findValue("Content-Encoding"));
        if (packed) {
            headers.remove("Content-Encoding");
            headers.remove("Content-Length");
        }
    }

    /** A body of a known length. */
    private static final class Counted extends FilterInputStream {
        private long left;

        Counted(InputStream in, long length) {
            super(in);
            left = length;
        }

        @Override
        public int read() throws IOException {
            final int b = in.read();
            count(b < 0 ? -1 : 1);
            return b;
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            final int n = in.read(b, off, len);
            count(n);
            return n;
        }

        @Override
        public long skip(long n) throws IOException {
            final long skipped = in.skip(n);
            left -= skipped;
            return skipped;
        }

        private void count(int n) throws IOException {
            if (n > 0) left -= n;
            else if (n < 0 && left > 0) throw new ProtocolException("unexpected end of stream");
        }
    }

    /** A gzip body, unpacked. Begins with the first read: the headers can be there long before the body. */
    private static final class Unpacked extends FilterInputStream {
        private boolean begun;

        Unpacked(InputStream packed) {
            super(packed);
        }

        private InputStream plain() throws IOException {
            if (!begun) {
                final InputStream packed = in;
                // GZIPInputStream looks for more after its end only if something is available. It always shall: the
                // connection can be used again when the body was read to its end, a chunked one with its last chunk.
                final PushbackInputStream start = new PushbackInputStream(packed) {
                    @Override
                    public int available() {
                        return 1;
                    }
                };
                final int first = start.read();
                if (first >= 0) {  // else there is no body at all
                    start.unread(first);
                    in = new GZIPInputStream(start, 8192) {
                        @Override
                        public int available() throws IOException {
                            // Without waiting for the server: BufferedInputStream reads on as long as this is not 0.
                            return super.available() == 0 || inf.needsInput() && packed.available() == 0 ? 0 : 1;
                        }
                    };
                }
                begun = true;
            }
            return in;
        }

        @Override
        public int read() throws IOException {
            return plain().read();
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            return plain().read(b, off, len);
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
