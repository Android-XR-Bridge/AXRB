package com.axrb.runtime;

import android.os.LocaleList;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Locale;

/**
 * Which languages of a resource table suit someone who wants a given one, and how well: Android's rules since version 7. Texts
 * for Mexico suit someone in Spain when there are none for Spain, and someone in Chile is better off with those for Latin America.
 */
public final class ResourceLocales {
    private ResourceLocales() {}

    /** A language and its script, a region, and the regions that are closer to it than to the language alone: CLDR's parent locales. */
    private static final String[] PARENTS = {
        "ar-Arab 015 AE DZ EH LY MA TN",
        "en-Latn 001 150 AG AI AU BB BM BS BW BZ CC CK CM CX CY DG DM ER FJ FK FM GB GD GG GH GI GM GY HK ID IE IL IM IN IO JE JM KE"
                + " KI KN KY LC LR LS MG MO MS MT MU MV MW MY NA NF NG NR NU NZ PG PK PN PW RW SB SC SD SG SH SL SS SX SZ TC TK TO"
                + " TT TV TZ UG VC VG VU WS ZA ZM ZW",
        "en-Latn 150 AT BE CH CZ DE DK ES FI FR HU IT NL NO PL PT RO SE SI SK",
        "es-Latn 419 AR BO BR BZ CL CO CR CU DO EC GT HN MX NI PA PE PR PY SV US UY VE",
        "pt-Latn PT AO CH CV GQ GW LU MO MZ ST TL",
        "zh-Hant HK MO",
    };

    /** The region that a language is at home in, where that is not the first one by its letters. */
    private static final String HOME = " af-Latn-ZA ar-Arab-EG ca-Latn-ES de-Latn-DE el-Grek-GR en-Latn-GB en-Latn-US es-Latn-ES"
            + " fa-Arab-IR ff-Adlm-GN ff-Latn-SN fo-Latn-FO fr-Latn-FR ga-Latn-IE ha-Latn-NG hr-Latn-HR it-Latn-IT ko-Kore-KR"
            + " ln-Latn-CD lrc-Arab-IR ms-Latn-MY ne-Deva-NP nl-Latn-NL oc-Latn-FR pt-Latn-BR qu-Latn-PE ro-Latn-RO ru-Cyrl-RU"
            + " se-Latn-NO so-Latn-SO sr-Cyrl-RS st-Latn-ZA sv-Latn-SE sw-Latn-TZ teo-Latn-UG ti-Ethi-ET tn-Latn-ZA tr-Latn-TR"
            + " ur-Arab-PK yo-Latn-NG yue-Hant-HK zh-Hant-TW ";

    /** The languages of the PC's user, the one wanted most first: that one is Java's default. */
    public static LocaleList ofUser() {
        return LocaleList.forLanguageTags(nativeUserLanguages(Locale.getDefault().toLanguageTag()));
    }

    private static native String nativeUserLanguages(String first);

    /** The first of the wanted languages that an app has texts for (AssetManager.getNonSystemLocales); those without one are English. */
    public static Locale choose(LocaleList wanted, String[] available) {
        for (String name : available) {
            if (!LocaleList.isPseudoLocale(Locale.forLanguageTag(name))) {
                return wanted.get(wanted.getFirstMatchIndexWithEnglishSupported(Arrays.asList(available)));
            }
        }
        return wanted.get(0);
    }

    /** For each of names ("es-MX", "sr-Latn"; "" are the values without a language): 0 if it does not suit, else more is better. */
    public static int[] rank(Locale wanted, String[] names) {
        final Locale[] locales = new Locale[names.length];
        final int[] ranks = new int[names.length];
        for (int i = 0; i < names.length; i++) {
            final int end = names[i].indexOf('-');
            if (names[i].isEmpty() || language(end < 0 ? names[i] : names[i].substring(0, end)).equals(language(wanted.getLanguage()))) {
                locales[i] = Locale.forLanguageTag(names[i]);
                if (names[i].isEmpty() || suits(locales[i], wanted)) ranks[i] = 1;
            }
        }
        for (int i = 0; i < names.length; i++) {
            for (int j = 0; ranks[i] != 0 && j < names.length; j++) {
                if (ranks[j] != 0 && compare(locales[i], locales[j], wanted) > 0) ranks[i]++;
            }
        }
        return ranks;
    }

