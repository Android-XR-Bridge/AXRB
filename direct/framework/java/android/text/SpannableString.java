package android.text;

/** Immutable text with mutable spans. Spans are recorded and can be queried; nothing renders them. */
public class SpannableString implements GetChars, Spannable {
    private final String mText;
    private final SpanList mSpans = new SpanList();

    public SpannableString(CharSequence source) {
        this(source, 0, source.length());
    }

    private SpannableString(CharSequence source, int start, int end) {
        mText = source.toString().substring(start, end);
        mSpans.copy(source, start, end, 0);
    }

    public static SpannableString valueOf(CharSequence source) {
        return source instanceof SpannableString ? (SpannableString) source : new SpannableString(source);
    }

    public void setSpan(Object what, int start, int end, int flags) {
        if (start < 0 || end < start || end > length()) {
            throw new IndexOutOfBoundsException("setSpan (" + start + " ... " + end + ") is invalid for length " + length());
        }
        mSpans.set(what, start, end, flags);
    }

    public void removeSpan(Object what) {
        mSpans.remove(what);
    }

    public int getSpanStart(Object what) {
        return mSpans.start(what);
    }

    public int getSpanEnd(Object what) {
        return mSpans.end(what);
    }

    public int getSpanFlags(Object what) {
        return mSpans.flags(what);
    }

    public <T> T[] getSpans(int queryStart, int queryEnd, Class<T> kind) {
        return mSpans.get(queryStart, queryEnd, kind);
    }

    public int nextSpanTransition(int start, int limit, Class kind) {
        return mSpans.nextTransition(start, limit, kind);
    }

    public int length() {
        return mText.length();
    }

    public char charAt(int index) {
        return mText.charAt(index);
    }

    public void getChars(int start, int end, char[] dest, int off) {
        mText.getChars(start, end, dest, off);
    }

    public CharSequence subSequence(int start, int end) {
        return new SpannableString(this, start, end);
    }

    @Override
    public String toString() {
        return mText;
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof SpannableString && mText.equals(((SpannableString) o).mText);
    }

    @Override
    public int hashCode() {
        return mText.hashCode();
    }
}
