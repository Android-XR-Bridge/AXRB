package android.content;

import android.net.Uri;
import java.util.ArrayList;
import java.util.List;

/**
 * Finds the code of the pattern that a content address fits: a tree with one
 * level for the authority and one for every path segment, where "#" stands
 * for a number and "*" for any text. In a level the pattern added first wins,
 * and the search does not come back to try another one.
 */
public class UriMatcher {
    public static final int NO_MATCH = -1;

    private static final class Node {
        final String text;
        final ArrayList<Node> children = new ArrayList<Node>();
        int code = NO_MATCH;

        Node(String text) {
            this.text = text;
        }

        Node child(String wanted) {
            for (Node child : children) if (child.text.equals(wanted)) return child;
            final Node child = new Node(wanted);
            children.add(child);
            return child;
        }

        Node match(String segment) {
            for (Node child : children) {
                if (child.text.equals("*") || (child.text.equals("#") ? isNumber(segment) : child.text.equals(segment))) return child;
            }
            return null;
        }
    }

    private final Node mRoot = new Node("");

    /** `code` is the result for an address without authority and path. */
    public UriMatcher(int code) {
        mRoot.code = code;
    }

    public void addURI(String authority, String path, int code) {
        if (code < 0) throw new IllegalArgumentException("code " + code + " is invalid: it must be positive");
        Node node = mRoot.child(authority);
        if (path != null) {
            if (path.length() > 1 && path.charAt(0) == '/') path = path.substring(1);
            for (String segment : path.split("/")) node = node.child(segment);
        }
        node.code = code;
    }

    public int match(Uri uri) {
        final String authority = uri.getAuthority();
        final List<String> path = uri.getPathSegments();
        if (authority == null && path.isEmpty()) return mRoot.code;
        Node node = mRoot.match(authority);
        for (int i = 0; i < path.size() && node != null; i++) node = node.match(path.get(i));
        return node == null ? NO_MATCH : node.code;
    }

    private static boolean isNumber(String text) {
        if (text == null) return false;
        for (int i = 0; i < text.length(); i++) if (text.charAt(i) < '0' || text.charAt(i) > '9') return false;
        return true;
    }
}
