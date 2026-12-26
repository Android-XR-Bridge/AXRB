package sun.net.www.protocol.http;

import java.io.IOException;
import java.io.InputStream;
import java.net.Proxy;
import java.net.URL;

/** The connection of an http: URL, with bodies as on Android (AndroidBody). DelegateHttpsURLConnection does the same for https:. */
final class AndroidHttpURLConnection extends HttpURLConnection {
    private final AndroidBody body = new AndroidBody(this);

    AndroidHttpURLConnection(URL url, Proxy proxy, Handler handler) throws IOException {
        super(url, proxy, handler);
    }

    @Override
    public String getRequestProperty(String key) {
        return AndroidBody.seen(super.getRequestProperty(key));
    }

    @Override
    public void connect() throws IOException {
        body.ask();
        super.connect();
    }

    @Override
    public InputStream getInputStream() throws IOException {
        if (isLockHeldByCurrentThread()) return super.getInputStream();  // its own call, on the way to the last answer
        try {
            return body.of(super.getInputStream());
        } catch (IOException e) {
            body.of(null);
            throw e;
        }
    }

    @Override
    public InputStream getErrorStream() {
        return body.of(super.getErrorStream());
    }
}
