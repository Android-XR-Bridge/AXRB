package android.content.res;

import android.os.LocaleList;
import android.util.DisplayMetrics;

/** The host display the session renders to (window client area or headless surface). */
final class ResourcesHost {
    private ResourcesHost() {}

    static DisplayMetrics displayMetrics() {
        int[] info = new int[3];
        nativeDisplayInfo(info);
        DisplayMetrics m = new DisplayMetrics();
        m.widthPixels = info[0];
        m.heightPixels = info[1];
        m.densityDpi = info[2];
        m.density = info[2] / (float) DisplayMetrics.DENSITY_DEFAULT;
        m.scaledDensity = m.density;
        m.xdpi = info[2];
        m.ydpi = info[2];
        return m;
    }

    static Configuration configuration() {
        DisplayMetrics m = displayMetrics();
        Configuration c = new Configuration();
        c.fontScale = 1;
        c.setLocales(LocaleList.getDefault());
        c.uiMode = Configuration.UI_MODE_TYPE_NORMAL | Configuration.UI_MODE_NIGHT_NO;
        c.touchscreen = Configuration.TOUCHSCREEN_FINGER;
        c.keyboard = Configuration.KEYBOARD_QWERTY;
        c.keyboardHidden = Configuration.KEYBOARDHIDDEN_NO;
        c.hardKeyboardHidden = Configuration.HARDKEYBOARDHIDDEN_NO;
        c.navigation = Configuration.NAVIGATION_NONAV;
        c.navigationHidden = Configuration.NAVIGATIONHIDDEN_NO;
        c.densityDpi = m.densityDpi;
        c.screenWidthDp = (int) (m.widthPixels / m.density);
        c.screenHeightDp = (int) (m.heightPixels / m.density);
        c.smallestScreenWidthDp = Math.min(c.screenWidthDp, c.screenHeightDp);
        c.orientation = m.widthPixels > m.heightPixels ? Configuration.ORIENTATION_LANDSCAPE
                : Configuration.ORIENTATION_PORTRAIT;
        // Screen size class and aspect, as WindowManagerService computes them.
        int longDp = Math.max(c.screenWidthDp, c.screenHeightDp);
        int shortDp = Math.min(c.screenWidthDp, c.screenHeightDp);
        int size;
        if (longDp >= 960 && shortDp >= 720) {
            size = Configuration.SCREENLAYOUT_SIZE_XLARGE;
        } else if (longDp >= 640 && shortDp >= 480) {
            size = Configuration.SCREENLAYOUT_SIZE_LARGE;
        } else if (longDp >= 470 && shortDp >= 320) {
            size = Configuration.SCREENLAYOUT_SIZE_NORMAL;
        } else {
            size = Configuration.SCREENLAYOUT_SIZE_SMALL;
        }
        int aspect = (longDp * 3) / 5 >= (shortDp - 1) ? Configuration.SCREENLAYOUT_LONG_YES
                : Configuration.SCREENLAYOUT_LONG_NO;
        c.screenLayout |= size | aspect;
        return c;
    }

    /** out = {widthPixels, heightPixels, densityDpi}. */
    private static native void nativeDisplayInfo(int[] out);
}
