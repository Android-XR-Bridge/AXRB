package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.text.BidiFormatter;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.TextDirectionHeuristic;
import android.text.TextDirectionHeuristics;
import java.util.Locale;

/** Texts that are written from right to left, and those of the other direction in them. The wanted answers are Android 16's. */
final class Directions {
    private static final String HEBREW = "\u05e9\u05dc\u05d5\u05dd";

    private Directions() {}

    static void run() {
        final TextDirectionHeuristic[] all = {TextDirectionHeuristics.LTR, TextDirectionHeuristics.RTL, TextDirectionHeuristics.FIRSTSTRONG_LTR,
                TextDirectionHeuristics.FIRSTSTRONG_RTL, TextDirectionHeuristics.ANYRTL_LTR, TextDirectionHeuristics.LOCALE};
        final Locale before = Locale.getDefault();
        try {
            for (Locale language : new Locale[] {Locale.US, new Locale("ar")}) {
                Locale.setDefault(language);
                final String own = language == Locale.US ? "0" : "1";
                same(answers(all, ""), "01010" + own);
                same(answers(all, "12, "), "01010" + own);
                same(answers(all, "ab " + HEBREW), "01001" + own);
                same(answers(all, "12 " + HEBREW + " ab"), "01111" + own);
                same(answers(all, "\u2067" + HEBREW + "\u2069 ab"), "01000" + own);  // the part between the marks does not count
                same(answers(all, "\ud802\udc00"), "01111" + own);  // a letter of two chars
                same(BidiFormatter.getInstance().isRtlContext(), language != Locale.US);
            }
        } finally {
            Locale.setDefault(before);
        }
        same(TextDirectionHeuristics.ANYRTL_LTR.isRtl("ab" + HEBREW, 0, 2), false);
        same(TextDirectionHeuristics.FIRSTSTRONG_LTR.isRtl(("ab" + HEBREW).toCharArray(), 2, 4), true);
        fails(IllegalArgumentException.class, () -> TextDirectionHeuristics.LTR.isRtl((CharSequence) null, 0, 0));
        fails(IllegalArgumentException.class, () -> TextDirectionHeuristics.FIRSTSTRONG_LTR.isRtl("ab", 1, 2));

        final BidiFormatter english = BidiFormatter.getInstance(Locale.US), hebrew = BidiFormatter.getInstance(new Locale("iw"));
        same(shown(english.unicodeWrap("ab")), "ab");
        same(shown(english.unicodeWrap("")), "");
        same(shown(english.unicodeWrap(HEBREW)), "<lrm><rle>" + HEBREW + "<pdf><lrm>");
        same(shown(hebrew.unicodeWrap(HEBREW)), HEBREW);
        same(shown(hebrew.unicodeWrap("+49 30 123")), "<rlm><lre>+49 30 123<pdf><rlm>");
        same(shown(english.unicodeWrap("ab " + HEBREW)), "ab " + HEBREW + "<lrm>");  // it ends in the other direction
        same(shown(english.unicodeWrap(HEBREW + " ab", TextDirectionHeuristics.LTR)), "<lrm>" + HEBREW + " ab");
        same(shown(english.unicodeWrap("1 \u202b2\u202c", TextDirectionHeuristics.LTR)), "<lrm>1 <rle>2<pdf><lrm>");  // here the marks in it say so
        same(shown(english.unicodeWrap(HEBREW, false)), "<rle>" + HEBREW + "<pdf>");
        same(shown(new BidiFormatter.Builder(true).stereoReset(false).build().unicodeWrap("ab")), "<lre>ab<pdf><rlm>");
        same(english.unicodeWrap((String) null), null);
        same(new BidiFormatter.Builder(false).build(), english);
        same(new BidiFormatter.Builder(false).setTextDirectionHeuristic(TextDirectionHeuristics.RTL).build().isRtl("ab"), true);

        final SpannableString styled = new SpannableString(HEBREW);
        styled.setSpan("bold", 1, 3, 0);
        final Spanned wrapped = (Spanned) english.unicodeWrap((CharSequence) styled);  // the styles stay where they were
        same(wrapped.getSpanStart("bold") + " " + wrapped.getSpanEnd("bold"), "3 5");
    }

    private static String answers(TextDirectionHeuristic[] all, String text) {
        final StringBuilder answers = new StringBuilder();
        for (TextDirectionHeuristic one : all) answers.append(one.isRtl(text, 0, text.length()) ? 1 : 0);
        return answers.toString();
    }

    private static String shown(String text) {
        return text.replace("\u200e", "<lrm>").replace("\u200f", "<rlm>").replace("\u202a", "<lre>").replace("\u202b", "<rle>").replace("\u202c", "<pdf>");
    }
}
