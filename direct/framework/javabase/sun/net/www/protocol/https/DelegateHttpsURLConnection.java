package sun.net.www.protocol.https;

import java.io.IOException;
import java.io.InputStream;
import java.net.Proxy;
import java.net.URL;
import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLSocketFactory;
import sun.net.www.protocol.http.AndroidBody;
import sun.net.www.protocol.http.Handler;

/**
 * AXRB's replacement of the JDK's class of this name: what does the work of an https: URL's connection, with
 * bodies as on Android (AndroidBody). `httpsURLConnection` is the connection the app has.
 */
public class DelegateHttpsURLConnection extends AbstractDelegateHttpsURLConnection {
    public HttpsURLConnection httpsURLConnection;
    private final AndroidBody body = new AndroidBody(this);

    DelegateHttpsURLConnection(URL url, Handler handler, HttpsURLConnection connection) throws IOException {
        this(url, null, handler, connection);
    }

    DelegateHttpsURLConnection(URL url, Proxy proxy, Handler handler, HttpsURLConnection connection) throws IOException {
        super(url, proxy, handler);
        httpsURLConnection = connection;
    }

    @Override
    protected SSLSocketFactory getSSLSocketFactory() {
        return httpsURLConnection.getSSLSocketFactory();
    }

    @Override
    protected HostnameVerifier getHostnameVerifier() {
        return httpsURLConnection.getHostnameVerifier();
    }

    // The same as in AndroidHttpURLConnection.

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
        if (isLockHeldByCurrentThread()) return super.getInputStream();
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
