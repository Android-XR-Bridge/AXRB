package com.axrb.runtime;

import java.text.DecimalFormatSymbols;
import java.time.DateTimeException;
import java.time.chrono.IsoChronology;
import java.time.format.DateTimeFormatterBuilder;
import java.time.format.FormatStyle;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Locale;

/**
 * Finds the pattern in which people of a locale expect to see some fields of a date or a time: "yMMMd" is "MMM d, y" in the
 * United States and "d. MMM y" in Germany.
 *
 * The JDK has the patterns for common sets of fields (CLDR's availableFormats). What is asked for is seldom exactly one of
 * them, so this follows CLDR's rules for the rest (Unicode Technical Standard 35, part 4, "Matching Skeletons"): the nearest
 * pattern is taken, its fields get the asked width, and a date and a time are put together as the locale does it.
 */
public final class DatePatterns {
    /** The fields that a pattern can have, one entry for all letters that mean the same field. The first ones make up a date. */
    private static final String[] FIELDS = {"Gyu", "", "Qq", "ML", "w", "W", "Ece", "D", "F", "d", "ab" + "B", "HhkK", "m", "s", "S", "vzZOVXx"};
    private static final int YEAR = 1, QUARTER = 2, MONTH = 3, WEEKDAY = 6, DAY_PERIOD = 10, HOUR = 11, SECOND = 13, FRACTION = 14;
    private static final int COUNT = 16;
    private static final int DATE = (1 << DAY_PERIOD) - 1, TIME = (1 << COUNT) - 1 & ~DATE;

    /** Sets of fields that CLDR has patterns for in many languages, narrow ones first. */
    private static final String[] LISTED = ("d E Ed EEEEd M Md MMd MMdd MEd MMM MMMd MMMdd MMMEd MMMMd MMMMdd MMMMEd MMMMEEEEd y yM yMM yMd yMMdd yMEd"
            + " yMMM yMMMd yMMMEd yMMMM yMMMMd yMMMMEd yMMMMEEEEd yQQQ yQQQQ Gy GyMd GyMMM GyMMMd GyMMMEd GyMMMM GyMMMMd GyMMMMEd"
            + " h H hm Hm HHmm hms Hms HHmmss ms mmss hmv Hmv hmsv Hmsv Ehm EHm Ehms EHms").split(" ");

    /** What stands between a date with the month in full and a time, where that is a word. */
    private static final String AT = " en=at de=um fr=\u00e0 nl=om it=alle.ore pt=\u00e0s da=kl. nb=kl. nn=kl. no=kl. sv=kl. is=kl. fi=klo ru=\u0432 bg=\u0432"
            + " uk=\u043e be=\u0443 cs=v sk=o sl=ob hr=u ro=la in=pukul id=pukul ms=pada el=\u03c3\u03c4\u03b9\u03c2 af=om ar=\u0641\u064a"
            + " iw=\u05d1\u05e9\u05e2\u05d4 he=\u05d1\u05e9\u05e2\u05d4 fa=\u0633\u0627\u0639\u062a th=\u0e40\u0e27\u0e25\u0e32 ";

    /** The pattern of one locale for one set of fields. */
    private static final class Entry {
        final Skeleton fields;
        final String pattern;
        /** From CLDR's list, so the widths in the pattern are right for the widths in fields. */
        final boolean listed;

        Entry(Skeleton fields, String pattern, boolean listed) {
            this.fields = fields;
            this.pattern = pattern;
            this.listed = listed;
        }
    }

    /** The fields of a pattern or of a request: for each one its letter and how often it is there. */
    private static final class Skeleton {
        final char[] letter = new char[COUNT];
        final int[] width = new int[COUNT];

        Skeleton(String text) {
            for (int i = 0, end; i < text.length(); i = end) {
                end = i + 1;
                final char c = text.charAt(i);
                if (c == '\'') {
                    end = text.indexOf('\'', end) + 1;
                    if (end == 0) break;
                    continue;
                }
                while (end < text.length() && text.charAt(end) == c) end++;
                final int field = field(c);
                if (field < 0 || width[field] != 0) continue;
                letter[field] = c;
                width[field] = end - i;
            }
            if (width[MINUTE] != 0 && width[FRACTION] != 0 && width[SECOND] == 0) set(SECOND, 's');
            if (letter[HOUR] == 'h' || letter[HOUR] == 'K') {
                if (width[DAY_PERIOD] == 0) set(DAY_PERIOD, 'a');
            } else if (width[HOUR] != 0) {
                width[DAY_PERIOD] = 0;
            }
        }

