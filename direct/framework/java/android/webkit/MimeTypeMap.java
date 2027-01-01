package android.webkit;

import java.util.Locale;

/** File extensions and the types of content they stand for. */
public class MimeTypeMap {
    // The first extension of a type is the one for it.
    private static final String[][] TYPES = {
            {"txt", "text/plain"},
            {"htm", "text/html"},
            {"html", "text/html"},
            {"css", "text/css"},
            {"csv", "text/csv"},
            {"xml", "text/xml"},
            {"js", "text/javascript"},
            {"json", "application/json"},
            {"pdf", "application/pdf"},
            {"zip", "application/zip"},
            {"gz", "application/gzip"},
            {"apk", "application/vnd.android.package-archive"},
            {"bin", "application/octet-stream"},
            {"jpg", "image/jpeg"},
            {"jpeg", "image/jpeg"},
            {"png", "image/png"},
            {"gif", "image/gif"},
            {"bmp", "image/bmp"},
            {"webp", "image/webp"},
            {"svg", "image/svg+xml"},
            {"ico", "image/x-icon"},
            {"heic", "image/heic"},
            {"tif", "image/tiff"},
            {"tiff", "image/tiff"},
            {"mp3", "audio/mpeg"},
            {"m4a", "audio/mp4"},
            {"aac", "audio/aac"},
            {"ogg", "audio/ogg"},
            {"oga", "audio/ogg"},
            {"opus", "audio/ogg"},
            {"flac", "audio/flac"},
            {"wav", "audio/x-wav"},
            {"mid", "audio/midi"},
            {"amr", "audio/amr"},
            {"mp4", "video/mp4"},
            {"m4v", "video/mp4"},
            {"mkv", "video/x-matroska"},
            {"webm", "video/webm"},
            {"3gp", "video/3gpp"},
            {"mov", "video/quicktime"},
            {"avi", "video/avi"},
            {"ts", "video/mp2ts"},
            {"mpg", "video/mpeg"},
            {"mpeg", "video/mpeg"},
            {"ttf", "font/ttf"},
            {"otf", "font/otf"},
            {"woff", "font/woff"},
            {"woff2", "font/woff2"},
            {"glb", "model/gltf-binary"},
            {"gltf", "model/gltf+json"},
            {"obj", "model/obj"},
    };
    private static final MimeTypeMap sSingleton = new MimeTypeMap();

    private MimeTypeMap() {}

    public static MimeTypeMap getSingleton() {
        return sSingleton;
    }

    public static String getFileExtensionFromUrl(String url) {
        if (url == null) return "";
        String name = url.split("[?#]", 2)[0];
        name = name.substring(name.lastIndexOf('/') + 1);
        final int dot = name.lastIndexOf('.');
        return dot >= 0 && name.matches("[a-zA-Z_0-9.\\-()%]+") ? name.substring(dot + 1) : "";
    }

    public String getMimeTypeFromExtension(String extension) {
        if (extension == null) return null;
        for (String[] t : TYPES) if (t[0].equals(extension.toLowerCase(Locale.ROOT))) return t[1];
        return null;
    }

    public String getExtensionFromMimeType(String mimeType) {
        if (mimeType == null) return null;
        for (String[] t : TYPES) if (t[1].equals(mimeType.toLowerCase(Locale.ROOT))) return t[0];
        return null;
    }

    public boolean hasMimeType(String mimeType) {
        return getExtensionFromMimeType(mimeType) != null;
    }

    public boolean hasExtension(String extension) {
        return getMimeTypeFromExtension(extension) != null;
    }
}
