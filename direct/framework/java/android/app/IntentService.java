package android.app;

import android.content.Intent;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Message;

/** Handles the intents it is started with one by one on a thread of its own. */
@Deprecated
public abstract class IntentService extends Service {
    private final String mName;
    private HandlerThread mThread;
    private Handler mHandler;
    private boolean mRedelivery;

    public IntentService(String name) {
        mName = name;
    }

    public void setIntentRedelivery(boolean enabled) {
        mRedelivery = enabled;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        mThread = new HandlerThread("IntentService[" + mName + "]");
        mThread.start();
        mHandler = new Handler(mThread.getLooper()) {
            @Override
            public void handleMessage(Message msg) {
                onHandleIntent((Intent) msg.obj);
                stopSelf(msg.arg1);
            }
        };
    }

    @Override
    public void onStart(Intent intent, int startId) {
        mHandler.sendMessage(mHandler.obtainMessage(0, startId, 0, intent));
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        onStart(intent, startId);
        return mRedelivery ? START_REDELIVER_INTENT : START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        mThread.quit();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    protected abstract void onHandleIntent(Intent intent);
}
