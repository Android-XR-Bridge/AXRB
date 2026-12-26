package axrb.test.views;

import android.app.Application;
import android.content.ComponentCallbacks;
import android.content.res.Configuration;

public class TestApplication extends Application {
    static boolean sCreated;
    static final long MAX_MEMORY = Runtime.getRuntime().maxMemory();

    @Override
    public void onCreate() {
        super.onCreate();
        sCreated = true;
        registerComponentCallbacks(new ComponentCallbacks() {
            @Override
            public void onConfigurationChanged(Configuration changed) {
                Report.result("configuration", changed.screenWidthDp + "x" + changed.screenHeightDp + "/" + getResources().getDisplayMetrics().widthPixels);
            }

            @Override
            public void onLowMemory() {}
        });
    }
}
