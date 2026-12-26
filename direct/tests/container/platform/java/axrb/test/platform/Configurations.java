package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.os.LocaleList;
import android.text.TextUtils;
import android.util.DisplayMetrics;
import java.util.Locale;

/** What an app does with configurations and lists of languages, most of all to choose a language of its own. */
final class Configurations {
    private Configurations() {}

    private static final Locale HEBREW = new Locale("iw", "IL");

    static void values() {
        final Configuration empty = new Configuration();
        same(empty.fontScale + " " + empty.locale + " " + empty.orientation + " " + empty.uiMode + " " + empty.screenLayout + " "
                + empty.touchscreen + " " + empty.keyboard + " " + empty.getLocales(), "0.0 null 0 0 0 0 0 []");

        final Configuration c = new Configuration();
        c.setLocales(new LocaleList(Locale.GERMANY, Locale.US));
        c.uiMode = Configuration.UI_MODE_TYPE_NORMAL | Configuration.UI_MODE_NIGHT_NO;
        c.orientation = Configuration.ORIENTATION_LANDSCAPE;
        c.densityDpi = 320;
        c.fontScale = 1;
        same(c.locale + " " + c.getLocales(), "de_DE [de_DE,en_US]");
        same(new Configuration(c), c);
        same(new Configuration(c).getLocales().size(), 2);

        final Configuration night = new Configuration();
        night.uiMode = Configuration.UI_MODE_NIGHT_YES;
        same(c.diff(night), ActivityInfo.CONFIG_UI_MODE);
        same(c.updateFrom(night), ActivityInfo.CONFIG_UI_MODE);
        same(c.uiMode, Configuration.UI_MODE_TYPE_NORMAL | Configuration.UI_MODE_NIGHT_YES);
        same(c.isNightModeActive(), true);
        same(c.locale + " " + c.orientation + " " + c.densityDpi + " " + c.fontScale, "de_DE 2 320 1.0");
        same(c.updateFrom(night) & ~ActivityInfo.CONFIG_UI_MODE, 0);
        same(c.updateFrom(new Configuration()), 0);

        final Configuration hebrew = new Configuration();
        hebrew.setLocale(HEBREW);
        same(hebrew.getLayoutDirection(), 1);
        same(c.getLayoutDirection(), 0);
        same(c.updateFrom(hebrew), ActivityInfo.CONFIG_LOCALE | ActivityInfo.CONFIG_LAYOUT_DIRECTION);
        same(c.getLayoutDirection(), 1);
        same(c.getLocales(), new LocaleList(HEBREW));
        c.locale = Locale.FRANCE;  // the old way
        same(c.getLocales(), new LocaleList(Locale.FRANCE));
        same(c.diff(hebrew), ActivityInfo.CONFIG_LOCALE | ActivityInfo.CONFIG_LAYOUT_DIRECTION);
        same(c.equals(hebrew), false);
        same(Configuration.needNewResources(ActivityInfo.CONFIG_LOCALE, ActivityInfo.CONFIG_LOCALE), true);
        same(Configuration.needNewResources(ActivityInfo.CONFIG_LOCALE, ActivityInfo.CONFIG_DENSITY), false);

        same(TextUtils.getLayoutDirectionFromLocale(new Locale("fa")), 1);
        same(TextUtils.getLayoutDirectionFromLocale(Locale.JAPAN), 0);
        same(TextUtils.getLayoutDirectionFromLocale(null), 0);
    }

    static void locales() {
        final LocaleList list = LocaleList.forLanguageTags("fr-FR,zh-Hant-HK,de");
        same(list.getFirstMatch(new String[] {"de", "en"}), Locale.GERMAN);
        same(list.getFirstMatch(new String[] {"de", "zh-TW"}), Locale.forLanguageTag("zh-Hant-HK"));
        same(list.getFirstMatch(new String[] {"es", "zh-CN"}), Locale.FRANCE);
        same(LocaleList.getEmptyLocaleList().getFirstMatch(new String[] {"de"}), null);
        same(new LocaleList(Locale.US, Locale.GERMANY, Locale.US).size(), 2);
        same(LocaleList.matchesLanguageAndScript(Locale.US, Locale.UK), true);
        same(LocaleList.matchesLanguageAndScript(Locale.CHINA, Locale.TAIWAN), false);
        same(LocaleList.matchesLanguageAndScript(new Locale("sr"), Locale.forLanguageTag("sr-Latn-RS")), false);

        final LocaleList before = LocaleList.getDefault();
        same(before.get(0), Locale.getDefault());
        try {
            LocaleList.setDefault(list);
            same(Locale.getDefault(), Locale.FRANCE);
            same(LocaleList.getDefault(), list);
            Locale.setDefault(Locale.GERMAN);
            same(LocaleList.getDefault().toLanguageTags(), "de,fr-FR,zh-Hant-HK");
            same(LocaleList.getAdjustedDefault(), LocaleList.getDefault());
        } finally {
            LocaleList.setDefault(before);
        }
        MainActivity.fails(IllegalArgumentException.class, () -> LocaleList.setDefault(LocaleList.getEmptyLocaleList()));
    }

    /** The old way to an app's own language: only what the configuration defines may change. */
    static void update(Context context) {
        final Resources res = context.getResources();
        final Configuration before = new Configuration(res.getConfiguration());
        final DisplayMetrics metrics = new DisplayMetrics();
        metrics.setTo(res.getDisplayMetrics());
        same(before.fontScale + " " + (before.uiMode & Configuration.UI_MODE_TYPE_MASK) + " " + before.keyboard, "1.0 1 2");
        try {
            final Configuration change = new Configuration();
            change.setLocale(Locale.GERMANY);
            change.fontScale = 1.5f;
            res.updateConfiguration(change, null);
            same(res.getConfiguration().diff(before), ActivityInfo.CONFIG_FONT_SCALE
                    | (before.locale.equals(Locale.GERMANY) ? 0 : ActivityInfo.CONFIG_LOCALE | ActivityInfo.CONFIG_LAYOUT_DIRECTION));
            same(res.getDisplayMetrics().widthPixels, metrics.widthPixels);
            same(res.getDisplayMetrics().density, metrics.density);
            same(res.getDisplayMetrics().scaledDensity, metrics.density * 1.5f);
            same(res.getString(R.string.greeting), "Guten Tag");
            change.setLocale(HEBREW);
            res.updateConfiguration(change, null);
            same(res.getString(R.string.greeting), "\u05e9\u05dc\u05d5\u05dd");
            change.setLocale(new Locale("in", "ID"));
            res.updateConfiguration(change, null);
            same(res.getString(R.string.greeting), "Selamat siang");
        } finally {
            res.updateConfiguration(before, metrics);
        }
        same(res.getConfiguration(), before);
        same(res.getDisplayMetrics().scaledDensity, metrics.scaledDensity);
    }
}
