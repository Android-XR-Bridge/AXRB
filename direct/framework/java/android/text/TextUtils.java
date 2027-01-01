package android.text;

import java.util.Iterator;

public class TextUtils {
    private TextUtils() {}

    public static boolean isEmpty(CharSequence str) {
        return str == null || str.length() == 0;
    }

    public static boolean equals(CharSequence a, CharSequence b) {
        if (a == b) return true;
        if (a != null && b != null) {
            int length = a.length();
            if (length != b.length()) return false;
            if (a instanceof String && b instanceof String) return a.equals(b);
            for (int i = 0; i < length; i++) {
                if (a.charAt(i) != b.charAt(i)) return false;
            }
            return true;
        }
        return false;
    }

    public static String join(CharSequence delimiter, Object[] tokens) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < tokens.length; i++) {
            if (i > 0) sb.append(delimiter);
            sb.append(tokens[i]);
        }
        return sb.toString();
    }

    public static String join(CharSequence delimiter, Iterable tokens) {
        StringBuilder sb = new StringBuilder();
        Iterator it = tokens.iterator();
        boolean first = true;
        while (it.hasNext()) {
            if (!first) sb.append(delimiter);
            sb.append(it.next());
            first = false;
        }
        return sb.toString();
    }

    public static String[] split(String text, String expression) {
        if (text.length() == 0) return new String[0];
        return text.split(expression, -1);
    }

    public static int getTrimmedLength(CharSequence s) {
        int len = s.length();
        int start = 0;
        while (start < len && s.charAt(start) <= ' ') start++;
        int end = len;
        while (end > start && s.charAt(end - 1) <= ' ') end--;
        return end - start;
    }

    public static String htmlEncode(String s) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '<': sb.append("&lt;"); break;
                case '>': sb.append("&gt;"); break;
                case '&': sb.append("&amp;"); break;
                case '\'': sb.append("&#39;"); break;
                case '"': sb.append("&quot;"); break;
                default: sb.append(c);
            }
        }
        return sb.toString();
    }

    public static boolean isDigitsOnly(CharSequence str) {
        for (int i = 0; i < str.length(); i++) {
            if (!Character.isDigit(str.charAt(i))) return false;
        }
        return true;
    }

    public static CharSequence concat(CharSequence... text) {
        boolean spanned = false;
        for (CharSequence t : text) spanned |= t instanceof Spanned;
        if (spanned) {
            final SpannableStringBuilder all = new SpannableStringBuilder();
            for (CharSequence t : text) all.append(t == null ? "null" : t);
            return new SpannableString(all);
        }
        StringBuilder sb = new StringBuilder();
        for (CharSequence t : text) sb.append(t);
        return sb.toString();
    }

    public static String[] split(String text, java.util.regex.Pattern pattern) {
        return text.isEmpty() ? new String[0] : pattern.split(text, -1);
    }

    public static String substring(CharSequence source, int start, int end) {
        return source.toString().substring(start, end);
    }

    public static void getChars(CharSequence s, int start, int end, char[] dest, int destoff) {
        s.toString().getChars(start, end, dest, destoff);
    }

    public static int indexOf(CharSequence s, char ch) {
        return s.toString().indexOf(ch);
    }

    public static int indexOf(CharSequence s, char ch, int start) {
        return s.toString().indexOf(ch, start);
    }

    public static int indexOf(CharSequence s, char ch, int start, int end) {
        return s.toString().substring(0, end).indexOf(ch, start);
    }

    public static int indexOf(CharSequence s, CharSequence needle) {
        return s.toString().indexOf(needle.toString());
    }

    public static int indexOf(CharSequence s, CharSequence needle, int start) {
        return s.toString().indexOf(needle.toString(), start);
    }

    public static int indexOf(CharSequence s, CharSequence needle, int start, int end) {
        return s.toString().substring(0, end).indexOf(needle.toString(), start);
    }

    public static int lastIndexOf(CharSequence s, char ch) {
        return s.toString().lastIndexOf(ch);
    }

    public static int lastIndexOf(CharSequence s, char ch, int last) {
        return s.toString().lastIndexOf(ch, last);
    }

    public static boolean regionMatches(CharSequence one, int toffset, CharSequence two, int ooffset, int len) {
        return one.toString().regionMatches(toffset, two.toString(), ooffset, len);
    }

    public static boolean isGraphic(CharSequence str) {
        for (int i = 0; i < str.length(); i++) if (isGraphic(str.charAt(i))) return true;
        return false;
    }

    public static boolean isGraphic(char c) {
        final int type = Character.getType(c);
        return type != Character.CONTROL && type != Character.FORMAT && type != Character.SURROGATE && type != Character.UNASSIGNED
                && type != Character.LINE_SEPARATOR && type != Character.PARAGRAPH_SEPARATOR && type != Character.SPACE_SEPARATOR;
    }

    public static CharSequence stringOrSpannedString(CharSequence source) {
        if (source == null) return null;
        return source instanceof Spanned ? new SpannableString(source) : source.toString();
    }

    public static CharSequence getReverse(CharSequence source, int start, int end) {
        return new StringBuilder(source.subSequence(start, end)).reverse().toString();
    }

    /** The template with each source text replaced by its destination. */
    public static CharSequence replace(CharSequence template, String[] sources, CharSequence[] destinations) {
        final SpannableStringBuilder out = new SpannableStringBuilder(template);
        for (int i = 0; i < sources.length; i++) {
            final int at = indexOf(out, sources[i]);
            if (at >= 0) out.replace(at, at + sources[i].length(), destinations[i]);
        }
        return out;
    }

    /** "^1" to "^9" in the template replaced by the values, "^^" by "^". */
    public static CharSequence expandTemplate(CharSequence template, CharSequence... values) {
        if (values.length > 9) throw new IllegalArgumentException("max of 9 values are supported");
        final SpannableStringBuilder out = new SpannableStringBuilder(template);
        for (int i = 0; i + 1 < out.length(); i++) {
            if (out.charAt(i) != '^') continue;
            final char next = out.charAt(i + 1);
            if (next == '^') {
                out.delete(i + 1, i + 2);
            } else if (Character.isDigit(next)) {
                final int which = next - '1';
                if (which < 0 || which >= values.length) {
                    throw new IllegalArgumentException("template requests value ^" + (which + 1) + "; only " + values.length + " provided");
                }
                out.replace(i, i + 2, values[which]);
                i += values[which].length() - 1;
            }
        }
        return out;
    }

    /** View.LAYOUT_DIRECTION_RTL for a language that is written from right to left, else View.LAYOUT_DIRECTION_LTR. */
    public static int getLayoutDirectionFromLocale(java.util.Locale locale) {
        return locale != null && com.axrb.runtime.Scripts.isRightToLeft(locale) ? 1 : 0;
    }
}
