package axrb.test.platform;

import android.app.Service;
import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;

/** Started and bound; tells what happened to it. */
public class Counter extends Service {
    static final StringBuffer events = new StringBuffer();

    final class Local extends Binder {
        Counter service() {
            return Counter.this;
        }
    }

    @Override
    public void onCreate() {
        events.append(getApplication() == getApplicationContext() ? "create " : "create? ");
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        events.append("start").append(startId).append(':').append(intent.getStringExtra("word")).append(' ');
        return START_NOT_STICKY;
    }

    @Override
    public IBinder onBind(Intent intent) {
        events.append("bind ");
        return new Local();
    }

    @Override
    public boolean onUnbind(Intent intent) {
        events.append("unbind ");
        return false;
    }

    @Override
    public void onDestroy() {
        events.append("destroy");
    }
}
