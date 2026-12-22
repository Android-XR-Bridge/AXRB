package com.axrb.runtime;

import android.content.res.Resources;
import android.os.LocaleList;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/** The player's Windows display languages as the device's language list, like Android's language settings. */
final class HostLocales {
    private HostLocales() {}

    /** Keeps the host languages Android offers, in their order; English (US) when it offers none of them. */
    static LocaleList apply() throws Exception {
        Class<?> properties = Class.forName("android.os.SystemProperties");
        Set<String> offered = new HashSet<>();
        Resources system = Resources.getSystem();
        int id = system.getIdentifier("supported_locales", "array", "android");
        for (String tag : id != 0 ? system.getStringArray(id) : system.getAssets().getLocales())
            offered.add(Locale.forLanguageTag(tag).getLanguage());
        ArrayList<Locale> chosen = new ArrayList<>();
        for (String tag : ((String) Reflect.call(properties, "get", "ro.axrb.host_locales")).split(",")) {
            Locale locale = Locale.forLanguageTag(tag.trim());
            if (offered.contains(locale.getLanguage()) && !chosen.contains(locale)) chosen.add(locale);
        }
        if (chosen.isEmpty()) chosen.add(Locale.US);
        LocaleList list = new LocaleList(chosen.toArray(new Locale[0]));
        Locale.setDefault(list.get(0));
        LocaleList.setDefault(list);        // Native code reads the language here, as on a device.
        Reflect.call(properties, "set", "persist.sys.locale", list.get(0).toLanguageTag());
        return list;
    }
}
