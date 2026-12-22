package android.webkit;

import java.util.Locale;

/** What kind of address a text is. */
public final class URLUtil {
    public URLUtil() {}

    private static boolean starts(String url, String scheme) {
        return url != null && url.regionMatches(true, 0, scheme, 0, scheme.length());
    }

    public static boolean isHttpUrl(String url) {
        return starts(url, "http://");
    }

    public static boolean isHttpsUrl(String url) {
        return starts(url, "https://");
    }

    public static boolean isFileUrl(String url) {
        return starts(url, "file:") && !isAssetUrl(url) && !starts(url, "file:///android_res/");
    }

    public static boolean isAssetUrl(String url) {
        return starts(url, "file:///android_asset/");
    }

    public static boolean isContentUrl(String url) {
        return starts(url, "content:");
    }

    public static boolean isDataUrl(String url) {
        return starts(url, "data:");
    }

    public static boolean isAboutUrl(String url) {
        return starts(url, "about:");
    }

    public static boolean isJavaScriptUrl(String url) {
        return starts(url, "javascript:");
    }

    public static boolean isNetworkUrl(String url) {
        return isHttpUrl(url) || isHttpsUrl(url);
    }

    public static boolean isValidUrl(String url) {
        return url != null && (isAssetUrl(url) || isFileUrl(url) || starts(url, "file:///android_res/") || isAboutUrl(url) || isNetworkUrl(url)
                || isJavaScriptUrl(url) || isContentUrl(url));
    }

    public static String stripAnchor(String url) {
        final int anchor = url.indexOf('#');
        return anchor >= 0 ? url.substring(0, anchor) : url;
    }

    public static String guessUrl(String inUrl) {
        if (inUrl.isEmpty() || isValidUrl(inUrl) || isDataUrl(inUrl)) return inUrl;
        return "http://" + inUrl + (inUrl.contains("/") ? "" : "/");
    }

    public static String composeSearchUrl(String inQuery, String template, String queryPlaceHolder) {
        final int at = template.indexOf(queryPlaceHolder);
        if (at < 0) return null;
        return template.substring(0, at) + java.net.URLEncoder.encode(inQuery, java.nio.charset.StandardCharsets.UTF_8)
                + template.substring(at + queryPlaceHolder.length());
    }

    public static String guessFileName(String url, String contentDisposition, String mimeType) {
        String name = null;
        if (contentDisposition != null) {
            final java.util.regex.Matcher m = java.util.regex.Pattern
                    .compile("attachment;\\s*filename\\s*=\\s*(\"?)([^\"]*)\\1\\s*$", java.util.regex.Pattern.CASE_INSENSITIVE).matcher(contentDisposition);
            if (m.find()) name = m.group(2).substring(m.group(2).lastIndexOf('/') + 1);
        }
        if (name == null && url != null) {
            final String path = android.net.Uri.decode(url).split("[?]", 2)[0];
            if (!path.endsWith("/")) name = path.substring(path.lastIndexOf('/') + 1);
        }
        if (name == null || name.isEmpty()) name = "downloadfile";
        if (name.indexOf('.') < 0) {
            final String extension = MimeTypeMap.getSingleton().getExtensionFromMimeType(mimeType);
            final boolean text = mimeType != null && mimeType.toLowerCase(Locale.ROOT).startsWith("text/");
            name += "." + (extension != null ? extension : text ? "txt" : "bin");
        }
        return name;
    }
}
