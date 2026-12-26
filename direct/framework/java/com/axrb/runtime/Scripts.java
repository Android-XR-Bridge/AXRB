package com.axrb.runtime;

import java.util.HashMap;
import java.util.Locale;

/** Which script a language is written in where its locale does not name one: Unicode's likely subtags, as far as scripts go. */
public final class Scripts {
    private Scripts() {}

    /** A script, the languages that use it, and those that only do in one country. All others use Latin letters. */
    private static final String[] USED = {
        "Arab ar ckb fa ks lrc mzn ps sd ug ur az-IQ az-IR ha-CM ha-SD kk-AF kk-CN kk-IR kk-MN ku-LB ky-CN ms-CC pa-PK tg-PK uz-AF",
        "Armn hy", "Avst ae", "Beng as bn mni", "Cakm ccp", "Cans cr iu oj", "Cher chr",
        "Cyrl ab av ba be bg ce cu cv kk kv ky mdf mk mn os ru sah sr tg tt uk az-RU ug-KZ ug-MN uz-CN",
        "Deva bgc bho brx doi hi kok mai mr ne raj sa sd-IN", "Ethi am ti", "Geor ka", "Grek el", "Gujr gu", "Guru pa", "Hans zh yue-CN",
        "Hant yue zh-AU zh-BN zh-GB zh-GF zh-HK zh-ID zh-MO zh-PA zh-PF zh-PH zh-SR zh-TH zh-TW zh-US zh-VN",
        "Hebr he iw ji yi", "Jpan ja", "Khmr km", "Knda kn", "Kore ko", "Laoo lo", "Latn ky-TR sr-ME sr-RO sr-RU sr-TR", "Mlym ml",
        "Mong mn-CN", "Mymr my", "Olck sat", "Orya or", "Sinh si", "Taml ta", "Telu te", "Tfng shi zgh", "Thaa dv", "Thai th",
        "Tibt bo dz", "Vaii vai", "Yiii ii",
    };
    private static final String RIGHT_TO_LEFT = "Arab Hebr Syrc Thaa Nkoo Adlm Rohg Mand Samr Mend Yezi Armi Phnx Avst";

    private static final HashMap<String, String> BY_LANGUAGE = new HashMap<String, String>();

    static {
        for (String line : USED) {
            final String[] words = line.split(" ");
            for (int i = 1; i < words.length; i++) BY_LANGUAGE.put(words[i], words[0]);
        }
    }

    public static String of(Locale locale) {
        final String own = locale.getScript();
        if (!own.isEmpty()) return own;
        final String language = locale.getLanguage();
        final String there = BY_LANGUAGE.get(language + "-" + locale.getCountry());
        return there != null ? there : BY_LANGUAGE.getOrDefault(language, "Latn");
    }

    public static boolean same(Locale a, Locale b) {
        return of(a).equals(of(b));
    }

    public static boolean isRightToLeft(Locale locale) {
        return RIGHT_TO_LEFT.contains(of(locale));
    }
}
