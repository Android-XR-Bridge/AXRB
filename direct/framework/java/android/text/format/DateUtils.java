package android.text.format;

import android.content.Context;
import com.axrb.runtime.DatePatterns;
import java.text.DateFormatSymbols;
import java.time.DayOfWeek;
import java.time.Instant;
import java.time.Month;
import java.time.ZoneId;
import java.time.ZonedDateTime;
import java.time.format.DateTimeFormatter;
import java.time.format.TextStyle;
import java.time.temporal.ChronoField;
import java.time.temporal.ChronoUnit;
import java.util.Calendar;
import java.util.Formatter;
import java.util.Locale;
import java.util.TimeZone;

/** Dates, times and spans of time in words, in the default language. */
public class DateUtils {
    public static final long SECOND_IN_MILLIS = 1000;
    public static final long MINUTE_IN_MILLIS = SECOND_IN_MILLIS * 60;
    public static final long HOUR_IN_MILLIS = MINUTE_IN_MILLIS * 60;
    public static final long DAY_IN_MILLIS = HOUR_IN_MILLIS * 24;
    public static final long WEEK_IN_MILLIS = DAY_IN_MILLIS * 7;
    public static final long YEAR_IN_MILLIS = WEEK_IN_MILLIS * 52;

    public static final int FORMAT_SHOW_TIME = 0x00001;
    public static final int FORMAT_SHOW_WEEKDAY = 0x00002;
    public static final int FORMAT_SHOW_YEAR = 0x00004;
    public static final int FORMAT_NO_YEAR = 0x00008;
    public static final int FORMAT_SHOW_DATE = 0x00010;
    public static final int FORMAT_NO_MONTH_DAY = 0x00020;
    public static final int FORMAT_12HOUR = 0x00040;
    public static final int FORMAT_24HOUR = 0x00080;
    public static final int FORMAT_UTC = 0x02000;
    public static final int FORMAT_ABBREV_TIME = 0x04000;
    public static final int FORMAT_ABBREV_WEEKDAY = 0x08000;
    public static final int FORMAT_ABBREV_MONTH = 0x10000;
    public static final int FORMAT_NUMERIC_DATE = 0x20000;
    public static final int FORMAT_ABBREV_RELATIVE = 0x40000;
    public static final int FORMAT_ABBREV_ALL = 0x80000;

    public static final int LENGTH_LONG = 10;
    public static final int LENGTH_MEDIUM = 20;
    public static final int LENGTH_SHORT = 30;
    public static final int LENGTH_SHORTER = 40;
    public static final int LENGTH_SHORTEST = 50;

    /** dayOfWeek: Calendar.SUNDAY and so on. */
    public static String getDayOfWeekString(int dayOfWeek, int abbrev) {
        return DayOfWeek.of((dayOfWeek + 5) % 7 + 1).getDisplayName(style(abbrev), Locale.getDefault());
    }

    /** month: Calendar.JANUARY and so on. */
    public static String getMonthString(int month, int abbrev) {
        return Month.of(month + 1).getDisplayName(style(abbrev), Locale.getDefault());
    }

    public static String getAMPMString(int ampm) {
        return DateFormatSymbols.getInstance(Locale.getDefault()).getAmPmStrings()[ampm - Calendar.AM];
    }

    private static TextStyle style(int abbrev) {
        return abbrev == LENGTH_LONG ? TextStyle.FULL : abbrev == LENGTH_SHORTEST ? TextStyle.NARROW : TextStyle.SHORT;
    }

    // --- how long ago -------------------------------------------------------------------------

