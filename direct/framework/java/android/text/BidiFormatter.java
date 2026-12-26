package android.text;

import java.util.Locale;

/**
 * Puts a text of one direction into a sentence of the other (a phone number into a Hebrew one), with Unicode's invisible marks around
 * it, so that neither changes the order of the other.
 */
public final class BidiFormatter {
    private static final char LRE = '\u202A', RLE = '\u202B', PDF = '\u202C';
    private static final String LRM = "\u200E", RLM = "\u200F";
    private static final BidiFormatter IN_LTR = new BidiFormatter(false, true, TextDirectionHeuristics.FIRSTSTRONG_LTR);
    private static final BidiFormatter IN_RTL = new BidiFormatter(true, true, TextDirectionHeuristics.FIRSTSTRONG_LTR);

    private final boolean mRtlContext, mStereoReset;
    private final TextDirectionHeuristic mHeuristic;

    private BidiFormatter(boolean rtlContext, boolean stereoReset, TextDirectionHeuristic heuristic) {
        mRtlContext = rtlContext;
        mStereoReset = stereoReset;
        mHeuristic = heuristic;
    }

    public static BidiFormatter getInstance() {
        return getInstance(Locale.getDefault());
    }

    public static BidiFormatter getInstance(boolean rtlContext) {
        return rtlContext ? IN_RTL : IN_LTR;
    }

    public static BidiFormatter getInstance(Locale locale) {
        return getInstance(TextUtils.getLayoutDirectionFromLocale(locale) != 0);
    }

    public static final class Builder {
        private final boolean mRtlContext;
        private boolean mStereoReset = true;
        private TextDirectionHeuristic mHeuristic = IN_LTR.mHeuristic;

        public Builder() {
            this(Locale.getDefault());
        }

        public Builder(boolean rtlContext) {
            mRtlContext = rtlContext;
        }

        public Builder(Locale locale) {
            this(TextUtils.getLayoutDirectionFromLocale(locale) != 0);
        }

        /** Whether what stands before the text needs a mark too. */
        public Builder stereoReset(boolean stereoReset) {
            mStereoReset = stereoReset;
            return this;
        }

        public Builder setTextDirectionHeuristic(TextDirectionHeuristic heuristic) {
            mHeuristic = heuristic;
            return this;
        }

        public BidiFormatter build() {
            return mStereoReset && mHeuristic == IN_LTR.mHeuristic ? getInstance(mRtlContext) : new BidiFormatter(mRtlContext, mStereoReset, mHeuristic);
        }
    }

    public boolean isRtlContext() {
        return mRtlContext;
    }

    public boolean getStereoReset() {
        return mStereoReset;
    }

    public boolean isRtl(String str) {
        return isRtl((CharSequence) str);
    }

    public boolean isRtl(CharSequence str) {
        return mHeuristic.isRtl(str, 0, str.length());
    }

    public String unicodeWrap(String str) {
        return unicodeWrap(str, mHeuristic, true);
    }

    public CharSequence unicodeWrap(CharSequence str) {
        return unicodeWrap(str, mHeuristic, true);
    }

    public String unicodeWrap(String str, boolean isolate) {
        return unicodeWrap(str, mHeuristic, isolate);
    }

    public CharSequence unicodeWrap(CharSequence str, boolean isolate) {
        return unicodeWrap(str, mHeuristic, isolate);
    }

    public String unicodeWrap(String str, TextDirectionHeuristic heuristic) {
        return unicodeWrap(str, heuristic, true);
    }

    public CharSequence unicodeWrap(CharSequence str, TextDirectionHeuristic heuristic) {
        return unicodeWrap(str, heuristic, true);
    }

    public String unicodeWrap(String str, TextDirectionHeuristic heuristic, boolean isolate) {
        return str == null ? null : unicodeWrap((CharSequence) str, heuristic, isolate).toString();
    }

    /** isolate: also keeps apart what stands before and after the text. */
    public CharSequence unicodeWrap(CharSequence str, TextDirectionHeuristic heuristic, boolean isolate) {
        if (str == null) return null;
        final boolean rtl = heuristic.isRtl(str, 0, str.length());
        final SpannableStringBuilder out = new SpannableStringBuilder();  // keeps the styles of the text
        if (mStereoReset && isolate) out.append(mark(rtl, first(str)));
        if (rtl != mRtlContext) out.append(rtl ? RLE : LRE).append(str).append(PDF);
        else out.append(str);
        if (isolate) out.append(mark(rtl, last(str)));
        return out;
    }

    /** The mark that is needed at one end of a text, whose direction at that end is `end`. */
    private String mark(boolean rtl, int end) {
        if (rtl == mRtlContext && end != (mRtlContext ? -1 : 1)) return "";
        return mRtlContext ? RLM : LRM;
    }

    // The direction at an end is that of the letter there. If the text has a part of its own between two marks there, it is the direction of that part.

    private static int first(CharSequence s) {
        int level = 0;
        for (int i = 0; i < s.length(); ) {
            final int c = Character.codePointAt(s, i), step = step(c);
            i += Character.charCount(c);
            if (step != 0) {
                level += step;
            } else if (Character.getDirectionality(c) != Character.DIRECTIONALITY_BOUNDARY_NEUTRAL) {
                if (level != 0) return enclosing(s, i, level);
                if (letter(c) != 0) return letter(c);
            }
        }
        return 0;
    }

    /** The direction that was set where the level became this. */
    private static int enclosing(CharSequence s, int i, int level) {
        for (int at = level; i > 0; ) {
            final int c = Character.codePointBefore(s, i), step = step(c);
            i -= Character.charCount(c);
            if (step > 0 && at == level) return set(c);
            at -= step;
        }
        return 0;
    }

    private static int last(CharSequence s) {
        int level = 0, inside = 0;
        for (int i = s.length(); i > 0; ) {
            final int c = Character.codePointBefore(s, i), step = step(c);
            i -= Character.charCount(c);
            if (step > 0 && inside == level) return set(c);
            level -= step;
            if (step != 0 || Character.getDirectionality(c) == Character.DIRECTIONALITY_BOUNDARY_NEUTRAL) continue;
            if (level == 0 && letter(c) != 0) return letter(c);
            if (inside == 0) inside = level;
        }
        return 0;
    }

    private static int letter(int c) {
        final byte d = Character.getDirectionality(c);
        return d == Character.DIRECTIONALITY_LEFT_TO_RIGHT ? -1
                : d == Character.DIRECTIONALITY_RIGHT_TO_LEFT || d == Character.DIRECTIONALITY_RIGHT_TO_LEFT_ARABIC ? 1 : 0;
    }

    /** 1 for a mark that begins a part with a direction, -1 for the mark at its end. */
    private static int step(int c) {
        return c == PDF ? -1 : c == LRE || c == RLE || c == '\u202D' || c == '\u202E' ? 1 : 0;
    }

    private static int set(int c) {
        return c == LRE || c == '\u202D' ? -1 : 1;
    }
}
