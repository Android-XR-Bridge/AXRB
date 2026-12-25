package axrb.test.views;

import android.app.Application;

public class TestApplication extends Application {
    static boolean sCreated;
    static final long MAX_MEMORY = Runtime.getRuntime().maxMemory();

    @Override
    public void onCreate() {
        super.onCreate();
        sCreated = true;
    }
}