    /**
     * Words for one unit or more of it, ago and ahead, in full and short: "unit;units". Only for languages that are here; the
     * others get the date or the time itself, which is right in every language.
     */
    private static final String[][] RELATIVE = {
        {"en", "# second ago;# seconds ago", "in # second;in # seconds", "# sec. ago", "in # sec.",
            "# minute ago;# minutes ago", "in # minute;in # minutes", "# min. ago", "in # min.",
            "# hour ago;# hours ago", "in # hour;in # hours", "# hr. ago", "in # hr.",
            "# day ago;# days ago", "in # day;in # days", "# day ago;# days ago", "in # day;in # days",
            "# week ago;# weeks ago", "in # week;in # weeks", "# wk. ago", "in # wk."},
        {"de", "vor # Sekunde;vor # Sekunden", "in # Sekunde;in # Sekunden", "vor # Sek.", "in # Sek.",
            "vor # Minute;vor # Minuten", "in # Minute;in # Minuten", "vor # Min.", "in # Min.",
            "vor # Stunde;vor # Stunden", "in # Stunde;in # Stunden", "vor # Std.", "in # Std.",
            "vor # Tag;vor # Tagen", "in # Tag;in # Tagen", "vor # Tag;vor # Tagen", "in # Tag;in # Tagen",
            "vor # Woche;vor # Wochen", "in # Woche;in # Wochen", "vor # Woche;vor # Wochen", "in # Woche;in # Wochen"},
    };

    /** From two days ago to two days ahead, where there is a word for it. */
    private static final String[][] DAYS = {{"en", null, "yesterday", "today", "tomorrow", null},
        {"de", "vorgestern", "gestern", "heute", "morgen", "\u00fcbermorgen"}};

    public static CharSequence getRelativeTimeSpanString(long startTime) {
        return getRelativeTimeSpanString(startTime, System.currentTimeMillis(), MINUTE_IN_MILLIS);
    }

    public static CharSequence getRelativeTimeSpanString(long time, long now, long minResolution) {
        return getRelativeTimeSpanString(time, now, minResolution, FORMAT_SHOW_DATE | FORMAT_SHOW_YEAR | FORMAT_ABBREV_MONTH);
    }

    public static CharSequence getRelativeTimeSpanString(long time, long now, long minResolution, int flags) {
        final long duration = Math.abs(now - time);
        final long[] units = {SECOND_IN_MILLIS, MINUTE_IN_MILLIS, HOUR_IN_MILLIS, DAY_IN_MILLIS, WEEK_IN_MILLIS};
        int unit = 0;
        while (unit < 4 && (duration >= units[unit + 1] || minResolution >= units[unit + 1])) unit++;
        if (unit == 4 && minResolution != WEEK_IN_MILLIS) {
            if ((flags & (FORMAT_NO_YEAR | FORMAT_SHOW_YEAR)) == 0) {
                flags |= at(time, null).getYear() == at(now, null).getYear() ? FORMAT_NO_YEAR : FORMAT_SHOW_YEAR;
            }
            return single(time, flags);
        }
        final Locale locale = Locale.getDefault();
        int language = 0;
        while (language < RELATIVE.length && !RELATIVE[language][0].equals(locale.getLanguage())) language++;
        if (language == RELATIVE.length) {
            return single(time, unit < 3 ? FORMAT_SHOW_TIME : flags | FORMAT_SHOW_DATE);
        }
        final boolean past = now >= time;
        long count = duration / units[unit];
        if (unit == 3) {
            count = Math.abs(ChronoUnit.DAYS.between(at(time, null).toLocalDate(), at(now, null).toLocalDate()));
            final String word = count > 2 ? null : DAYS[language][(int) (past ? 3 - count : 3 + count)];
            if (word != null) return capital(word);
        }
        final boolean small = (flags & (FORMAT_ABBREV_RELATIVE | FORMAT_ABBREV_ALL)) != 0;
        final String[] words = RELATIVE[language][1 + unit * 4 + (small ? 2 : 0) + (past ? 0 : 1)].split(";");
        return capital(words[count == 1 ? 0 : words.length - 1].replace("#", String.format(locale, "%d", count)));
    }

    private static String capital(String text) {
        return Character.toUpperCase(text.charAt(0)) + text.substring(1);
    }

