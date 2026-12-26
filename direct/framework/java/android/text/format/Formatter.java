package android.text.format;

import android.content.Context;
import java.math.RoundingMode;
import java.text.NumberFormat;
import java.util.Locale;

/** Sizes of files for people: "1.5 GB". A kilobyte has 1000 bytes, as on Android since 8. */
public final class Formatter {
    private static final String[] UNITS = {" B", " kB", " MB", " GB", " TB", " PB"};

    /** Languages with other names or another space in front of them. */
    private static final String[] OTHER_UNITS = {
        "de:\u00a0B: kB: MB:\u00a0GB: TB: PB",
        "cs,sk,lt,lv:\u00a0B: kB: MB: GB: TB: PB",
        "fr:\u00a0octet(s):\u202fko:\u202fMo:\u202fGo:\u202fTo:\u202fPo",
        "fr-CA: o: ko: Mo: Go: To:\u202fPo",
        "da: b: kB: MB: GB: TB: PB",
        "fi: t: kt: Mt: Gt: Tt: Pt",
        "ja: B: KB: MB: GB: TB: PB",
        "ko:B:kB:MB:GB:TB:PB",
        "ru:\u00a0\u0411: \u043a\u0411: \u041c\u0411: \u0413\u0411: \u0422\u0411: \u041f\u0411",
        "uk: \u0411: \u043a\u0411: \u041c\u0411: \u0413\u0411: \u0422\u0411: \u041f\u0411",
        "be: \u0411: \u041a\u0411: \u041c\u0411: \u0413\u0411: \u0422\u0411: \u041f\u0411",
        "ar: \u0628\u0627\u064a\u062a: \u0643\u064a\u0644\u0648\u0628\u0627\u064a\u062a: \u0645.\u0628: \u063a.\u0628"
                + ": \u062a\u064a\u0631\u0627\u0628\u0627\u064a\u062a: \u0628\u064a\u062a\u0627\u0628\u0627\u064a\u062a",
    };

    public static String formatFileSize(Context context, long sizeBytes) {
        return context == null ? "" : format(context.getResources().getConfiguration().locale, sizeBytes, false);
    }

    /** With fewer digits. */
    public static String formatShortFileSize(Context context, long sizeBytes) {
        return context == null ? "" : format(context.getResources().getConfiguration().locale, sizeBytes, true);
    }

    private static String format(Locale locale, long sizeBytes, boolean shorter) {
        float size = Math.abs((float) sizeBytes);
        int unit = 0;
        for (; size > 900 && unit < UNITS.length - 1; unit++) size /= 1000;
        final int digits = unit == 0 || size >= 100 ? 0 : size < 1 ? 2 : shorter ? size < 10 ? 1 : 0 : 2;
        final NumberFormat number = NumberFormat.getInstance(locale);
        number.setMinimumFractionDigits(digits);
        number.setMaximumFractionDigits(digits);
        number.setGroupingUsed(false);
        number.setRoundingMode(RoundingMode.HALF_UP);
        return number.format(sizeBytes < 0 ? -size : size) + units(locale)[unit];
    }

    private static String[] units(Locale locale) {
        String[] found = UNITS;
        for (String line : OTHER_UNITS) {
            final String[] parts = line.split(":");
            for (String language : parts[0].split(",")) {
                if (language.equals(locale.toLanguageTag())) return units(parts);
                if (language.equals(Locale.forLanguageTag(locale.getLanguage()).toLanguageTag())) found = units(parts);
            }
        }
        return found;
    }

    private static String[] units(String[] parts) {
        return java.util.Arrays.copyOfRange(parts, 1, parts.length);
    }

    /** ipv4Address: the first number in the lowest byte, as WifiInfo has it. */
    public static String formatIpAddress(int ipv4Address) {
        return (ipv4Address & 0xff) + "." + (ipv4Address >> 8 & 0xff) + "." + (ipv4Address >> 16 & 0xff) + "." + (ipv4Address >>> 24);
    }
}
