package android.content;

import android.net.Uri;
import java.util.List;

/** Content URIs with a row's number at the end. */
public class ContentUris {
    /** The number at the end, -1 without a path. */
    public static long parseId(Uri contentUri) {
        final String last = contentUri.getLastPathSegment();
        return last == null ? -1 : Long.parseLong(last);
    }

    public static Uri.Builder appendId(Uri.Builder builder, long id) {
        return builder.appendEncodedPath(String.valueOf(id));
    }

    public static Uri withAppendedId(Uri contentUri, long id) {
        return appendId(contentUri.buildUpon(), id).build();
    }

    public static Uri removeId(Uri contentUri) {
        final List<String> path = contentUri.getPathSegments();
        if (path.isEmpty()) throw new IllegalArgumentException("No path segments to remove");
        Long.parseLong(path.get(path.size() - 1));  // throws if it is no number
        final Uri.Builder builder = contentUri.buildUpon().path(null);
        for (String segment : path.subList(0, path.size() - 1)) builder.appendPath(segment);
        return builder.build();
    }
}