    /** Relative as long as time is nearer than transitionResolution, with the time after it: "Yesterday, 3:24 PM". */
    public static CharSequence getRelativeDateTimeString(Context c, long time, long minResolution, long transitionResolution, int flags) {
        final long now = System.currentTimeMillis();
        final ZonedDateTime then = at(time, null), today = at(now, null);
        final CharSequence date;
        if (Math.abs(now - time) < Math.min(transitionResolution, WEEK_IN_MILLIS)) {
            final boolean otherDay = !then.toLocalDate().equals(today.toLocalDate());
            date = getRelativeTimeSpanString(time, now, otherDay ? Math.max(minResolution, DAY_IN_MILLIS) : minResolution, flags);
        } else {
            date = single(time, then.getYear() != today.getYear() ? FORMAT_SHOW_DATE | FORMAT_SHOW_YEAR | FORMAT_NUMERIC_DATE
                    : FORMAT_SHOW_DATE | FORMAT_NO_YEAR | FORMAT_ABBREV_MONTH);
        }
        return date + ", " + single(time, FORMAT_SHOW_TIME);
    }

    /** The time if it is today, else the date. */
    public static CharSequence getRelativeTimeSpanString(Context c, long millis) {
        return getRelativeTimeSpanString(c, millis, false);
    }

    /** withPreposition: "on Jan 3", "at 3:24 PM". English only, other languages get the date or the time alone. */
    public static CharSequence getRelativeTimeSpanString(Context c, long millis, boolean withPreposition) {
        final long now = System.currentTimeMillis();
        final ZonedDateTime then = at(millis, null), today = at(now, null);
        final boolean near = Math.abs(now - millis) < DAY_IN_MILLIS && then.getDayOfWeek() == today.getDayOfWeek();
        final String text = formatDateTime(c, millis, near ? FORMAT_SHOW_TIME
                : then.getYear() != today.getYear() ? FORMAT_SHOW_DATE | FORMAT_SHOW_YEAR | FORMAT_NUMERIC_DATE : FORMAT_SHOW_DATE | FORMAT_ABBREV_MONTH);
        final boolean english = Locale.getDefault().getLanguage().equals("en");
        return withPreposition && english ? (near ? "at " : "on ") + text : text;
    }

    // --- spans and dates ------------------------------------------------------------------------

    public static String formatElapsedTime(long elapsedSeconds) {
        return formatElapsedTime(null, elapsedSeconds);
    }

    /** "05:09" and "1:05:09". */
    public static String formatElapsedTime(StringBuilder recycle, long elapsedSeconds) {
        final StringBuilder out = recycle != null ? recycle : new StringBuilder(8);
        out.setLength(0);
        final Formatter f = new Formatter(out, Locale.getDefault());
        final long hours = elapsedSeconds >= 3600 ? elapsedSeconds / 3600 : 0;
        elapsedSeconds -= hours * 3600;
        final long minutes = elapsedSeconds >= 60 ? elapsedSeconds / 60 : 0;
        elapsedSeconds -= minutes * 60;
        if (hours > 0) f.format("%d:%02d:%02d", hours, minutes, elapsedSeconds);
        else f.format("%02d:%02d", minutes, elapsedSeconds);
        return out.toString();
    }

    /** Styles are those of java.text.DateFormat. */
    public static final CharSequence formatSameDayTime(long then, long now, int dateStyle, int timeStyle) {
        final boolean same = at(then, null).toLocalDate().equals(at(now, null).toLocalDate());
        return (same ? java.text.DateFormat.getTimeInstance(timeStyle) : java.text.DateFormat.getDateInstance(dateStyle)).format(then);
    }

    public static boolean isToday(long when) {
        return at(when, null).toLocalDate().equals(at(System.currentTimeMillis(), null).toLocalDate());
    }

    public static String formatDateTime(Context context, long millis, int flags) {
        return formatDateRange(context, millis, millis, flags);
    }

