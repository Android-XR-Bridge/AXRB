package android.text.format;

import android.content.Context;
import android.provider.Settings;
import android.text.SpannableString;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import com.axrb.runtime.DatePatterns;
import java.text.DateFormatSymbols;
import java.text.SimpleDateFormat;
import java.time.DayOfWeek;
import java.time.Month;
import java.time.format.TextStyle;
import java.util.Calendar;
import java.util.Date;
import java.util.GregorianCalendar;
import java.util.Locale;
import java.util.TimeZone;

/** Dates and times as the user's language and clock (12 or 24 hours) have them. */
public class DateFormat {
    public static final char QUOTE = '\'';
    public static final char AM_PM = 'a';
    public static final char CAPITAL_AM_PM = 'A';
    public static final char DATE = 'd';
    public static final char DAY = 'E';
    public static final char HOUR = 'h';
    public static final char HOUR_OF_DAY = 'k';
    public static final char MINUTE = 'm';
    public static final char MONTH = 'M';
    public static final char STANDALONE_MONTH = 'L';
    public static final char SECONDS = 's';
    public static final char TIME_ZONE = 'z';
    public static final char YEAR = 'y';

    /** What the user chose in the settings, else what is usual in the language. */
    public static boolean is24HourFormat(Context context) {
        final String chosen = Settings.System.getString(context.getContentResolver(), Settings.System.TIME_12_24);
        if (chosen != null) return chosen.equals("24");
        return hasLetter(DatePatterns.best(locale(context), "jm"), 'H');
    }

    /**
     * The pattern for the fields in skeleton in the order and with the punctuation of the locale. Its letter for a weekday that
     * stands alone is E and not c as on Android: the JDK's SimpleDateFormat has no c.
     */
    public static String getBestDateTimePattern(Locale locale, String skeleton) {
        final String pattern = DatePatterns.letters(DatePatterns.best(locale, skeleton), 'c', DAY);
        // As on Android: many apps look for the plain space that was there until 2023.
        final boolean plain = locale.getLanguage().equals("en") && (locale.getCountry().isEmpty() || locale.getCountry().equals("US"));
        return plain ? pattern.replace('\u202f', ' ') : pattern;
    }

    public static java.text.DateFormat getTimeFormat(Context context) {
        final Locale locale = locale(context);
        return new SimpleDateFormat(getBestDateTimePattern(locale, is24HourFormat(context) ? "Hm" : "hm"), locale);
    }

    public static java.text.DateFormat getDateFormat(Context context) {
        return java.text.DateFormat.getDateInstance(java.text.DateFormat.SHORT, locale(context));
    }

    public static java.text.DateFormat getLongDateFormat(Context context) {
        return java.text.DateFormat.getDateInstance(java.text.DateFormat.LONG, locale(context));
    }

    public static java.text.DateFormat getMediumDateFormat(Context context) {
        return java.text.DateFormat.getDateInstance(java.text.DateFormat.MEDIUM, locale(context));
    }

    /** 'd', 'M' and 'y' in the order of the short date. */
    public static char[] getDateFormatOrder(Context context) {
        final String pattern = ((SimpleDateFormat) getDateFormat(context)).toPattern().replace('L', MONTH);
        final char[] order = new char[3];
        int n = 0;
        boolean quoted = false;
        for (char c : pattern.toCharArray()) {
            if (c == QUOTE) quoted = !quoted;
            if (quoted || c != DATE && c != MONTH && c != YEAR || n == 3) continue;
            if (n == 0 || order[n - 1] != c) order[n++] = c;
        }
        return order;
    }

    public static CharSequence format(CharSequence inFormat, long inTimeInMillis) {
        return format(inFormat, new Date(inTimeInMillis));
    }

    public static CharSequence format(CharSequence inFormat, Date inDate) {
        final Calendar calendar = new GregorianCalendar();
        calendar.setTime(inDate);
        return format(inFormat, calendar);
    }

    /** Not SimpleDateFormat: A is the same as a, k is the hour from 0 to 23, and other letters stay as they are. Spans stay too. */
    public static CharSequence format(CharSequence inFormat, Calendar inDate) {
        final SpannableStringBuilder out = new SpannableStringBuilder(inFormat);
        for (int i = 0; i < out.length(); ) {
            final char c = out.charAt(i);
            if (c == QUOTE) {
                i = unquote(out, i);
                continue;
            }
            int count = 1;
            while (i + count < out.length() && out.charAt(i + count) == c) count++;
            final String text = field(c, count, inDate);
            if (text != null) out.replace(i, i + count, text);
            i += text != null ? text.length() : count;
        }
        return inFormat instanceof Spanned ? new SpannableString(out) : out.toString();
    }

    /** Takes the quotes away; two in a row are one that stays. Returns where the quoted text ends. */
    private static int unquote(SpannableStringBuilder out, int i) {
        out.delete(i, i + 1);
        if (i < out.length() && out.charAt(i) == QUOTE) return i + 1;
        for (; i < out.length(); i++) {
            if (out.charAt(i) != QUOTE) continue;
            out.delete(i, i + 1);
            if (i == out.length() || out.charAt(i) != QUOTE) break;
        }
        return i;
    }

    private static String field(char c, int count, Calendar date) {
        final Locale locale = Locale.getDefault();
        switch (c) {
            case 'A':
            case 'a':
                return DateFormatSymbols.getInstance(locale).getAmPmStrings()[date.get(Calendar.AM_PM)];
            case 'd':
                return number(date.get(Calendar.DATE), count);
            case 'c':
            case 'E':
                return DayOfWeek.of((date.get(Calendar.DAY_OF_WEEK) + 5) % 7 + 1).getDisplayName(style(count, c == 'c'), locale);
            case 'K':
                return number(date.get(Calendar.HOUR), count);
            case 'h':
                return number((date.get(Calendar.HOUR) + 11) % 12 + 1, count);
            case 'H':
            case 'k':
                return number(date.get(Calendar.HOUR_OF_DAY), count);
            case 'L':
            case 'M':
                final int month = date.get(Calendar.MONTH) + 1;
                return count < 3 || count > 5 ? number(month, count) : Month.of(month).getDisplayName(style(count, c == 'L'), locale);
            case 'm':
                return number(date.get(Calendar.MINUTE), count);
            case 's':
                return number(date.get(Calendar.SECOND), count);
            case 'y':
                final int year = date.get(Calendar.YEAR);
                return count <= 2 ? number(year % 100, 2) : number(year, 1);
            case 'z':
                final int summer = date.get(Calendar.DST_OFFSET);
                if (count > 1) return date.getTimeZone().getDisplayName(summer != 0, TimeZone.SHORT);
                final int minutes = (summer + date.get(Calendar.ZONE_OFFSET)) / 60000;
                return (minutes < 0 ? "-" : "+") + number(Math.abs(minutes) / 60, 2) + number(Math.abs(minutes) % 60, 2);
            default:
                return null;
        }
    }

    private static TextStyle style(int count, boolean alone) {
        final TextStyle style = count == 5 ? TextStyle.NARROW : count == 4 ? TextStyle.FULL : TextStyle.SHORT;
        return alone ? style.asStandalone() : style;
    }

    private static String number(int value, int digits) {
        return String.format(Locale.getDefault(), "%0" + digits + "d", value);
    }

    private static boolean hasLetter(String pattern, char letter) {
        boolean quoted = false;
        for (char c : pattern.toCharArray()) {
            if (c == QUOTE) quoted = !quoted;
            else if (!quoted && c == letter) return true;
        }
        return false;
    }

    private static Locale locale(Context context) {
        return context.getResources().getConfiguration().locale;
    }
}
