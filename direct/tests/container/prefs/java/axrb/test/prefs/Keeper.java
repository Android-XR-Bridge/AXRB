package axrb.test.prefs;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;

/** Changes preferences when it is started and when it is stopped. */
public class Keeper extends Service {
    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        MainActivity.applyMany(getSharedPreferences("started", MODE_PRIVATE));
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        super.onDestroy();
        MainActivity.applyMany(getSharedPreferences("stopped", MODE_PRIVATE));
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
