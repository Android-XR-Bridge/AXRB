package android.app;

import android.os.LocaleList;

/**
 * The languages of this app, chosen apart from the system's: what AndroidX's AppCompatDelegate.setApplicationLocales uses
 * since Android 13. They are kept until the app sets others.
 */
public class LocaleManager {
    private final ActivityThread mThread;

    LocaleManager(ActivityThread thread) {
        mThread = thread;
    }

    /** Empty when the app has the system's languages. */
    public LocaleList getApplicationLocales() {
        return mThread.appLocales();
    }

    /** Only the app's own can be asked for. */
    public LocaleList getApplicationLocales(String appPackageName) {
        check(appPackageName);
        return getApplicationLocales();
    }

    /** An empty list goes back to the system's. Activities that do not handle a new language are made anew. */
    public void setApplicationLocales(LocaleList locales) {
        mThread.setAppLocales(locales);
    }

    /** Hidden. */
    public void setApplicationLocales(String appPackageName, LocaleList locales) {
        check(appPackageName);
        setApplicationLocales(locales);
    }

    public LocaleList getSystemLocales() {
        return mThread.systemLocales();
    }

    private static void check(String appPackageName) {
        if (appPackageName.equals(ActivityThread.currentPackageName())) return;
        throw new SecurityException("The languages of " + appPackageName + " belong to that app");
    }
}
