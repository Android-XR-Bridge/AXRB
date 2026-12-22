package android.text;

import java.util.Locale;
import java.util.Map;

/** Simple HTML to text. What tags look like is not kept, as nothing would draw it; paragraphs, breaks and entities are. */
public class Html {
    public static final int TO_HTML_PARAGRAPH_LINES_CONSECUTIVE = 0;
    public static final int TO_HTML_PARAGRAPH_LINES_INDIVIDUAL = 1;
    public static final int FROM_HTML_SEPARATOR_LINE_BREAK_PARAGRAPH = 1;
    public static final int FROM_HTML_SEPARATOR_LINE_BREAK_HEADING = 2;
    public static final int FROM_HTML_SEPARATOR_LINE_BREAK_LIST_ITEM = 4;
    public static final int FROM_HTML_SEPARATOR_LINE_BREAK_LIST = 8;
    public static final int FROM_HTML_SEPARATOR_LINE_BREAK_DIV = 16;
    public static final int FROM_HTML_SEPARATOR_LINE_BREAK_BLOCKQUOTE = 32;
    public static final int FROM_HTML_OPTION_USE_CSS_COLORS = 256;
    public static final int FROM_HTML_MODE_LEGACY = 0;
    public static final int FROM_HTML_MODE_COMPACT = 63;

    public interface ImageGetter {
        android.graphics.drawable.Drawable getDrawable(String source);
    }

    public interface TagHandler {
        void handleTag(boolean opening, String tag, Editable output, org.xml.sax.XMLReader xmlReader);
    }

    private Html() {}

    private static final Map<String, String> ENTITIES = Map.ofEntries(Map.entry("amp", "&"), Map.entry("lt", "<"), Map.entry("gt", ">"),
            Map.entry("quot", "\""), Map.entry("apos", "'"), Map.entry("nbsp", "\u00a0"), Map.entry("copy", "\u00a9"),
            Map.entry("reg", "\u00ae"), Map.entry("trade", "\u2122"), Map.entry("hellip", "\u2026"), Map.entry("mdash", "\u2014"),
            Map.entry("ndash", "\u2013"), Map.entry("lsquo", "\u2018"), Map.entry("rsquo", "\u2019"), Map.entry("ldquo", "\u201c"),
            Map.entry("rdquo", "\u201d"), Map.entry("bull", "\u2022"), Map.entry("middot", "\u00b7"), Map.entry("deg", "\u00b0"),
            Map.entry("euro", "\u20ac"), Map.entry("pound", "\u00a3"), Map.entry("yen", "\u00a5"), Map.entry("cent", "\u00a2"),
            Map.entry("sect", "\u00a7"), Map.entry("times", "\u00d7"), Map.entry("divide", "\u00f7"), Map.entry("laquo", "\u00ab"),
            Map.entry("raquo", "\u00bb"), Map.entry("auml", "\u00e4"), Map.entry("ouml", "\u00f6"), Map.entry("uuml", "\u00fc"),
            Map.entry("Auml", "\u00c4"), Map.entry("Ouml", "\u00d6"), Map.entry("Uuml", "\u00dc"), Map.entry("szlig", "\u00df"),
            Map.entry("eacute", "\u00e9"), Map.entry("egrave", "\u00e8"), Map.entry("agrave", "\u00e0"), Map.entry("ccedil", "\u00e7"),
            Map.entry("ntilde", "\u00f1"));

    @Deprecated
    public static Spanned fromHtml(String source) {
        return fromHtml(source, FROM_HTML_MODE_LEGACY, null, null);
    }

    @Deprecated
    public static Spanned fromHtml(String source, ImageGetter imageGetter, TagHandler tagHandler) {
        return fromHtml(source, FROM_HTML_MODE_LEGACY, imageGetter, tagHandler);
    }

    public static Spanned fromHtml(String source, int flags) {
        return fromHtml(source, flags, null, null);
    }

