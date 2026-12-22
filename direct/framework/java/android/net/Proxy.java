package android.net;

import android.content.Context;

/** The global HTTP proxy, taken from the http.proxyHost / http.proxyPort system properties (none by default). */
public final class Proxy {
    public static final String PROXY_CHANGE_ACTION = "android.intent.action.PROXY_CHANGE";
    public static final String EXTRA_PROXY_INFO = "android.intent.extra.PROXY_INFO";

    public Proxy() {}

    @Deprecated
    public static final String getHost(Context ctx) {
        return getDefaultHost();
    }

    @Deprecated
    public static final int getPort(Context ctx) {
        return getDefaultPort();
    }

    @Deprecated
    public static final String getDefaultHost() {
        String host = System.getProperty("http.proxyHost");
        return host == null || host.isEmpty() ? null : host;
    }

    @Deprecated
    public static final int getDefaultPort() {
        if (getDefaultHost() == null) return -1;
        try {
            return Integer.parseInt(System.getProperty("http.proxyPort", "80"));
        } catch (NumberFormatException e) {
            return -1;
        }
    }
}
