package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.res.Configuration;
import android.graphics.Color;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.format.DateFormat;
import android.text.format.DateUtils;
import android.text.format.Formatter;
import android.text.style.ForegroundColorSpan;
import java.text.SimpleDateFormat;
import java.util.Calendar;
import java.util.Date;
import java.util.GregorianCalendar;
import java.util.Locale;
import java.util.TimeZone;

/** Dates, times and sizes of files as texts for people. The wanted texts are those of Android 16. */
final class Dates {
    /** Skeletons with what Android makes of them in the United States and in Germany. */
    private static final String[][] PATTERNS = {
        {"yMMMd", "MMM d, y", "d. MMM y"}, {"yMMMMd", "MMMM d, y", "d. MMMM y"}, {"MMMd", "MMM d", "d. MMM"}, {"MMMM", "LLLL", "LLLL"},
        {"yMMMM", "MMMM y", "MMMM y"}, {"yMMMEd", "EEE, MMM d, y", "EEE, d. MMM y"}, {"EEEEdMMMMyyyy", "EEEE, MMMM d, yyyy", "EEEE, d. MMMM yyyy"},
        {"yyyyMMdd", "MM/dd/yyyy", "dd.MM.yyyy"}, {"ddMM", "MM/dd", "dd.MM."}, {"yMd", "M/d/y", "d.M.y"}, {"d", "d", "d"}, {"y", "y", "y"},
        {"jm", "h:mm a", "HH:mm"}, {"jmm", "h:mm a", "HH:mm"}, {"Hm", "HH:mm", "HH:mm"}, {"hhmma", "h:mm a", "h:mm\u202fa"}, {"jms", "h:mm:ss a", "HH:mm:ss"},
        {"HHmmssSSS", "HH:mm:ss.SSS", "HH:mm:ss,SSS"}, {"mmss", "mm:ss", "mm:ss"}, {"H", "HH", "HH 'Uhr'"},
        {"MMMdjm", "MMM d, h:mm a", "d. MMM, HH:mm"}, {"yMMMMEEEEdjm", "EEEE, MMMM d, y 'at' h:mm a", "EEEE, d. MMMM y 'um' HH:mm"},
        {"yMdHm", "M/d/y, HH:mm", "d.M.y, HH:mm"}, {"EEEjm", "EEE h:mm a", "EEE, HH:mm"}, {"", "", ""},
    };

    static void patterns(Context context) {
        for (String[] p : PATTERNS) {
            same(p[0] + ": " + DateFormat.getBestDateTimePattern(Locale.US, p[0]), p[0] + ": " + p[1]);
            same(p[0] + ": " + DateFormat.getBestDateTimePattern(Locale.GERMANY, p[0]), p[0] + ": " + p[2]);
        }
        // What an app does with them, in every language.
        for (String language : "en-GB fr es it ja zh ko ru pt-BR pl nl tr ar he hi th vi fi cs".split(" ")) {
            final Locale locale = Locale.forLanguageTag(language);
            for (String fields : "yMMMd EEEE EEEEMMMMd yMMMMEEEEdjm jms LLLL yyyyMMddHHmm".split(" ")) {
                final String pattern = DateFormat.getBestDateTimePattern(locale, fields);
                same(new SimpleDateFormat(pattern, locale).format(new Date(0)).isEmpty(), false);
            }
        }
        inLocale(context, Locale.US, () -> {
            same(DateFormat.is24HourFormat(context), false);
            same(DateFormat.getTimeFormat(context).format(new Date(55_440_000)), "3:24 PM");
            same(new String(DateFormat.getDateFormatOrder(context)), "Mdy");
            same(DateFormat.getLongDateFormat(context).format(new Date(0)), "January 1, 1970");
        });
        inLocale(context, Locale.GERMANY, () -> {
            same(DateFormat.is24HourFormat(context), true);
            same(DateFormat.getTimeFormat(context).format(new Date(55_440_000)), "15:24");
            same(new String(DateFormat.getDateFormatOrder(context)), "dMy");
            same(DateFormat.getDateFormat(context).format(new Date(0)) + " " + DateFormat.getMediumDateFormat(context).format(new Date(0)),
                    "01.01.70 01.01.1970");
        });
    }

    static void format(Context context) {
        inLocale(context, Locale.US, () -> {
            final Calendar at = new GregorianCalendar(2024, Calendar.FEBRUARY, 29, 0, 5, 9);
            same(DateFormat.format("yyyy-MM-dd kk:mm:ss", at), "2024-02-29 00:05:09");
            same(DateFormat.format("EEEE, MMM d, yy h:mmaa 'o''clock' ''z", at), "Thursday, Feb 29, 24 12:05AM o'clock '+0000");
            same(DateFormat.format("MMMMM MMMM LLL E x", at.getTime()), "F February Feb Thu x");
            same(DateFormat.format("HH", at.getTimeInMillis()), "00");
            final SpannableString red = new SpannableString("MMMM d");
            red.setSpan(new ForegroundColorSpan(Color.RED), 0, 4, 0);
            final Spanned text = (Spanned) DateFormat.format(red, at);
            same(text + " " + text.getSpanEnd(text.getSpans(0, 1, ForegroundColorSpan.class)[0]), "February 29 8");
        });
    }

