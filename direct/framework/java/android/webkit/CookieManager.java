package android.webkit;

import java.net.HttpCookie;
import java.net.URI;
import java.util.List;

/** The cookies an app sets itself, kept until it ends. */
public abstract class CookieManager {
    private static CookieManager sInstance;

    public CookieManager() {}

    public static synchronized CookieManager getInstance() {
        if (sInstance == null) sInstance = new Memory();
        return sInstance;
    }

    public abstract void setAcceptCookie(boolean accept);

    public abstract boolean acceptCookie();

    public abstract void setAcceptThirdPartyCookies(WebView webview, boolean accept);

    public abstract boolean acceptThirdPartyCookies(WebView webview);

    public abstract void setCookie(String url, String value);

    public abstract void setCookie(String url, String value, ValueCallback<Boolean> callback);

    public abstract String getCookie(String url);

    public abstract void removeSessionCookie();

    public abstract void removeSessionCookies(ValueCallback<Boolean> callback);

    public abstract void removeAllCookie();

    public abstract void removeAllCookies(ValueCallback<Boolean> callback);

    public abstract boolean hasCookies();

    public abstract void removeExpiredCookie();

    public abstract void flush();

    public static boolean allowFileSchemeCookies() {
        return false;
    }

    public static void setAcceptFileSchemeCookies(boolean accept) {}

    private static final class Memory extends CookieManager {
        private final java.net.CookieStore mStore = new java.net.CookieManager().getCookieStore();
        private boolean mAccept = true;
        private boolean mThirdParty;

        private static URI uri(String url) {
            return URI.create(url.contains("://") ? url : "http://" + url);
        }

        @Override
        public void setAcceptCookie(boolean accept) {
            mAccept = accept;
        }

        @Override
        public boolean acceptCookie() {
            return mAccept;
        }

        @Override
        public void setAcceptThirdPartyCookies(WebView webview, boolean accept) {
            mThirdParty = accept;
        }

        @Override
        public boolean acceptThirdPartyCookies(WebView webview) {
            return mThirdParty;
        }

        private boolean set(String url, String value) {
            if (!mAccept) return false;
            try {
                final URI uri = uri(url);
                for (HttpCookie c : HttpCookie.parse(value)) mStore.add(uri, c);
                return true;
            } catch (IllegalArgumentException e) {
                return false;
            }
        }

        @Override
        public void setCookie(String url, String value) {
            set(url, value);
        }

        @Override
        public void setCookie(String url, String value, ValueCallback<Boolean> callback) {
            tell(callback, set(url, value));
        }

        private static void tell(ValueCallback<Boolean> callback, boolean result) {
            if (callback != null) new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> callback.onReceiveValue(result));
        }

        @Override
        public String getCookie(String url) {
            final List<HttpCookie> cookies;
            try {
                cookies = mStore.get(uri(url));
            } catch (IllegalArgumentException e) {
                return null;
            }
            final StringBuilder out = new StringBuilder();
            for (HttpCookie c : cookies) out.append(out.length() == 0 ? "" : "; ").append(c.getName()).append('=').append(c.getValue());
            return out.length() == 0 ? null : out.toString();
        }

        @Override
        public void removeSessionCookie() {
            removeSessionCookies(null);
        }

        @Override
        public void removeSessionCookies(ValueCallback<Boolean> callback) {
            boolean removed = false;
            for (HttpCookie c : List.copyOf(mStore.getCookies())) if (c.getMaxAge() < 0) removed |= mStore.remove(null, c);
            tell(callback, removed);
        }

        @Override
        public void removeAllCookie() {
            mStore.removeAll();
        }

        @Override
        public void removeAllCookies(ValueCallback<Boolean> callback) {
            tell(callback, mStore.removeAll());
        }

        @Override
        public boolean hasCookies() {
            return !mStore.getCookies().isEmpty();
        }

        @Override
        public void removeExpiredCookie() {}

        @Override
        public void flush() {}
    }
}
