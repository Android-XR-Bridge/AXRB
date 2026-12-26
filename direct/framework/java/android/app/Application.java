package android.app;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Configuration;
import android.os.Bundle;
import java.util.ArrayList;

public class Application extends ContextWrapper implements android.content.ComponentCallbacks2 {
    public interface ActivityLifecycleCallbacks {
        void onActivityCreated(Activity activity, Bundle savedInstanceState);

        void onActivityStarted(Activity activity);

        void onActivityResumed(Activity activity);

        void onActivityPaused(Activity activity);

        void onActivityStopped(Activity activity);

        void onActivitySaveInstanceState(Activity activity, Bundle outState);

        void onActivityDestroyed(Activity activity);
    }

    private final ArrayList<ActivityLifecycleCallbacks> mCallbacks = new ArrayList<ActivityLifecycleCallbacks>();

    public Application() {
        super(null);
    }

    /** The package's name: apps have one process here. */
    public static String getProcessName() {
        return ActivityThread.currentProcessName();
    }

    /** Called by ActivityThread before onCreate. */
    final void attach(Context context) {
        attachBaseContext(context);
    }

    public void onCreate() {}

    public void onTerminate() {}

    public void onConfigurationChanged(Configuration newConfig) {}

    public void onLowMemory() {}

    public void onTrimMemory(int level) {}

    private final ArrayList<android.content.ComponentCallbacks> mComponentCallbacks = new ArrayList<android.content.ComponentCallbacks>();

    /** They hear of a new configuration. The runtime has no news about memory for them. */
    @Override
    public void registerComponentCallbacks(android.content.ComponentCallbacks callback) {
        synchronized (mComponentCallbacks) {
            mComponentCallbacks.add(callback);
        }
    }

    @Override
    public void unregisterComponentCallbacks(android.content.ComponentCallbacks callback) {
        synchronized (mComponentCallbacks) {
            mComponentCallbacks.remove(callback);
        }
    }

    void dispatchConfigurationChanged(Configuration config) {
        onConfigurationChanged(config);
        final android.content.ComponentCallbacks[] all;
        synchronized (mComponentCallbacks) {
            all = mComponentCallbacks.toArray(new android.content.ComponentCallbacks[0]);
        }
        for (android.content.ComponentCallbacks c : all) c.onConfigurationChanged(config);
    }

    public void registerActivityLifecycleCallbacks(ActivityLifecycleCallbacks callback) {
        synchronized (mCallbacks) {
            mCallbacks.add(callback);
        }
    }

    public void unregisterActivityLifecycleCallbacks(ActivityLifecycleCallbacks callback) {
        synchronized (mCallbacks) {
            mCallbacks.remove(callback);
        }
    }

    private ActivityLifecycleCallbacks[] callbacks() {
        synchronized (mCallbacks) {
            return mCallbacks.toArray(new ActivityLifecycleCallbacks[0]);
        }
    }

    void dispatchActivityCreated(Activity activity, Bundle savedInstanceState) {
        for (ActivityLifecycleCallbacks c : callbacks()) c.onActivityCreated(activity, savedInstanceState);
        for (ActivityLifecycleCallbacks c : activity.lifecycleCallbacks()) c.onActivityCreated(activity, savedInstanceState);
    }

    void dispatchActivityStarted(Activity activity) {
        for (ActivityLifecycleCallbacks c : callbacks()) c.onActivityStarted(activity);
        for (ActivityLifecycleCallbacks c : activity.lifecycleCallbacks()) c.onActivityStarted(activity);
    }

    void dispatchActivityResumed(Activity activity) {
        for (ActivityLifecycleCallbacks c : callbacks()) c.onActivityResumed(activity);
        for (ActivityLifecycleCallbacks c : activity.lifecycleCallbacks()) c.onActivityResumed(activity);
    }

    void dispatchActivityPaused(Activity activity) {
        for (ActivityLifecycleCallbacks c : callbacks()) c.onActivityPaused(activity);
        for (ActivityLifecycleCallbacks c : activity.lifecycleCallbacks()) c.onActivityPaused(activity);
    }

    void dispatchActivityStopped(Activity activity) {
        for (ActivityLifecycleCallbacks c : callbacks()) c.onActivityStopped(activity);
        for (ActivityLifecycleCallbacks c : activity.lifecycleCallbacks()) c.onActivityStopped(activity);
    }

    void dispatchActivityDestroyed(Activity activity) {
        for (ActivityLifecycleCallbacks c : callbacks()) c.onActivityDestroyed(activity);
        for (ActivityLifecycleCallbacks c : activity.lifecycleCallbacks()) c.onActivityDestroyed(activity);
    }
}