        private void set(int field, char c) {
            letter[field] = c;
            width[field] = 1;
        }

        int mask() {
            int mask = 0;
            for (int i = 0; i < COUNT; i++) mask |= width[i] != 0 ? 1 << i : 0;
            return mask;
        }

        /** Months, weekdays and so on are numbers when they are short, and else words of several lengths. */
        boolean isNumber(int field) {
            return kind(field) > 0;
        }

        /** Two fields are the nearer the smaller the difference of their kinds is. Numbers are above 0, words below. */
        int kind(int field) {
            final char c = letter[field];
            final int n = width[field];
            if (n == 0) return 0;
            switch (c) {
                case 'M': case 'Q':
                    return n < 3 ? NUMBER + n : word(n);
                case 'L': case 'q':
                    return n < 3 ? NUMBER + STEP + n : word(n) - STEP;
                case 'E':
                    return word(Math.max(n, 3));
                case 'c':
                    return n < 3 ? NUMBER + 2 * STEP + n : word(n) - 2 * STEP;
                case 'e':
                    return n < 3 ? NUMBER + STEP + n : word(n) - STEP;
                case 'G': case 'a': case 'z':
                    return word(Math.max(n, 3));
                case 'b': case 'Z':
                    return word(Math.max(n, 3)) - STEP;
                case 'B': case 'v':
                    return word(Math.max(n, 3)) - 2 * STEP;
                case 'O': case 'V': case 'X': case 'x':
                    return word(Math.max(n, 3)) - 3 * STEP;
                case 'H':
                    return NUMBER + 10 * STEP + n;
                case 'k':
                    return NUMBER + 11 * STEP + n;
                case 'K': case 'Y': case 'u':
                    return NUMBER + STEP + n;
                default:
                    return NUMBER + n;
            }
        }

        private static int word(int n) {
            return n == 3 ? -0x103 : n == 4 ? -0x104 : n == 5 ? -0x101 : -0x102;
        }
    }

    private static final int MINUTE = 12, NUMBER = 0x100, STEP = 0x10, EXTRA = 0x10000, MISSING = 0x1000;

    private static int field(char c) {
        if (c == 'G') return 0;
        if (c == 'y' || c == 'Y' || c == 'u') return YEAR;
        for (int i = QUARTER; i < COUNT; i++) {
            if (FIELDS[i].indexOf(c) >= 0) return i;
        }
        return -1;
    }

    /** What is known of a few locales: an app asks for one or two. */
    private static final HashMap<Locale, DatePatterns> sLocales = new HashMap<>();

    private final Locale mLocale;
    private final char mHour;
    private final ArrayList<Entry> mEntries = new ArrayList<>();
    private final HashMap<String, String> mKnown = new HashMap<>();

    /** The pattern for DateTimeFormatter. SimpleDateFormat knows it too but for c, the weekday that stands alone. skeleton: the letters of the fields in any order; j is the locale's hour. */
    public static String best(Locale locale, String skeleton) {
        synchronized (sLocales) {
            DatePatterns patterns = sLocales.get(locale);
            if (patterns == null) {
                if (sLocales.size() > 8) sLocales.clear();
                sLocales.put(locale, patterns = new DatePatterns(locale));
            }
            if (patterns.mKnown.size() > 100) patterns.mKnown.clear();
            return patterns.mKnown.computeIfAbsent(skeleton, patterns::find);
        }
    }