    public static String formatDateRange(Context context, long startMillis, long endMillis, int flags) {
        return formatDateRange(context, new Formatter(new StringBuilder(50), Locale.getDefault()), startMillis, endMillis, flags).toString();
    }

    public static Formatter formatDateRange(Context context, Formatter formatter, long startMillis, long endMillis, int flags) {
        return formatDateRange(context, formatter, startMillis, endMillis, flags, null);
    }

    public static Formatter formatDateRange(Context context, Formatter formatter, long startMillis, long endMillis, int flags, String timeZone) {
        if ((flags & (FORMAT_SHOW_TIME | FORMAT_12HOUR | FORMAT_24HOUR)) == FORMAT_SHOW_TIME) {
            flags |= DateFormat.is24HourFormat(context) ? FORMAT_24HOUR : FORMAT_12HOUR;
        }
        if ((flags & FORMAT_UTC) != 0) timeZone = "UTC";
        try {
            formatter.out().append(range(at(startMillis, timeZone), at(endMillis, timeZone), flags));
        } catch (java.io.IOException e) {
            throw new AssertionError(e);
        }
        return formatter;
    }

    private static String single(long time, int flags) {
        final ZonedDateTime at = at(time, null);
        return range(at, at, flags);
    }

    private static ZonedDateTime at(long millis, String zone) {
        final ZoneId id = zone != null ? TimeZone.getTimeZone(zone).toZoneId() : ZoneId.systemDefault();
        return Instant.ofEpochMilli(millis).atZone(id);
    }

    private static String range(ZonedDateTime start, ZonedDateTime end, int flags) {
        final boolean single = start.isEqual(end);
        // A day ends at midnight, and that is no part of the next day.
        if (end.toLocalTime().toNanoOfDay() == 0) {
            final boolean nextDay = ChronoUnit.DAYS.between(start.toLocalDate(), end.toLocalDate()) == 1;
            if ((flags & FORMAT_SHOW_TIME) == 0 && !single || nextDay && (start.getHour() != 0 || start.getMinute() != 0)) end = end.minusDays(1);
        }
        final Locale locale = Locale.getDefault();
        String pattern = DatePatterns.best(locale, skeleton(start, end, flags));
        // Only the part from the first to the last field that is another one at the end is there twice: "Jan 3 \u2013 5, 2024".
        int level = start.getYear() != end.getYear() ? 0 : start.getMonth() != end.getMonth() ? 1 : start.getDayOfMonth() != end.getDayOfMonth() ? 2
                : start.get(ChronoField.AMPM_OF_DAY) != end.get(ChronoField.AMPM_OF_DAY) ? 3
                : start.getHour() != end.getHour() || start.getMinute() != end.getMinute() ? 4 : 6;
        // "January 3, 3:00 \u2013 4:00 PM", but "January 3 at 3:00 PM"; the same for "Friday, 3:00".
        if (level == 3 || level == 4) pattern = pattern.replaceFirst(" '[^']+' (?=[ahHkK])|(?<=[Ec]) (?=[ahHkK])", ", ");
        // A date in numbers, or one with a time, is there twice as a whole. Nothing is when the pattern does not show the difference.
        boolean shown = false, whole = false;
        for (String field : pattern.replaceAll("'[^']*'", " ").split("(?<=(.))(?!\\1)")) {
            final int of = level(field.charAt(0));
            shown |= of >= level;
            whole |= level < 3 && (of > 2 || of == 1 && field.length() < 3);
        }
        if (whole && shown) level = 0;
        int from = -1, to = -1, fields = 0;
        boolean quoted = false;
        for (int i = 0; i < pattern.length(); i++) {
            final char c = pattern.charAt(i);
            if (c == '\'') quoted = !quoted;
            if (quoted || level(c) < level) continue;
            if (from < 0) from = i;
            if (to != i) fields++;
            to = i + 1;
        }
        final DateTimeFormatter all = DateTimeFormatter.ofPattern(pattern, locale).withDecimalStyle(java.time.format.DecimalStyle.of(locale));
        if (from < 0) return start.format(all);
        // What belongs to the last number stays with it: the point in "3.", the sign for "day" in Japanese.
        while (to < pattern.length() && pattern.charAt(to) != ',' && pattern.charAt(to) != '\'' && !Character.isLetter(pattern.charAt(to))
                && !Character.isWhitespace(pattern.charAt(to)) && !Character.isSpaceChar(pattern.charAt(to))) to++;
        final String dash = (fields == 1 || level > 2) && locale.getLanguage().equals("de") ? "'\u2013'" : "' \u2013 '";
        final DateTimeFormatter first = part(pattern.substring(0, to) + dash, all), second = part(pattern.substring(from), all);
        return start.format(first) + end.format(second);
    }

