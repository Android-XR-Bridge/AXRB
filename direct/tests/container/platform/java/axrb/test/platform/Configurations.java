package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.content.res.TypedArray;
import android.graphics.Color;
import android.os.LocaleList;
import android.os.SystemClock;
import android.text.TextUtils;
import android.util.DisplayMetrics;
import android.view.ContextThemeWrapper;
import android.view.LayoutInflater;
import android.widget.TextView;
import java.util.Arrays;
import java.util.Locale;
import java.util.Set;
import java.util.TreeSet;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;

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

    static void locales() throws Exception {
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
        final Locale chosen = Locale.getDefault();
        same(LocaleList.getAdjustedDefault().get(0), chosen);
        try {
            LocaleList.setDefault(list);
            same(Locale.getDefault(), Locale.FRANCE);
            same(LocaleList.getDefault(), list);
            Locale.setDefault(Locale.GERMAN);
            same(LocaleList.getDefault().toLanguageTags(), "de,fr-FR,zh-Hant-HK");
            same(LocaleList.getAdjustedDefault(), LocaleList.getDefault());
        } finally {
            LocaleList.class.getMethod("setDefault", LocaleList.class, int.class).invoke(null, before, before.indexOf(chosen));  // hidden
        }
        MainActivity.fails(IllegalArgumentException.class, () -> LocaleList.setDefault(LocaleList.getEmptyLocaleList()));
    }

    /** Which texts someone gets who wants the languages before the "=": the answers are those of Android 16. */
    private static final String[] TEXTS = {
        "de-DE=de", "de-AT=de", "fr-FR=none", "en-US=none", "en-CA=none", "en-GB=en-GB", "en-IN=en-GB",
        "es-MX=es-MX", "es-AR=es-419", "es-ES=es-419", "es=es-419", "pt-BR=pt", "pt=pt", "pt-AO=pt-PT",
        "sr-RS=sr", "sr-Latn-RS=sr-Latn", "sr-ME=sr-Latn", "zh-CN=zh-CN", "zh-SG=zh-CN", "zh-Hans-HK=zh-CN", "zh-HK=zh-TW", "zh-Hant=zh-TW",
        // The first that the app has texts for. Those without a language are English ones.
        "ca-ES,es-ES,en-US=es-419", "ca-ES,en-US,es-ES=none", "zh-Hant-MO,de-DE=zh-TW", "fr-FR,sr-Latn-RS,de-DE=sr-Latn", "fr-FR,ko-KR=none",
    };

    static void texts(Context context) {
        for (String line : TEXTS) {
            final int end = line.indexOf('=');
            final Configuration change = new Configuration();
            change.setLocales(LocaleList.forLanguageTags(line.substring(0, end)));
            final Resources res = context.createConfigurationContext(change).getResources();
            same(line.substring(0, end + 1) + res.getString(R.string.language), line);
            same(line.substring(0, end + 1) + res.getStringArray(R.array.languages)[0], line);
        }
        final Configuration change = new Configuration();
        change.setLocales(LocaleList.forLanguageTags("ca-ES,es-ES,en-US"));
        same(context.createConfigurationContext(change).getResources().getConfiguration().getLocales().toLanguageTags(), "es-ES,ca-ES,en-US");
    }

    /** The user's languages, which test_container.py chooses; the app has nothing in the first. */
    static void user(Context context) {
        same(LocaleList.getDefault().toLanguageTags(), "ca-ES,de-DE,en-US");
        same(Locale.getDefault(), Locale.GERMANY);
        same(LocaleList.getAdjustedDefault().toLanguageTags(), "de-DE,ca-ES,en-US");
        same(context.getString(R.string.greeting) + " " + context.getApplicationContext().getString(R.string.language), "Guten Tag de");
        same(context.getResources().getConfiguration().getLocales().toLanguageTags(), "de-DE,ca-ES,en-US");
        same(Resources.getSystem().getConfiguration().getLocales().toLanguageTags(), "ca-ES,de-DE,en-US");
        final Set<String> all = new TreeSet<>(Arrays.asList(context.getAssets().getLocales()));
        same(all.containsAll(Arrays.asList("de", "en-GB", "es-419", "es-MX", "sr-Latn", "zh-TW")) + " " + all.contains(""), "true false");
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
                    | (before.getLocales().equals(new LocaleList(Locale.GERMANY)) ? 0 : ActivityInfo.CONFIG_LOCALE | ActivityInfo.CONFIG_LAYOUT_DIRECTION));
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

    /** Contexts with another language, night mode or shape than the display's, side by side. */
    static void contexts(Context context) throws Exception {
        final Configuration display = new Configuration(context.getResources().getConfiguration());
        final String greeting = context.getString(R.string.greeting);
        final Configuration change = new Configuration();
        change.setLocale(Locale.GERMANY);
        final Context german = context.createConfigurationContext(change);
        change.setLocale(HEBREW);
        final Context hebrew = context.createConfigurationContext(change);
        change.setLocale(Locale.US);
        change.uiMode = Configuration.UI_MODE_NIGHT_YES;
        change.orientation = Configuration.ORIENTATION_LANDSCAPE;
        change.fontScale = 2;
        final Context night = context.createConfigurationContext(change);
        for (int i = 0; i < 2; i++) {
            same(german.getString(R.string.greeting) + hebrew.getString(R.string.greeting) + night.getString(R.string.greeting),
                    "Guten Tag\u05e9\u05dc\u05d5\u05ddGood day");
            same(context.getString(R.string.greeting), greeting);
        }
        same(german.getColor(R.color.ground) + " " + night.getColor(R.color.ground), Color.WHITE + " " + 0xFF102030);
        same(night.getString(R.string.shape), "wide");
        same(night.getResources().getDisplayMetrics().scaledDensity, night.getResources().getDisplayMetrics().density * 2);
        same(german.getResources().getConfiguration().getLocales(), new LocaleList(Locale.GERMANY));
        same(german.getResources().getConfiguration().uiMode, display.uiMode);
        same(night.getResources().getConfiguration().uiMode, Configuration.UI_MODE_TYPE_NORMAL | Configuration.UI_MODE_NIGHT_YES);
        same(context.getResources().getConfiguration(), display);
        same(german.getPackageName(), context.getPackageName());
        // Over the display's configuration, not over that of the context.
        same(night.createConfigurationContext(new Configuration()).getString(R.string.greeting), greeting);
        MainActivity.fails(IllegalArgumentException.class, () -> context.createConfigurationContext(null));

        // A theme with a colour of its own, and views made with it.
        final ContextThemeWrapper dark = new ContextThemeWrapper(context, R.style.Configured);
        final Configuration only = new Configuration();
        only.uiMode = Configuration.UI_MODE_NIGHT_YES;
        only.setLocale(Locale.GERMANY);
        dark.applyOverrideConfiguration(only);
        MainActivity.fails(IllegalStateException.class, () -> dark.applyOverrideConfiguration(only));
        final ContextThemeWrapper light = new ContextThemeWrapper(german, R.style.Configured);
        for (int i = 0; i < 2; i++) {
            same(ground(dark), 0xFF102030);
            same(ground(light), Color.WHITE);
        }
        same(dark.getAssets(), dark.getResources().getAssets());
        MainActivity.fails(IllegalStateException.class, () -> light.applyOverrideConfiguration(only));
        final TextView view = (TextView) LayoutInflater.from(context).cloneInContext(dark).inflate(R.layout.configured, null);
        same(view.getText() + " " + view.getCurrentTextColor(), "Guten Tag " + 0xFF102030);
    }

    private static int ground(Context context) {
        final TypedArray a = context.obtainStyledAttributes(new int[] {R.attr.ground});
        final int color = a.getColor(0, 0);
        a.recycle();
        return color;
    }

    /** Two configurations at the same time on several threads: texts, and arrays, plurals and styles, whose sizes differ. */
    static void contextThreads(Context context) throws Exception {
        final Configuration change = new Configuration();
        change.setLocale(HEBREW);
        final Context hebrew = new ContextThemeWrapper(context.createConfigurationContext(change), R.style.Configured);
        change.setLocale(Locale.GERMANY);
        change.uiMode = Configuration.UI_MODE_NIGHT_YES;
        final Context german = new ContextThemeWrapper(context.createConfigurationContext(change), R.style.Configured);
        final String[] want = {"\u05e9\u05dc\u05d5\u05dd [\u05d0] \u05e9\u05e2\u05ea\u05d9\u05d9\u05dd " + Color.WHITE,
                "Guten Tag [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24] 2 Stunden " + 0xFF102030};
        ground(hebrew);  // makes its theme: as on Android, not for two threads at once
        ground(german);
        final long end = System.nanoTime() + 700_000_000L;
        final AtomicInteger right = new AtomicInteger();
        final AtomicReference<Object> wrong = new AtomicReference<>();
        final Thread[] threads = new Thread[4];
        for (int i = 0; i < threads.length; i++) {
            final int which = i % 2;
            final Context own = which == 1 ? german : hebrew;
            threads[i] = new Thread(() -> {
                try {
                    while (System.nanoTime() < end && wrong.get() == null) {
                        for (int k = 0; k < 50; k++) {
                            final String got = own.getString(R.string.greeting) + " " + Arrays.toString(own.getResources().getStringArray(R.array.things)) + " "
                                    + own.getResources().getQuantityString(R.plurals.hours, 2, 2) + " " + ground(own);
                            if (got.equals(want[which])) right.incrementAndGet();
                            else wrong.set(got);
                        }
                        if (own == german) SystemClock.sleep(1); // so that the other one also reads without a lock
                    }
                } catch (Throwable e) {
                    wrong.set(e);
                }
            });
            threads[i].start();
        }
        for (Thread t : threads) t.join();
        same(wrong.get(), null);
        same(right.get() > 1000, true);
    }

    /** Lists alone, as often as possible: the native code throws them away when the other configuration comes. */
    static void contextLists(Context context) throws Exception {
        final Configuration change = new Configuration();
        change.setLocale(Locale.GERMANY);
        final Resources german = context.createConfigurationContext(change).getResources();
        change.setLocale(HEBREW);
        final Resources hebrew = context.createConfigurationContext(change).getResources();
        final long end = System.nanoTime() + 1_500_000_000L;
        final AtomicReference<Object> wrong = new AtomicReference<>();
        final Thread[] threads = new Thread[4];
        for (int i = 0; i < threads.length; i++) {
            final Resources own = i % 2 == 0 ? german : hebrew;
            final int length = i % 2 == 0 ? 24 : 1;
            threads[i] = new Thread(() -> {
                try {
                    while (System.nanoTime() < end && wrong.get() == null) {
                        for (int k = 0; k < 100; k++) {
                            final int got = own.getIntArray(R.array.things).length;
                            if (got != length) wrong.set(got);
                            own.getQuantityText(R.plurals.hours, 2);
                        }
                    }
                } catch (Throwable e) {
                    wrong.set(e);
                }
            });
            threads[i].start();
        }
        for (Thread t : threads) t.join();
        same(wrong.get(), null);
    }

    /** The language that the activity set before it was made anew is still there, as on Android. The application has its own. */
    static void recreated(Context activity) {
        same(activity.getString(R.string.greeting), "\u05e9\u05dc\u05d5\u05dd");
        same(activity.getApplicationContext().getResources().getConfiguration().locale, Locale.getDefault());
    }

    @SuppressWarnings("deprecation")
    static void setHebrew(Context activity) {
        final Configuration change = new Configuration();
        change.setLocale(HEBREW);
        activity.getResources().updateConfiguration(change, null);
    }
}
