package sun.net.www;

import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Field;
import java.net.ProtocolException;

/**
 * An HTTP body that ends before its Content-Length is an error, as on Android (FixedLengthSource in okhttp's
 * Http1xStream.java). The JDK takes the end of the connection for the end of the body, and an app takes a part for
 * the whole.
 *
 * This goes between HttpURLConnection's stream and the JDK's MeteredStream, which counts. Only a body that comes
 * over the network and has a length is in one: none of HEAD, 204 and 304, no chunked one, nothing from a cache. Its
 * place is there because HttpURLConnection does not let an app's cache keep a body that ends with an error.
 */
public final class WholeBody extends FilterInputStream {
    private static final Field IN = in();
    private final MeteredStream counted;

    private WholeBody(MeteredStream counted) {
        super(counted);
        this.counted = counted;
    }

    private static Field in() {
        try {
            final Field field = FilterInputStream.class.getDeclaredField("in");
            field.setAccessible(true);
            return field;
        } catch (ReflectiveOperationException | RuntimeException e) {
            System.err.println("HTTP: bodies that end too early are not noticed, because this JDK is different: " + e);
            return null;
        }
    }

    /** Has an answer's stream checked. The same one can come again. */
    public static void check(InputStream body) {
        if (IN == null || !(body instanceof FilterInputStream)) return;
        try {
            if (IN.get(body) instanceof MeteredStream counted) IN.set(body, new WholeBody(counted));
        } catch (IllegalAccessException e) {
            throw new AssertionError(e);  // it was made accessible
        }
    }

    private int orBroken(int n) throws ProtocolException {
        if (n < 0 && counted.count < counted.expected) throw new ProtocolException("unexpected end of stream");
        return n;
    }

    @Override
    public int read() throws IOException {
        return orBroken(in.read());
    }

    @Override
    public int read(byte[] b, int off, int len) throws IOException {
        return orBroken(in.read(b, off, len));
    }
}
