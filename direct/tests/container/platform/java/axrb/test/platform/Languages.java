package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.app.Activity;
import android.app.LocaleManager;
import android.content.ComponentCallbacks;
import android.content.Context;
import android.content.Intent;
import android.content.res.Configuration;
import android.os.Bundle;
import android.os.LocaleList;
import java.util.Locale;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

/** The languages that an app chooses for itself. As an activity: one that does not handle a change, so it is made anew. */
public class Languages extends Activity {
    static final LinkedBlockingQueue<String> sTold = new LinkedBlockingQueue<>();

    private static Languages sShown;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        sShown = this;
        sTold.add("made " + getString(R.string.greeting) + (state != null));
    }

    static void choose(Context context) throws Exception {
        final LocaleManager manager = context.getSystemService(LocaleManager.class);
        final LocaleList system = LocaleList.getDefault();
        final Locale chosen = Locale.getDefault();
        same(manager.getApplicationLocales(), LocaleList.getEmptyLocaleList());
        same(manager.getApplicationLocales(context.getPackageName()).size(), 0);
        same(manager.getSystemLocales(), system);
        fails(SecurityException.class, () -> manager.getApplicationLocales("not.there"));

        final ComponentCallbacks callbacks = new ComponentCallbacks() {
            @Override
            public void onConfigurationChanged(Configuration changed) {
                sTold.add("app " + changed.getLocales().toLanguageTags());
            }

            @Override
            public void onLowMemory() {}
        };
        context.registerComponentCallbacks(callbacks);
        final String greeting = context.getString(R.string.greeting);
        final Context hebrew = context.createConfigurationContext(only(new Locale("iw", "IL")));
        context.startActivity(new Intent(context, Languages.class));
        same(next(), "made " + greeting + "false");

        manager.setApplicationLocales(LocaleList.forLanguageTags("in-ID,fr"));
        same(next(), "app " + "id-ID,fr," + system.toLanguageTags());
        same(next(), "activity " + new Locale("in", "ID"));
        same(next(), "made Selamat siangtrue");
        same(context.getString(R.string.greeting) + context.getApplicationContext().getString(R.string.greeting), "Selamat siangSelamat siang");
        same(hebrew.getString(R.string.greeting), "\u05e9\u05dc\u05d5\u05dd"); // keeps its own
        same(Locale.getDefault(), new Locale("in", "ID"));
        same(LocaleList.getDefault().get(1), Locale.FRENCH);
        same(manager.getApplicationLocales(), LocaleList.forLanguageTags("in-ID,fr"));
        same(manager.getSystemLocales(), system);

        context.unregisterComponentCallbacks(callbacks);
        manager.setApplicationLocales(LocaleList.getEmptyLocaleList());
        same(next(), "activity " + chosen);
        same(next(), "made " + greeting + "true");
        same(LocaleList.getDefault(), system);
        same(context.getString(R.string.greeting), greeting);
        sShown.finish();
    }

    private static Configuration only(Locale locale) {
        final Configuration change = new Configuration();
        change.setLocale(locale);
        return change;
    }

    private static String next() throws InterruptedException {
        return sTold.poll(10, TimeUnit.SECONDS);
    }
}