    private static DateTimeFormatter part(String pattern, DateTimeFormatter all) {
        return DateTimeFormatter.ofPattern(pattern, all.getLocale()).withDecimalStyle(all.getDecimalStyle());
    }

    /** From the year (0) to the minute (5); below 0 for what is no field. */
    private static int level(char letter) {
        switch (letter) {
            case 'y': case 'G':
                return 0;
            case 'M': case 'L':
                return 1;
            case 'd': case 'E': case 'c':
                return 2;
            case 'a': case 'B':
                return 3;
            case 'h': case 'H': case 'k': case 'K':
                return 4;
            case 'm':
                return 5;
            default:
                return -1;
        }
    }

    /** The fields that the flags ask for, some of them only when they say something. */
    private static String skeleton(ZonedDateTime start, ZonedDateTime end, int flags) {
        if ((flags & FORMAT_ABBREV_ALL) != 0) flags |= FORMAT_ABBREV_MONTH | FORMAT_ABBREV_TIME | FORMAT_ABBREV_WEEKDAY;
        if (!start.toLocalDate().equals(end.toLocalDate())) flags |= FORMAT_SHOW_DATE;
        final boolean noDay = (flags & FORMAT_NO_MONTH_DAY) != 0;
        if (noDay && start.getMonth() == end.getMonth()) flags &= ~(FORMAT_SHOW_WEEKDAY | FORMAT_SHOW_TIME);
        if ((flags & (FORMAT_SHOW_DATE | FORMAT_SHOW_TIME | FORMAT_SHOW_WEEKDAY)) == 0) flags |= FORMAT_SHOW_DATE;
        if (start.getYear() != end.getYear() || (flags & (FORMAT_SHOW_DATE | FORMAT_NO_YEAR)) == FORMAT_SHOW_DATE
                && start.getYear() != ZonedDateTime.now(start.getZone()).getYear()) {
            flags |= FORMAT_SHOW_YEAR;
        }
        final StringBuilder s = new StringBuilder();
        if ((flags & (FORMAT_SHOW_DATE | FORMAT_NO_MONTH_DAY)) != 0) {
            if ((flags & FORMAT_SHOW_YEAR) != 0) s.append('y');
            s.append((flags & FORMAT_NUMERIC_DATE) != 0 ? "M" : (flags & FORMAT_ABBREV_MONTH) != 0 ? "MMM" : "MMMM");
            if (!noDay) s.append('d');
        }
        if ((flags & FORMAT_SHOW_WEEKDAY) != 0) s.append((flags & FORMAT_ABBREV_WEEKDAY) != 0 ? "EEE" : "EEEE");
        if ((flags & FORMAT_SHOW_TIME) != 0) {
            s.append((flags & FORMAT_24HOUR) != 0 ? 'H' : (flags & FORMAT_12HOUR) != 0 ? 'h' : 'j');
            final boolean onTheHour = start.getMinute() == 0 && start.getSecond() == 0 && end.getMinute() == 0 && end.getSecond() == 0;
            if ((flags & FORMAT_ABBREV_TIME) == 0 || (flags & FORMAT_24HOUR) != 0 || !onTheHour) s.append('m');
        }
        return s.toString();
    }
}
