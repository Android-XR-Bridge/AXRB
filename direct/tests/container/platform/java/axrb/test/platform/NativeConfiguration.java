package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.os.Build;
import android.os.LocaleList;
import java.util.Arrays;

/** AConfiguration_fromAssetManager says the same as Java's configuration of the app's resources. */
final class NativeConfiguration {
    private NativeConfiguration() {}

    static native int[] read(AssetManager assets);

    static native boolean matches(AssetManager assets, String language, String country);

    static void run(Context context) {
        System.loadLibrary("platformtest");
        final Resources res = context.getResources();
        check(context, "de", "DE");
        same(matches(res.getAssets(), "de", "DE") + " " + matches(res.getAssets(), "en", "US"), "true false");

        final Configuration before = new Configuration(res.getConfiguration());
        try {
            final Configuration change = new Configuration();
            change.setLocales(LocaleList.forLanguageTags("fr-FR,es-MX,en-US"));  // the app has no French texts
            change.uiMode = Configuration.UI_MODE_NIGHT_YES;
            res.updateConfiguration(change, null);
            check(context, "es", "MX");
            // Another context's configuration is not the app's.
            change.setLocales(LocaleList.forLanguageTags("pt-BR"));
            same(context.createConfigurationContext(change).getString(R.string.language), "pt");
            check(context, "es", "MX");

            // The codes are those of resource tables: the old ones, and three letters in two bytes.
            for (String[] codes : new String[][] {{"he-IL", "iw", "IL"}, {"id-ID", "in", "ID"}, {"yi", "ji", "\0\0"}, {"ja", "ja", "\0\0"},
                    {"zh-Hant-TW", "zh", "TW"}, {"fil-PH", "\u00ad\u0005", "PH"}, {"es-419", "es", "\u00a4\u0024"}}) {
                change.setLocales(LocaleList.forLanguageTags(codes[0]));
                res.updateConfiguration(change, null);
                check(context, codes[1], codes[2]);
            }
            change.setLocales(LocaleList.forLanguageTags("fil-419"));
            res.updateConfiguration(change, null);
            same(matches(res.getAssets(), "fil", "419") + " " + matches(res.getAssets(), "fi", "41"), "true false");
        } finally {
            res.updateConfiguration(before, null);
        }
        check(context, "de", "DE");
    }

    private static void check(Context context, String language, String country) {
        final int[] got = read(context.getAssets());
        final StringBuilder codes = new StringBuilder();
        for (int i = 0; i < 4; i++) codes.append((char) got[i]);
        same(codes.toString(), language + country);
        same(Arrays.toString(Arrays.copyOfRange(got, 4, got.length)), Arrays.toString(fromJava(context.getResources().getConfiguration())));
    }

    private static int[] fromJava(Configuration c) {
        return new int[] {c.mcc, c.mnc, c.orientation, c.touchscreen, c.densityDpi, c.keyboard, c.navigation, c.smallestScreenWidthDp,
                c.screenWidthDp, c.screenHeightDp, c.screenLayout & Configuration.SCREENLAYOUT_SIZE_MASK,
                (c.screenLayout & Configuration.SCREENLAYOUT_LONG_MASK) >> 4, (c.screenLayout & Configuration.SCREENLAYOUT_LAYOUTDIR_MASK) >> 6,
                c.uiMode & Configuration.UI_MODE_TYPE_MASK, (c.uiMode & Configuration.UI_MODE_NIGHT_MASK) >> 4, Build.VERSION.SDK_INT};
    }
}
