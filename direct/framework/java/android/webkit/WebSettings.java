package android.webkit;

/** A web view's settings. The setters and getters without anything to do are added at build time (ApiStubs) and keep their value. */
public abstract class WebSettings {
    public WebSettings() {}

    public abstract String getUserAgentString();

    public abstract void setUserAgentString(String ua);

    public static String getDefaultUserAgent(android.content.Context context) {
        return "Mozilla/5.0 (Linux; Android " + android.os.Build.VERSION.RELEASE + "; " + android.os.Build.MODEL
                + ") AppleWebKit/537.36 (KHTML, like Gecko) Version/4.0 Mobile Safari/537.36";
    }
}
