package axrb.test.platform;

import android.app.IntentService;
import android.content.Intent;

public class Worker extends IntentService {
    static final StringBuffer events = new StringBuffer();

    public Worker() {
        super("worker");
    }

    @Override
    protected void onHandleIntent(Intent intent) {
        events.append(Thread.currentThread().getName()).append(' ').append(intent.getIntExtra("n", 0)).append(' ');
    }

    @Override
    public void onDestroy() {
        super.onDestroy();
        events.append("destroy");
    }
}
