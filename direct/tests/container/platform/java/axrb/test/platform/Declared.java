package axrb.test.platform;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

public class Declared extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        // Finished later, from another thread.
        final PendingResult result = goAsync();
        new Thread(() -> {
            result.setResultData(result.getResultData() + " declared");
            result.finish();
        }).start();
    }
}