    public static Spanned fromHtml(String source, int flags, ImageGetter imageGetter, TagHandler tagHandler) {
        final SpannableStringBuilder out = new SpannableStringBuilder();
        String skip = null;  // inside <style> or <script>
        for (int at = 0; at < source.length();) {
            final char c = source.charAt(at);
            if (c == '<') {
                if (source.startsWith("<!--", at)) {
                    final int end = source.indexOf("-->", at + 4);
                    at = end < 0 ? source.length() : end + 3;
                    continue;
                }
                final int end = source.indexOf('>', at);
                if (end < 0) break;
                String tag = source.substring(at + 1, end).trim().toLowerCase(Locale.ROOT);
                at = end + 1;
                final boolean closing = tag.startsWith("/");
                tag = tag.substring(closing ? 1 : 0).split("[\\s/]", 2)[0];
                if (skip != null) {
                    if (closing && tag.equals(skip)) skip = null;
                } else if (tag.equals("style") || tag.equals("script") || tag.equals("title")) {
                    if (!closing) skip = tag;
                } else {
                    tag(out, tag, closing, flags);
                }
            } else if (skip != null) {
                at++;
            } else if (c == '&') {
                final int end = source.indexOf(';', at);
                final String value = end > 0 && end - at < 12 ? entity(source.substring(at + 1, end)) : null;
                out.append(value != null ? value : "&");
                at = value != null ? end + 1 : at + 1;
            } else if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
                // Blanks run together, and none stands at the start of a line.
                final char last = out.length() == 0 ? '\n' : out.charAt(out.length() - 1);
                if (last != ' ' && last != '\n') out.append(' ');
                at++;
            } else {
                out.append(c);
                at++;
            }
        }
        return out;
    }

    private static void tag(SpannableStringBuilder out, String tag, boolean closing, int flags) {
        final int single;
        switch (tag) {
            case "br":
                if (!closing) out.append('\n');
                return;
            case "img":
                if (!closing) out.append('\ufffc');
                return;
            case "p": single = FROM_HTML_SEPARATOR_LINE_BREAK_PARAGRAPH; break;
            case "h1": case "h2": case "h3": case "h4": case "h5": case "h6": single = FROM_HTML_SEPARATOR_LINE_BREAK_HEADING; break;
            case "ul": single = FROM_HTML_SEPARATOR_LINE_BREAK_LIST; break;
            case "li": single = FROM_HTML_SEPARATOR_LINE_BREAK_LIST_ITEM; break;
            case "div": single = FROM_HTML_SEPARATOR_LINE_BREAK_DIV; break;
            case "blockquote": single = FROM_HTML_SEPARATOR_LINE_BREAK_BLOCKQUOTE; break;
            default: return;
        }
        final int wanted = (flags & single) != 0 || tag.equals("li") ? 1 : 2;
        int there = 0;
        while (there < out.length() && out.charAt(out.length() - 1 - there) == '\n') there++;
        for (; out.length() > 0 && there < wanted; there++) out.append('\n');
    }

    private static String entity(String name) {
        if (!name.startsWith("#")) return ENTITIES.get(name);
        try {
            final boolean hex = name.length() > 1 && (name.charAt(1) == 'x' || name.charAt(1) == 'X');
            return new String(Character.toChars(hex ? Integer.parseInt(name.substring(2), 16) : Integer.parseInt(name.substring(1))));
        } catch (IllegalArgumentException e) {
            return null;
        }
    }

    public static String escapeHtml(CharSequence text) {
        final StringBuilder out = new StringBuilder();
        for (int i = 0; i < text.length(); i++) {
            final char c = text.charAt(i);
            if (c == '<') {
                out.append("&lt;");
            } else if (c == '>') {
                out.append("&gt;");
            } else if (c == '&') {
                out.append("&amp;");
            } else if (Character.isHighSurrogate(c) && i + 1 < text.length() && Character.isLowSurrogate(text.charAt(i + 1))) {
                out.append("&#").append(Character.toCodePoint(c, text.charAt(++i))).append(';');
            } else if (c > 0x7e || c < ' ') {
                out.append("&#").append((int) c).append(';');
            } else if (c == ' ') {
                for (; i + 1 < text.length() && text.charAt(i + 1) == ' '; i++) out.append("&nbsp;");
                out.append(' ');
            } else {
                out.append(c);
            }
        }
        return out.toString();
    }

    @Deprecated
    public static String toHtml(Spanned text) {
        return toHtml(text, TO_HTML_PARAGRAPH_LINES_CONSECUTIVE);
    }

    public static String toHtml(Spanned text, int option) {
        final StringBuilder out = new StringBuilder();
        for (String paragraph : text.toString().split("\n\n")) {
            out.append("<p dir=\"ltr\">").append(escapeHtml(paragraph).replace("&#10;", "<br>\n")).append("</p>\n");
        }
        return out.toString();
    }
}
