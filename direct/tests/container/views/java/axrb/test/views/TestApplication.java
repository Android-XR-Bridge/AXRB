package axrb.test.views;

import android.app.Application;

public class TestApplication extends Application {
    static boolean sCreated;

    @Override
    public void onCreate() {
        super.onCreate();
        sCreated = true;
    }
}
