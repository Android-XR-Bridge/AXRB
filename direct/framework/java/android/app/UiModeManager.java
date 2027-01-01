package android.app;

import android.content.res.Configuration;

public class UiModeManager {
    public static final int MODE_NIGHT_AUTO = 0;
    public static final int MODE_NIGHT_NO = 1;
    public static final int MODE_NIGHT_YES = 2;

    private int mNightMode = MODE_NIGHT_NO;

    UiModeManager() {}

    public int getCurrentModeType() {
        return Configuration.UI_MODE_TYPE_NORMAL;
    }

    public void setNightMode(int mode) {
        mNightMode = mode;
    }

    public int getNightMode() {
        return mNightMode;
    }
}
