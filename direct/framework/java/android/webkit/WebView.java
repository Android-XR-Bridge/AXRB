package android.webkit;

import android.content.Context;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.util.AttributeSet;
import android.util.Log;
import android.view.ViewGroup;
import java.util.Collections;
import java.util.Map;

/**
 * There is no browser in this runtime: every page fails to load, which the app
 * hears the way it would without a network.
 */
public class WebView extends ViewGroup {
    private static final int ERROR_CONNECT = -6;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final WebSettings mSettings = new Settings();
    private WebViewClient mClient = new WebViewClient();
    private WebChromeClient mChromeClient;
    private String mUrl;

    private static final class Settings extends WebSettings {
        private String mUserAgent = getDefaultUserAgent(null);

        @Override
        public String getUserAgentString() {
            return mUserAgent;
        }

        @Override
        public void setUserAgentString(String ua) {
            mUserAgent = ua == null || ua.isEmpty() ? getDefaultUserAgent(null) : ua;
        }
    }

    public WebView(Context context) {
        this(context, null);
    }

    public WebView(Context context, AttributeSet attrs) {
        this(context, attrs, 0);
    }

    public WebView(Context context, AttributeSet attrs, int defStyleAttr) {
        super(context, attrs, defStyleAttr);
    }

    public WebView(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        this(context, attrs, defStyleAttr);
    }

    @Override
    protected void onLayout(boolean changed, int l, int t, int r, int b) {}

    public WebSettings getSettings() {
        return mSettings;
    }

    public void setWebViewClient(WebViewClient client) {
        mClient = client != null ? client : new WebViewClient();
    }

    public WebViewClient getWebViewClient() {
        return mClient;
    }

    public void setWebChromeClient(WebChromeClient client) {
        mChromeClient = client;
    }

    public WebChromeClient getWebChromeClient() {
        return mChromeClient;
    }

    public String getUrl() {
        return mUrl;
    }

    public String getOriginalUrl() {
        return mUrl;
    }

    public int getProgress() {
        return 100;
    }

    public void loadUrl(String url) {
        fail(url, "GET");
    }

    public void loadUrl(String url, Map<String, String> additionalHttpHeaders) {
        fail(url, "GET");
    }

    public void postUrl(String url, byte[] postData) {
        fail(url, "POST");
    }

    public void loadData(String data, String mimeType, String encoding) {
        fail("data:" + mimeType, "GET");
    }

    public void loadDataWithBaseURL(String baseUrl, String data, String mimeType, String encoding, String historyUrl) {
        fail(historyUrl != null ? historyUrl : "about:blank", "GET");
    }

    public void reload() {
        if (mUrl != null) fail(mUrl, "GET");
    }

    public void evaluateJavascript(String script, ValueCallback<String> resultCallback) {
        if (resultCallback != null) mHandler.post(() -> resultCallback.onReceiveValue("null"));
    }

    private void fail(String url, String method) {
        if (url == null || url.startsWith("javascript:")) return;
        mUrl = url;
        if (url.equals("about:blank")) {
            mHandler.post(() -> {
                mClient.onPageStarted(this, url, null);
                mClient.onPageFinished(this, url);
            });
            return;
        }
        Log.w("WebView", "web pages cannot be shown here: " + url);
        mHandler.post(() -> {
            mClient.onPageStarted(this, url, null);
            mClient.onReceivedError(this, new WebResourceRequest() {
                public Uri getUrl() {
                    return Uri.parse(url);
                }

                public boolean isForMainFrame() {
                    return true;
                }

                public boolean isRedirect() {
                    return false;
                }

                public boolean hasGesture() {
                    return false;
                }

                public String getMethod() {
                    return method;
                }

                public Map<String, String> getRequestHeaders() {
                    return Collections.emptyMap();
                }
            }, new WebResourceError() {
                public int getErrorCode() {
                    return ERROR_CONNECT;
                }

                public CharSequence getDescription() {
                    return "net::ERR_CONNECTION_FAILED";
                }
            });
            mClient.onPageFinished(this, url);
        });
    }
}
