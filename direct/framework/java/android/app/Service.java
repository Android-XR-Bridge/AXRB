package android.app;

import android.content.ComponentCallbacks2;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.res.Configuration;
import android.os.IBinder;

/** Work without a window. Runs in the app's process, on its main thread (LocalComponents). */
public abstract class Service extends ContextWrapper implements ComponentCallbacks2 {
    public static final int START_CONTINUATION_MASK = 0xf;
    public static final int START_STICKY_COMPATIBILITY = 0;
    public static final int START_STICKY = 1;
    public static final int START_NOT_STICKY = 2;
    public static final int START_REDELIVER_INTENT = 3;
    public static final int START_FLAG_REDELIVERY = 1;
    public static final int START_FLAG_RETRY = 2;
    public static final int STOP_FOREGROUND_REMOVE = 1;
    public static final int STOP_FOREGROUND_DETACH = 2;

    private Application mApplication;
    private LocalComponents mComponents;
    private int mForegroundType;

    public Service() {
        super(null);
    }

    final void attach(android.content.Context context, Application application, String className, LocalComponents components) {
        attachBaseContext(context);
        mApplication = application;
        mComponents = components;
    }

    public final Application getApplication() {
        return mApplication;
    }

    public void onCreate() {}

    @Deprecated
    public void onStart(Intent intent, int startId) {}

    public int onStartCommand(Intent intent, int flags, int startId) {
        onStart(intent, startId);
        return START_STICKY;
    }

    public void onDestroy() {}

    public void onConfigurationChanged(Configuration newConfig) {}

    public void onLowMemory() {}

    public void onTrimMemory(int level) {}

    public abstract IBinder onBind(Intent intent);

    public boolean onUnbind(Intent intent) {
        return false;
    }

    public void onRebind(Intent intent) {}

    public void onTaskRemoved(Intent rootIntent) {}

    public final void stopSelf() {
        stopSelfResult(-1);
    }

    public final void stopSelf(int startId) {
        stopSelfResult(startId);
    }

    public final boolean stopSelfResult(int startId) {
        return mComponents != null && mComponents.stopSelf(this, startId);
    }

    public final void startForeground(int id, Notification notification) {
        startForeground(id, notification, android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_MANIFEST);
    }

    public final void startForeground(int id, Notification notification, int foregroundServiceType) {
        mForegroundType = foregroundServiceType;
    }

    public final int getForegroundServiceType() {
        return mForegroundType;
    }

    public final void stopForeground(boolean removeNotification) {
        mForegroundType = 0;
    }

    public final void stopForeground(int flags) {
        mForegroundType = 0;
    }
}