    private DatePatterns(Locale locale) {
        mLocale = locale;
        // The fields alone, then the styles that every locale has, then the list. What comes later is better.
        for (String one : new String[] {"G", "y", "Q", "M", "w", "W", "E", "d", "D", "F", "a", "H", "m", "s", "S", "v"}) add(one, one, false, false);
        char hour = 'H';
        for (FormatStyle style : FormatStyle.values()) {
            final String date = styled(style, null), time = styled(null, style);
            add(date, date, false, false);
            add(time, time, false, false);
            if (style == FormatStyle.SHORT) hour = new Skeleton(time).letter[HOUR];
        }
        mHour = hour;
        final HashMap<String, String> found = new HashMap<>();
        for (String fields : LISTED) {
            final String pattern = listed(locale, fields);
            if (pattern == null) continue;
            found.put(fields, pattern);
            // The JDK gives the pattern of a narrower field when it has none for a wide one.
            final String day = fields.replace("EEEE", "E").replace("dd", "d").replace("HH", "H").replace("mmss", "ms");
            final String month = day.contains("MMMM") ? day.replace("MMMM", "MMM") : day.contains("MMM") ? day : day.replace("MM", "M");
            if (!day.equals(fields) && pattern.equals(found.get(day)) || !month.equals(fields) && pattern.equals(found.get(month))
                    || fields.endsWith("MMMdd") && pattern.equals(found.get("MMdd"))) continue;
            add(fields, pattern, true, fields.length() == 1 || !pattern.equals(listed(Locale.ROOT, fields)));
        }
    }

    private String styled(FormatStyle date, FormatStyle time) {
        return DateTimeFormatterBuilder.getLocalizedDateTimePattern(date, time, IsoChronology.INSTANCE, mLocale);
    }

    private static String listed(Locale locale, String fields) {
        try {
            return DateTimeFormatterBuilder.getLocalizedDateTimePattern(fields, IsoChronology.INSTANCE, locale);
        } catch (DateTimeException | IllegalArgumentException e) {
            return null;
        }
    }

    /** better: takes the place of what is there for the same fields, or for the same ones with other widths. */
    private void add(String fields, String pattern, boolean listed, boolean better) {
        final Entry entry = new Entry(new Skeleton(fields), pattern, listed);
        int at = mEntries.size();
        for (int i = 0; i < mEntries.size(); i++) {
            final Skeleton known = mEntries.get(i).fields;
            if (!same(known, entry.fields)) continue;
            if (!better) return;
            if (Arrays.equals(known.width, entry.fields.width)) at = i;
        }
        if (at < mEntries.size()) mEntries.set(at, entry);
        else mEntries.add(entry);
    }

    private static boolean same(Skeleton a, Skeleton b) {
        for (int i = 0; i < COUNT; i++) {
            if (a.kind(i) == b.kind(i)) continue;
            if (a.width[i] == 0 || b.width[i] == 0 || !a.isNumber(i) || !b.isNumber(i) || a.letter[i] != b.letter[i]) return false;
        }
        return true;
    }

    private String find(String asked) {
        final StringBuilder text = new StringBuilder();
        for (int i = 0, end; i < asked.length(); i = end) {
            end = i + 1;
            final char c = asked.charAt(i);
            while (end < asked.length() && asked.charAt(end) == c) end++;
            if (c != 'j' && c != 'J' && c != 'C') {
                text.append(asked, i, end);
                continue;
            }
            // One or two letters: the width of the hour. Further pairs make the word for the half of the day longer.
            final int n = end - i;
            if (c != 'J' && (mHour == 'h' || mHour == 'K')) text.append("a".repeat(n < 3 ? 1 : 3 + (n - 1 >> 1)));
            text.append(c == 'J' ? "H" : String.valueOf(mHour).repeat(2 - (n & 1)));
        }
        final Skeleton want = new Skeleton(text.toString());
        final Entry all = nearest(want, want.mask());
        String pattern;
        if (all.fields.mask() == want.mask()) {
            pattern = widen(all, want);
        } else {
            final String date = together(want, want.mask() & DATE), time = together(want, want.mask() & TIME);
            if (date == null || time == null) {
                pattern = date != null ? date : time != null ? time : "";
            } else {
                pattern = join(date, time, want);
            }
        }
        return asked.indexOf('J') >= 0 && mHour != 'H' ? letters(pattern, 'H', mHour) : pattern;
    }