    static void spans(Context context) {
        final long now = System.currentTimeMillis(), day = DateUtils.DAY_IN_MILLIS;
        final long start = 1_704_294_240_000L; // Wednesday, January 3, 2024, 15:04
        final int time = DateUtils.FORMAT_SHOW_TIME, date = DateUtils.FORMAT_SHOW_DATE, year = DateUtils.FORMAT_SHOW_YEAR;
        inLocale(context, Locale.US, () -> {
            same(DateUtils.formatElapsedTime(309) + " " + DateUtils.formatElapsedTime(36309) + " " + DateUtils.formatElapsedTime(0), "05:09 10:05:09 00:00");
            same(DateUtils.isToday(now) + " " + DateUtils.isToday(now - day) + " " + DateUtils.isToday(now + day), "true false false");
            same(DateUtils.formatDateTime(context, start, time).replace('\u202f', ' '), "3:04 PM");
            same(DateUtils.formatDateTime(context, start, date), "January 3, 2024");
            same(DateUtils.formatDateTime(context, start, date | DateUtils.FORMAT_NO_YEAR | DateUtils.FORMAT_SHOW_WEEKDAY | DateUtils.FORMAT_ABBREV_ALL), "Wed, Jan 3");
            same(DateUtils.formatDateTime(context, start, date | year | DateUtils.FORMAT_NUMERIC_DATE | time | DateUtils.FORMAT_24HOUR), "1/3/2024, 15:04");
            same(DateUtils.formatDateRange(context, start, start + 2 * day, date), "January 3 \u2013 5, 2024");
            same(DateUtils.formatDateRange(context, start, start + 40 * day, DateUtils.FORMAT_ABBREV_MONTH), "Jan 3 \u2013 Feb 12, 2024");
            same(DateUtils.formatDateRange(context, start, start + 3_600_000, time).replace('\u202f', ' '), "3:04 \u2013 4:04 PM");
            same(relative(now - 1000 * 60 * 5, now) + relative(now + 3_600_000, now), "5 minutes agoIn 1 hour");
            same(relative(now - 3 * day, now) + relative(now - 1000, now), "3 days ago0 minutes ago");
            same(DateUtils.getRelativeTimeSpanString(now - day, now, day).toString(), "Yesterday");
            same(DateUtils.getMonthString(Calendar.MARCH, DateUtils.LENGTH_MEDIUM) + DateUtils.getDayOfWeekString(Calendar.SUNDAY, DateUtils.LENGTH_LONG)
                    + DateUtils.getAMPMString(Calendar.PM), "MarSundayPM");
        });
        inLocale(context, Locale.GERMANY, () -> {
            same(DateUtils.formatDateTime(context, start, time | date), "3. Januar 2024 um 15:04");
            same(DateUtils.formatDateRange(context, start, start + 2 * day, date), "3.\u20135. Januar 2024");
            same(relative(now - 1000 * 60 * 5, now) + DateUtils.getRelativeTimeSpanString(now + 2 * day, now, day), "Vor 5 Minuten\u00dcbermorgen");
        });
        // No words for this language: the time itself, and nothing in English.
        inLocale(context, Locale.FRANCE, () -> same(relative(start, start + 3_600_000), "15:04"));
    }

    private static String relative(long time, long now) {
        return DateUtils.getRelativeTimeSpanString(time, now, DateUtils.MINUTE_IN_MILLIS).toString();
    }

    static void sizes(Context context) {
        inLocale(context, Locale.US, () -> {
            final long[] sizes = {0, 900, 901, 1000, 1_536_000, 15_360_000, 153_600_000, 1_500_000_000, 1L << 40, -2_000_000, Long.MAX_VALUE};
            final StringBuilder all = new StringBuilder(), small = new StringBuilder();
            for (long size : sizes) all.append(Formatter.formatFileSize(context, size)).append('|');
            for (long size : sizes) small.append(Formatter.formatShortFileSize(context, size)).append('|');
            same(all.toString(), "0 B|900 B|0.90 kB|1.00 kB|1.54 MB|15.36 MB|154 MB|1.50 GB|1.10 TB|-2.00 MB|9223 PB|");
            same(small.toString(), "0 B|900 B|0.90 kB|1.0 kB|1.5 MB|15 MB|154 MB|1.5 GB|1.1 TB|-2.0 MB|9223 PB|");
        });
        inLocale(context, Locale.GERMANY, () -> same(Formatter.formatFileSize(context, 1_500_000_000), "1,50\u00a0GB"));
        inLocale(context, Locale.FRANCE, () -> same(Formatter.formatShortFileSize(context, 1_500_000), "1,5\u202fMo"));
        same(Formatter.formatFileSize(null, 5), "");
        same(Formatter.formatIpAddress(0x0100a8c0), "192.168.0.1");
    }

    /** With this language in the app and as the default one, in the time zone UTC. */
    private static void inLocale(Context context, Locale locale, Runnable test) {
        final Configuration before = new Configuration(context.getResources().getConfiguration()), change = new Configuration(before);
        final Locale old = Locale.getDefault();
        final TimeZone zone = TimeZone.getDefault();
        change.setLocale(locale);
        try {
            Locale.setDefault(locale);
            TimeZone.setDefault(TimeZone.getTimeZone("UTC"));
            context.getResources().updateConfiguration(change, context.getResources().getDisplayMetrics());
            test.run();
        } finally {
            context.getResources().updateConfiguration(before, context.getResources().getDisplayMetrics());
            TimeZone.setDefault(zone);
            Locale.setDefault(old);
        }
    }
}
