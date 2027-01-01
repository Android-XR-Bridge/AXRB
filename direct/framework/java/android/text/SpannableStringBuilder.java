package android.text;

/** Text whose characters and spans can both change. Nothing renders the spans. */
public class SpannableStringBuilder implements Editable {
    private final SpanList mSpans = new SpanList();
    private final StringBuilder mText;
    private InputFilter[] mFilters = new InputFilter[0];
    private ChangeListener mListener;

    /**
     * Told of every change: the view that shows the text.
     *
     * @hide
     */
    public interface ChangeListener {
        void beforeChange(int start, int before, int after);

        void afterChange(int start, int before, int after);
    }

    /** @hide */
    public void setChangeListener(ChangeListener listener) {
        mListener = listener;
    }

    private Editable change(int start, int end, CharSequence source) {
        final String text = source.toString();
        if (mListener != null) mListener.beforeChange(start, end - start, text.length());
        mText.replace(start, end, text);
        mSpans.replaced(start, end, text.length());
        mSpans.copy(source, 0, text.length(), start);
        if (mListener != null) mListener.afterChange(start, end - start, text.length());
        return this;
    }

    public SpannableStringBuilder() {
        this("");
    }

    public SpannableStringBuilder(CharSequence text) {
        this(text != null ? text : "", 0, text != null ? text.length() : 0);
    }

    public SpannableStringBuilder(CharSequence text, int start, int end) {
        mText = new StringBuilder(text.toString().substring(start, end));
        mSpans.copy(text, start, end, 0);
    }

    public Editable replace(int st, int en, CharSequence source, int start, int end) {
        CharSequence repl = source.subSequence(start, end);
        for (InputFilter f : mFilters) {
            CharSequence r = f.filter(repl, 0, repl.length(), this, st, en);
            if (r != null) repl = r;
        }
        return change(st, en, repl);
    }

    public Editable replace(int st, int en, CharSequence text) {
        return replace(st, en, text, 0, text.length());
    }

    public Editable insert(int where, CharSequence text) {
        return replace(where, where, text);
    }

    public Editable delete(int st, int en) {
        return change(st, en, "");
    }

    public Editable append(CharSequence text) {
        return replace(mText.length(), mText.length(), text);
    }

    public Editable append(CharSequence text, int start, int end) {
        return replace(mText.length(), mText.length(), text, start, end);
    }

    public SpannableStringBuilder append(CharSequence text, Object what, int flags) {
        final int start = length();
        append(text);
        setSpan(what, start, length(), flags);
        return this;
    }

    public void clearSpans() {
        mSpans.clear();
    }

    public void getChars(int start, int end, char[] dest, int destoff) {
        mText.getChars(start, end, dest, destoff);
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

    public Editable append(char text) {
        return append(String.valueOf(text));
    }

    public void clear() {
        change(0, mText.length(), "");
    }

    public void setFilters(InputFilter[] filters) {
        mFilters = filters != null ? filters : new InputFilter[0];
    }

    public InputFilter[] getFilters() {
        return mFilters;
    }

    public int length() {
        return mText.length();
    }

    public char charAt(int index) {
        return mText.charAt(index);
    }

    public CharSequence subSequence(int start, int end) {
        return new SpannableStringBuilder(this, start, end);
    }

    public String toString() {
        return mText.toString();
    }
}