    private String join(String date, String time, Skeleton want) {
        final int month = want.width[MONTH];
        final int word = AT.indexOf(" " + mLocale.getLanguage() + "=");
        if (month == 4 && word >= 0) {
            final String at = AT.substring(AT.indexOf('=', word) + 1, AT.indexOf(' ', word + 1));
            return date + " '" + at.replaceAll("[.](?=.)", " ") + "' " + time;
        }
        // Date and time of the locale's own pattern give way to those that were asked for.
        final FormatStyle style = month == 4 ? FormatStyle.LONG : month == 3 ? FormatStyle.MEDIUM : FormatStyle.SHORT;
        final String own = styled(style, FormatStyle.SHORT), d = styled(style, null), t = styled(null, FormatStyle.SHORT);
        final int at = own.indexOf(d);
        if (at < 0) return date + " " + time;
        return own.substring(0, at).replace(t, time) + date + own.substring(at + d.length()).replace(t, time);
    }

    /** Pattern for the fields in mask; more than one pattern in a row when none has them all. Null for no fields. */
    private String together(Skeleton want, int mask) {
        String result = null;
        while (mask != 0) {
            final Entry entry = nearest(want, mask);
            String part = widen(entry, want);
            if ((mask & 1 << SECOND) != 0 && (mask & 1 << FRACTION) != 0 && entry.fields.width[SECOND] != 0) {
                // The part of a second goes with the second, after the locale's decimal point.
                final int after = letters(part, 's', '\0').lastIndexOf('\0') + 1;
                part = part.substring(0, after) + DecimalFormatSymbols.getInstance(mLocale).getDecimalSeparator()
                        + "S".repeat(want.width[FRACTION]) + part.substring(after);
                mask &= ~(1 << FRACTION);
            }
            result = result == null ? part : result + " " + part;
            final int left = mask & ~entry.fields.mask();
            if (left == mask) break;
            mask = left;
        }
        return result;
    }

    private Entry nearest(Skeleton want, int mask) {
        Entry best = null;
        int distance = Integer.MAX_VALUE, missing = -1;
        for (Entry e : mEntries) {
            int d = 0, m = 0;
            for (int i = 0; i < COUNT; i++) {
                final int a = (mask & 1 << i) != 0 ? want.kind(i) : 0, b = e.fields.kind(i);
                if (a == b) continue;
                if (b == 0) m |= 1 << i;
                d += a == 0 ? EXTRA : b == 0 ? MISSING : Math.abs(a - b);
            }
            if (d < distance || d == distance && missing < m) {
                best = e;
                distance = d;
                missing = m;
            }
        }
        return best;
    }

    /** Gives the fields of a pattern the widths that were asked for. */
    private static String widen(Entry entry, Skeleton want) {
        final String pattern = entry.pattern;
        final StringBuilder out = new StringBuilder();
        for (int i = 0, end; i < pattern.length(); i = end) {
            end = i + 1;
            char c = pattern.charAt(i);
            if (c == '\'') {
                final int close = pattern.indexOf('\'', end);
                end = close < 0 ? pattern.length() : close + 1;
                out.append(pattern, i, end);
                continue;
            }
            while (end < pattern.length() && pattern.charAt(end) == c) end++;
            final int field = field(c);
            int width = end - i;
            if (field >= 0 && want.width[field] != 0) {
                final int asked = want.letter[field] == 'E' ? Math.max(want.width[field], 3) : want.width[field];
                final boolean number = isNumber(c, width);
                // The locale decides about the width of hours, minutes and seconds, and whether a month is a number.
                if (field != HOUR && field != MINUTE && field != SECOND && !(entry.listed
                        && (entry.fields.width[field] == asked || number != entry.fields.isNumber(field)))) {
                    width = asked;
                }
                if (field != HOUR && field != MONTH && field != WEEKDAY && (field != YEAR || want.letter[field] == 'Y')) c = want.letter[field];
            }
            for (int k = 0; k < width; k++) out.append(c);
        }
        return out.toString();
    }

    private static boolean isNumber(char c, int width) {
        return "GEaBbzvZOVXx".indexOf(c) < 0 && (width < 3 || "MLQqce".indexOf(c) < 0);
    }

    /** Another letter for a field, but not in the words of the pattern. */
    public static String letters(String pattern, char from, char to) {
        final StringBuilder out = new StringBuilder(pattern);
        boolean quoted = false;
        for (int i = 0; i < out.length(); i++) {
            if (out.charAt(i) == '\'') quoted = !quoted;
            else if (!quoted && out.charAt(i) == from) out.setCharAt(i, to);
        }
        return out.toString();
    }
}
