package sun.net.www.protocol.http;

import java.io.IOException;
import java.net.Proxy;
import java.net.URL;
import java.net.URLConnection;
import java.net.URLStreamHandler;

/** AXRB's replacement of the JDK's handler of http: URLs, whose connections behave as Android's. */
public class Handler extends URLStreamHandler {
    protected String proxy;
    protected int proxyPort;

    public Handler() {
        this(null, -1);
    }

    public Handler(String proxy, int port) {
        this.proxy = proxy;
        proxyPort = port;
    }

    @Override
    protected int getDefaultPort() {
        return 80;
    }

    @Override
    protected URLConnection openConnection(URL url) throws IOException {
        return openConnection(url, null);
    }

    @Override
    protected URLConnection openConnection(URL url, Proxy proxy) throws IOException {
        return new AndroidHttpURLConnection(url, proxy, this);
    }
}
