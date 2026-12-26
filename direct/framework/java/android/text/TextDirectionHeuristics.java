package android.text;

import java.nio.CharBuffer;
import java.util.Locale;

/** The ways to find the direction of a text. All but LOCALE and the first two look at its letters. */
public class TextDirectionHeuristics {
    public static final TextDirectionHeuristic LTR = new Heuristic(Look.NOWHERE, false);
    public static final TextDirectionHeuristic RTL = new Heuristic(Look.NOWHERE, true);
    /** What the first letter says, and left to right without any letter. */
    public static final TextDirectionHeuristic FIRSTSTRONG_LTR = new Heuristic(Look.FIRST, false);
    public static final TextDirectionHeuristic FIRSTSTRONG_RTL = new Heuristic(Look.FIRST, true);
    /** Right to left if any letter is from such a script. */
    public static final TextDirectionHeuristic ANYRTL_LTR = new Heuristic(Look.ANY_RTL, false);
    /** That of the default language. */
    public static final TextDirectionHeuristic LOCALE = new Heuristic(Look.NOWHERE, false) {
        @Override
        boolean otherwise() {
            return TextUtils.getLayoutDirectionFromLocale(Locale.getDefault()) != 0;
        }
    };

    private enum Look {
        NOWHERE, FIRST, ANY_RTL
    }

    private static class Heuristic implements TextDirectionHeuristic {
        private final Look look;
        private final boolean otherwise;

        Heuristic(Look look, boolean otherwise) {
            this.look = look;
            this.otherwise = otherwise;
        }

        /** The answer for a text without letters. */
        boolean otherwise() {
            return otherwise;
        }

        @Override
        public boolean isRtl(char[] array, int start, int count) {
            return isRtl(CharBuffer.wrap(array), start, count);
        }

        @Override
        public boolean isRtl(CharSequence cs, int start, int count) {
            if (cs == null || start < 0 || count < 0 || cs.length() - count < start) throw new IllegalArgumentException();
            if (look == Look.NOWHERE) return otherwise();
            int isolates = 0;
            boolean ltr = false;
            for (int i = start, c; i < start + count; i += Character.charCount(c)) {
                c = Character.codePointAt(cs, i);
                if (c >= 0x2066 && c <= 0x2068) {
                    ++isolates;
                } else if (c == 0x2069) {
                    if (isolates > 0) --isolates;
                } else if (isolates == 0) {  // what is between two such marks has a direction of its own
                    final int direction = direction(c);
                    if (direction > 0) return true;
                    if (direction < 0) {
                        if (look == Look.FIRST) return false;
                        ltr = true;
                    }
                }
            }
            return !ltr && otherwise();
        }
    }

    /** 1 for a letter that is written from right to left, -1 for one from left to right, 0 for all else. */
    static int direction(int c) {
        switch (Character.getDirectionality(c)) {
            case Character.DIRECTIONALITY_LEFT_TO_RIGHT:
                return -1;
            case Character.DIRECTIONALITY_RIGHT_TO_LEFT:
            case Character.DIRECTIONALITY_RIGHT_TO_LEFT_ARABIC:
                return 1;
            case Character.DIRECTIONALITY_UNDEFINED:
                return unassigned(c);
            default:
                return 0;
        }
    }

    /** Characters that Unicode has not given out yet have a direction too (DerivedBidiClass.txt), by their block. */
    private static int unassigned(int c) {
        if (c >= 0x0590 && c <= 0x08FF || c >= 0xFB1D && c <= 0xFDCF || c >= 0xFDF0 && c <= 0xFDFF || c >= 0xFE70 && c <= 0xFEFF
                || c >= 0x10800 && c <= 0x10FFF || c >= 0x1E800 && c <= 0x1EFFF) return 1;
        final boolean none = c >= 0x2065 && c <= 0x2069 || c >= 0xFFF0 && c <= 0xFFF8 || c >= 0xE0000 && c <= 0xE0FFF  // not shown
                || c >= 0xFDD0 && c <= 0xFDEF || (c & 0xFFFE) == 0xFFFE || c >= 0x20A0 && c <= 0x20CF || c >= 0xD800 && c <= 0xDFFF;
        return none ? 0 : -1;
    }
}