    /** Of two locales with the same language. */
    private static boolean suits(Locale locale, Locale wanted) {
        if (LocaleList.isPseudoLocale(locale) || LocaleList.isPseudoLocale(wanted)) {
            return locale.getCountry().equals(wanted.getCountry());
        }
        return Scripts.same(locale, wanted);
    }

    /** Three languages have an old code too, and Tagalog and Filipino count as one. */
    private static String language(String code) {
        switch (code) {
            case "iw": return "he";
            case "in": return "id";
            case "ji": return "yi";
            case "tl": return "fil";
            default: return code;
        }
    }

    /** Positive if a is better than b, where both suit. */
    private static int compare(Locale a, Locale b, Locale wanted) {
        final boolean none = a.getLanguage().isEmpty();
        if (none || b.getLanguage().isEmpty()) {
            if (none && b.getLanguage().isEmpty()) return 0;
            return isBetterThanNone(none ? b : a, wanted) == none ? -1 : 1;
        }
        final int region = compareRegions(a.getCountry(), b.getCountry(), wanted);
        if (region != 0) return region;
        final boolean variant = a.getVariant().equalsIgnoreCase(wanted.getVariant());
        if (variant != b.getVariant().equalsIgnoreCase(wanted.getVariant())) return variant ? 1 : -1;
        final boolean same = a.getLanguage().equals(wanted.getLanguage());
        return same == b.getLanguage().equals(wanted.getLanguage()) ? 0 : same ? 1 : -1;
    }

    /** Values without a language are American English in most apps: British ones are no better for someone in the US. */
    private static boolean isBetterThanNone(Locale locale, Locale wanted) {
        if (!wanted.getLanguage().equals("en") || !isAmerican(wanted.getCountry())) return true;
        return wanted.getCountry().equals("US") ? locale.getCountry().isEmpty() || locale.getCountry().equals("US")
                : isAmerican(locale.getCountry());
    }

    private static boolean isAmerican(String region) {
        return !line("en-Latn", region).contains("001");
    }

    private static int compareRegions(String a, String b, Locale wanted) {
        if (a.equals(b)) return 0;
        final String language = language(wanted.getLanguage()) + "-" + Scripts.of(wanted);
        if (language.equals("es-Latn")) {
            // Texts for Mexico or the US are often the only ones for Latin America.
            final boolean latin = a.equals("MX") || a.equals("US"), otherLatin = b.equals("MX") || b.equals("US");
            if (latin && !otherLatin && !b.equals("419")) a = "419";
            if (otherLatin && !latin && !a.equals("419")) b = "419";
        }
        final ArrayList<String> line = line(language, wanted.getCountry());
        final int at = line.indexOf(a), otherAt = line.indexOf(b);
        if (at >= 0 || otherAt >= 0) return at >= 0 && (otherAt < 0 || at < otherAt) ? 1 : -1;
        final int distance = distance(line, line(language, a)), otherDistance = distance(line, line(language, b));
        if (distance != otherDistance) return otherDistance - distance;
        final boolean home = HOME.contains(" " + language + "-" + a + " ");
        if (home != HOME.contains(" " + language + "-" + b + " ")) return home ? 1 : -1;
        final boolean digits = Character.isDigit(a.charAt(0));
        if (digits != Character.isDigit(b.charAt(0))) return digits ? -1 : 1;
        return b.compareTo(a);
    }

    /** A region, the one it is close to, and so on up to "", the language alone. */
    private static ArrayList<String> line(String language, String region) {
        final ArrayList<String> line = new ArrayList<String>();
        for (String next = region; next != null; ) {
            line.add(region = next);
            next = region.isEmpty() ? null : "";
            for (String parent : PARENTS) {
                final int start = language.length() + 1, end = parent.indexOf(' ', start);
                if (parent.startsWith(language) && next != null && parent.indexOf(" " + region, end) >= 0) next = parent.substring(start, end);
            }
        }
        return line;
    }

    /** Steps from one region to another by way of the first that both lines have. */
    private static int distance(ArrayList<String> line, ArrayList<String> other) {
        int steps = 0;
        while (!line.contains(other.get(steps))) steps++;
        return steps + line.indexOf(other.get(steps));
    }
}
