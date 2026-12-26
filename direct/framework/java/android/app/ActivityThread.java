package android.app;

import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.res.Resources;
import android.os.LocaleList;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import com.android.internal.policy.PhoneWindow;

/**
 * The application's main thread: binds the application, launches the launcher
 * activity and runs the main looper until the session ends (the last activity
 * finished or the host window was closed).
 *
 * Runtime-internal (hidden on Android). The host calls main() on the thread
 * that owns the host window, with the launch description as arguments.
 */
public final class ActivityThread {
    private static final String TAG = "ActivityThread";

    private static ActivityThread sCurrentActivityThread;

    private final Handler mH;
    private ApplicationInfo mInfo;
    private ClassLoader mClassLoader;
    private Application mApplication;
    private CharSequence mLabel;

    /**
     * A started activity; the task's back stack, bottom first. One that is made
     * again keeps its record: activities above it owe their result to that.
     */
    private static final class Record {
        Activity activity;
        Record resultTo;
        final int requestCode;
        android.view.View decor;
        /** Of activities that have ended, for when this one is in front again. */
        final java.util.ArrayList<Result> results = new java.util.ArrayList<Result>();

        Record(Activity activity, Record resultTo, int requestCode) {
            this.activity = activity;
            this.resultTo = resultTo;
            this.requestCode = requestCode;
        }
    }

    private static final class Result {
        final int requestCode;
        final int resultCode;
        final Intent data;

        Result(int requestCode, int resultCode, Intent data) {
            this.requestCode = requestCode;
            this.resultCode = resultCode;
            this.data = data;
        }
    }

    private final java.util.ArrayList<Record> mStack = new java.util.ArrayList<Record>();

    private ActivityThread() {
        mH = new Handler(Looper.getMainLooper());
    }

    public static ActivityThread currentActivityThread() {
        return sCurrentActivityThread;
    }

    public static Application currentApplication() {
        ActivityThread t = sCurrentActivityThread;
        return t != null ? t.mApplication : null;
    }

    public static String currentPackageName() {
        ActivityThread t = sCurrentActivityThread;
        return t != null && t.mInfo != null ? t.mInfo.packageName : null;
    }

    /** Known before any code of the app runs. */
    public static String currentProcessName() {
        ActivityThread t = sCurrentActivityThread;
        return t != null && t.mInfo != null ? t.mInfo.processName : null;
    }

    private final LocalComponents mComponents = new LocalComponents(this);

    LocalComponents components() {
        return mComponents;
    }

    Application getApplication() {
        return mApplication;
    }

    /**
     * args: package, application class ("" for android.app.Application),
     * launcher activity class, label, APK path, data directory, targetSdk,
     * minSdk (all guest values).
     */
    public static void main(String[] args) throws Exception {
        if (args == null || args.length < 8) throw new IllegalArgumentException("bad launch arguments");
        // As RuntimeInit does: apps chain their handlers to this one (Unity's
        // calls the previous handler unconditionally).
        Thread.setDefaultUncaughtExceptionHandler((t, e) -> {
            Log.e("AndroidRuntime", "FATAL EXCEPTION: " + t.getName() + "\nProcess: " + args[0] + ", PID: "
                    + android.os.Process.myPid(), e);
            try {
                QueuedWork.waitToFinish();
            } finally {
                Runtime.getRuntime().halt(10);
            }
        });
        Looper.prepareMainLooper();
        ActivityThread thread = new ActivityThread();
        sCurrentActivityThread = thread;
        try {
            thread.bindApplication(args);
            thread.launchActivity(args[2]);
            thread.watchForStopRequest();
            Looper.loop();
        } finally {
            QueuedWork.waitToFinish();  // The host ends the process next, also after an exception.
        }
        Log.i(TAG, "main looper ended; session over");
    }

    private boolean mHostIconShown;

    private void bindApplication(String[] args) throws Exception {
        ApplicationInfo info = new ApplicationInfo();
        info.packageName = args[0];
        info.processName = args[0];
        info.className = args[1].length() == 0 ? null : args[1];
        info.name = info.className;
        info.nonLocalizedLabel = args[3];
        info.sourceDir = args[4];
        info.publicSourceDir = args[4];
        info.dataDir = args[5];
        info.targetSdkVersion = Integer.parseInt(args[6]);
        info.minSdkVersion = Integer.parseInt(args[7]);
        info.uid = android.os.Process.myUid();
        info.nativeLibraryDir = System.getProperty("axrb.nativeLibraryDir", "/data/app/" + args[0] + "/lib/arm64");
        info.flags = ApplicationInfo.FLAG_HAS_CODE | ApplicationInfo.FLAG_INSTALLED;
        mInfo = info;
        mLabel = args[3];
        mClassLoader = dalvik.system.PathClassLoader.forApp(info.sourceDir, System.getProperty("axrb.appJar"),
                info.nativeLibraryDir, ClassLoader.getSystemClassLoader());
        Thread.currentThread().setContextClassLoader(mClassLoader);
        loadAppLocales();
        com.axrb.runtime.NativeLoader.setAppClassLoader(mClassLoader);

        ContextImpl appContext = createContext();
        // Before the app's first code runs: apps size their caches by it.
        ApplicationInfo declared = ((ApplicationPackageManager) appContext.getPackageManager()).manifest().application;
        boolean large = (declared.flags & ApplicationInfo.FLAG_LARGE_HEAP) != 0;
        ActivityManager.nativeSetMaxMemory((long) (large ? ActivityManager.LARGE_MEMORY_CLASS : ActivityManager.MEMORY_CLASS) << 20);
        Application app;
        if (info.className == null) {
            app = new Application();
        } else {
            app = (Application) mClassLoader.loadClass(info.className).newInstance();
        }
        appContext.mOuter = app;
        app.attach(appContext);
        mApplication = app;
        installProviders(app);
        app.onCreate();
    }

    private final java.util.ArrayList<android.content.ContentProvider> mProviders = new java.util.ArrayList<>();

    /**
     * Main thread: tells the app what became another one, once the resources have it. changed: ActivityInfo.CONFIG_ flags.
     * Android makes an activity anew when it does not handle one of them itself. Here that is so for another language only:
     * a window on a desktop changes its size often, and the views follow without.
     */
    public void configurationChanged(int changed) {
        if (changed == 0 || mApplication == null) return;
        final android.content.res.Configuration config = new android.content.res.Configuration(
                mApplication.getResources().getConfiguration());
        mApplication.dispatchConfigurationChanged(config);
        mComponents.configurationChanged(config);
        for (android.content.ContentProvider p : mProviders) p.onConfigurationChanged(config);
        final int language = android.content.pm.ActivityInfo.CONFIG_LOCALE | android.content.pm.ActivityInfo.CONFIG_LAYOUT_DIRECTION;
        for (Record r : mStack.toArray(new Record[0])) {
            final Activity a = r.activity;
            if (a.mFinished || a.mDestroyed) continue;
            if ((changed & ~a.mHandledChanges) == 0) {
                a.onConfigurationChanged(new android.content.res.Configuration(a.getResources().getConfiguration()));
            } else if ((changed & ~a.mHandledChanges & language) != 0) {
                scheduleRecreate(a);
            }
        }
        android.view.WindowManagerGlobal.getInstance().dispatchConfigurationChanged();
    }

    // --- the app's own languages ----------------------------------------------------------

    private LocaleList mSystemLocales;
    private LocaleList mAppLocales = LocaleList.getEmptyLocaleList();

    private java.io.File localesFile() {
        return new java.io.File(mInfo.dataDir, ".app-locales");
    }

    /** The languages chosen in an earlier session. Before anything asks for the default one. */
    private void loadAppLocales() {
        mSystemLocales = com.axrb.runtime.ResourceLocales.ofUser();
        try {
            mAppLocales = LocaleList.forLanguageTags(new String(java.nio.file.Files.readAllBytes(localesFile().toPath()),
                    java.nio.charset.StandardCharsets.UTF_8).trim());
        } catch (java.io.IOException e) {
            // none chosen
        }
        LocaleList.setDefault(effectiveLocales());
    }

    /** Java's default language becomes the one of all that the app's resources are in. */
    private void setDefaultLocales(LocaleList all) {
        LocaleList.setDefault(all, all.indexOf(mAppResources.getConfiguration().getLocales().get(0)));
    }

    /** The app's first, then the system's. */
    private LocaleList effectiveLocales() {
        if (mAppLocales.isEmpty()) return mSystemLocales;
        return LocaleList.forLanguageTags(mAppLocales.toLanguageTags() + "," + mSystemLocales.toLanguageTags());
    }

    synchronized LocaleList systemLocales() {
        return mSystemLocales;
    }

    synchronized LocaleList appLocales() {
        return mAppLocales;
    }

    /** What the resources of the app get follows on the main thread. */
    synchronized void setAppLocales(LocaleList locales) {
        if (locales.equals(mAppLocales)) return;
        mAppLocales = locales;
        try {
            if (locales.isEmpty()) {
                java.nio.file.Files.deleteIfExists(localesFile().toPath());
            } else {
                java.nio.file.Files.write(localesFile().toPath(), locales.toLanguageTags().getBytes(java.nio.charset.StandardCharsets.UTF_8));
            }
        } catch (java.io.IOException e) {
            Log.w(TAG, "the app's languages are not kept", e);
        }
        final LocaleList all = effectiveLocales();
        mH.post(new Runnable() {
            public void run() {
                LocaleList.setDefault(all);
                final int changed = Resources.onLocalesChanged(all);
                setDefaultLocales(all);
                configurationChanged(changed);
            }
        });
    }

    private void installProviders(Application app) throws Exception {
        java.util.ArrayList<android.content.pm.ProviderInfo> providers = new java.util.ArrayList<>(
                ((ApplicationPackageManager) app.getPackageManager()).manifest().providers);
        providers.sort((a, b) -> Integer.compare(b.initOrder, a.initOrder));
        for (android.content.pm.ProviderInfo info : providers) {
            // Providers of other processes (":name") do not exist in this one.
            if (!info.enabled || (info.processName != null && !info.processName.equals(mInfo.processName))) continue;
            android.content.ContentProvider provider;
            try {
                provider = (android.content.ContentProvider) mClassLoader.loadClass(info.name).getDeclaredConstructor().newInstance();
            } catch (ReflectiveOperationException | LinkageError e) {
                Log.w(TAG, "cannot create provider " + info.name + ": " + e);
                continue;
            }
            provider.attachInfo(app, info);
            mProviders.add(provider);
        }
    }

    /** Those of the application and its services, and those of its activities. A language that an app sets stays in them. */
    private Resources mAppResources, mActivityResources;

    /** For the application and its services. */
    ContextImpl createContext() {
        if (mAppResources == null) {
            mAppResources = Resources.forDisplay(null);
            setDefaultLocales(LocaleList.getDefault());
        }
        return createContext(mAppResources);
    }

    ContextImpl createContext(Resources resources) {
        return new ContextImpl(this, mInfo, mClassLoader, resources);
    }

    private void launchActivity(String className) throws Exception {
        ComponentName component = new ComponentName(mInfo.packageName, className);
        Intent intent = new Intent(Intent.ACTION_MAIN);
        intent.addCategory(Intent.CATEGORY_LAUNCHER);
        intent.setComponent(component);
        intent.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
        performLaunch(intent, null, -1);
    }

    private Record top() {
        return mStack.isEmpty() ? null : mStack.get(mStack.size() - 1);
    }

    private Record find(Activity activity) {
        for (Record r : mStack) {
            if (r.activity == activity) return r;
        }
        return null;
    }

    /**
     * Starts an activity of this package on top of the task (caller null for
     * a non-activity context). Other packages' activities do not exist here.
     */
    void startActivity(Activity caller, Intent intent, final int requestCode) {
        android.content.pm.ResolveInfo ri = mApplication.getPackageManager().resolveActivity(intent,
                intent.getComponent() == null ? android.content.pm.PackageManager.MATCH_DEFAULT_ONLY : 0);
        if (ri == null || ri.activityInfo == null) {
            throw new android.content.ActivityNotFoundException("No Activity found to handle " + intent);
        }
        final Intent launch = new Intent(intent);
        launch.setComponent(new ComponentName(mInfo.packageName, ri.activityInfo.name));
        final Record from = caller != null ? find(caller) : null;
        final Record resultTo;
        final int code;
        if (from == null || (intent.getFlags() & Intent.FLAG_ACTIVITY_FORWARD_RESULT) == 0) {
            resultTo = requestCode >= 0 ? from : null;
            code = requestCode;
        } else if (requestCode >= 0) {
            throw new android.util.AndroidRuntimeException("FORWARD_RESULT_FLAG used while also requesting a result");
        } else {
            // The new one answers instead, unless the caller already has with finish().
            resultTo = caller.mFinished ? null : from.resultTo;
            code = from.requestCode;
            if (!caller.mFinished) from.resultTo = null;
        }
        mH.post(new Runnable() {
            public void run() {
                try {
                    performLaunch(launch, resultTo, code);
                } catch (Exception e) {
                    throw new RuntimeException("Unable to start activity " + launch.getComponent(), e);
                }
            }
        });
    }

    /** Android's order: caller paused, new activity created/started/resumed, caller stopped. */
    private void performLaunch(Intent intent, Record resultTo, int requestCode) throws Exception {
        Record caller = top();
        if (caller != null && caller.activity.mResumed) {
            caller.activity.onWindowFocusChanged(false);
            caller.activity.performPause();
        }
        Activity activity = createActivity(intent, intent.getComponent());
        if (resultTo != null) activity.mCallingActivity = resultTo.activity.getComponentName();
        Record r = new Record(activity, resultTo, requestCode);
        mStack.add(r);
        activity.performCreate(null);
        activity.performStart();
        activity.performResume();
        if (!activity.mFinished) makeVisible(r);
        if (hidesStopped()) {
            android.view.WindowManagerGlobal.getInstance().runAfterPicture(() -> updateStopped(true));
        } else if (caller != null && !caller.activity.mStopped && !caller.activity.mDestroyed) {
            caller.activity.performStop();
        }
    }

    private static boolean hidesStopped() {
        return android.view.WindowManagerGlobal.getInstance().hidesStopped();
    }

    private boolean isCovered(Record r) {
        for (int i = mStack.size() - 1; mStack.get(i) != r; i--) {
            if (covers(mStack.get(i))) return true;
        }
        return false;
    }

    /**
     * Whether an activity hides what is below: it is shown, and neither its
     * window nor the manifest's theme (AOSP ActivityInfo.isTranslucentOrFloating)
     * is translucent or a dialog's.
     */
    private boolean covers(Record r) {
        if (r.decor == null || r.decor.getVisibility() != android.view.View.VISIBLE || r.activity.mFinished
                || ((PhoneWindow) r.activity.getWindow()).showsWhatIsBelow()) {
            return false;
        }
        int style = 0;
        try {
            style = mApplication.getPackageManager().getActivityInfo(r.activity.getComponentName(), 0).getThemeResource();
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            // as createActivity
        }
        final Resources.Theme theme = mApplication.getResources().newTheme();
        theme.applyStyle(Resources.selectDefaultTheme(style, mInfo.targetSdkVersion), true);
        final android.content.res.TypedArray a = theme.obtainStyledAttributes(android.R.styleable.Window);
        try {
            return !a.getBoolean(android.R.styleable.Window_windowIsTranslucent, false)
                    && !a.getBoolean(android.R.styleable.Window_windowIsFloating, false);
        } finally {
            a.recycle();
        }
    }

    /**
     * Android's rule: what is below an activity that covers the display is
     * stopped, and its windows are hidden, but not before the display shows the
     * one above. An activity of which something can be seen is paused at most.
     */
    private void updateStopped(boolean stop) {
        for (int i = mStack.size() - 1; i >= 0; i--) {
            final Activity activity = mStack.get(i).activity;
            if (isCovered(mStack.get(i))) {
                if (stop && !activity.mStopped) activity.performStop();
            } else if (activity != top().activity && activity.mStopped && !activity.mFinished) {
                activity.performRestart();
                activity.performStart();
                activity.performResume();
                activity.performPause();
            }
        }
    }

    private Activity createActivity(Intent intent, ComponentName component) throws ReflectiveOperationException {
        Activity activity = (Activity) mClassLoader.loadClass(component.getClassName()).newInstance();
        CharSequence label = mLabel;
        int theme = 0, handled = 0;
        try {
            final android.content.pm.PackageManager pm = mApplication.getPackageManager();
            final android.content.pm.ActivityInfo info = pm.getActivityInfo(component, 0);
            theme = info.getThemeResource();
            handled = info.configChanges;
            final CharSequence own = info.loadLabel(pm);
            if (own != null && own.length() > 0) label = own;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            Log.w(TAG, "not in the manifest: " + component);
        }
        if (mActivityResources == null) mActivityResources = Resources.forDisplay(null);
        final ContextImpl base = createContext(mActivityResources);
        base.mOuter = activity;
        activity.mHandledChanges = handled;
        activity.attach(base, this, mApplication, intent, component, label);
        activity.setTheme(android.content.res.Resources.selectDefaultTheme(theme, mInfo.targetSdkVersion));
        return activity;
    }

    private void makeVisible(final Record r) {
        final Activity activity = r.activity;
        PhoneWindow window = (PhoneWindow) activity.getWindow();
        android.view.WindowManager.LayoutParams attrs = window.getAttributes();
        attrs.setTitle(window.getTitle());
        attrs.type = android.view.WindowManager.LayoutParams.TYPE_BASE_APPLICATION;
        activity.getWindowManager().addView(window.getDecorView(), attrs);
        r.decor = window.getDecorView();
        showHostIcon();
        mH.post(new Runnable() {
            public void run() {
                if (!activity.mFinished && activity.mResumed) activity.onWindowFocusChanged(true);
            }
        });
    }

    /** The app's icon on the desktop window; an app without a usable one keeps the plain one. */
    private void showHostIcon() {
        if (mHostIconShown) return;
        mHostIconShown = true;
        try {
            android.view.WindowManagerGlobal.getInstance().setHostIcon(
                    mApplication.getPackageManager().getApplicationIcon(mInfo.packageName));
        } catch (android.content.pm.PackageManager.NameNotFoundException | RuntimeException e) {
            Log.w(TAG, "no window icon: " + e);
        }
    }

    void onActivityTitleChanged(Activity activity, CharSequence title) {
        Record top = top();
        if (top != null && activity == top.activity) android.view.WindowManagerGlobal.getInstance().setHostTitle(title);
    }

    /**
     * The host asks the session to end (its window or the launcher closed):
     * the activity leaves like it would for the home screen, then the main
     * looper ends.
     */
    private void watchForStopRequest() {
        Thread watcher = new Thread(new Runnable() {
            public void run() {
                nativeWaitForStopRequest();
                mH.post(new Runnable() {
                    public void run() {
                        Log.i(TAG, "session end requested");
                        if (mStack.isEmpty()) {
                            Looper.shutdownMainLooperForSessionEnd();
                            return;
                        }
                        // Top first; the last one ends the session.
                        while (!mStack.isEmpty()) destroyActivity(top().activity);
                    }
                });
            }
        }, "AXRB.SessionEnd");
        watcher.setDaemon(true);
        watcher.start();
    }

    /** Destroys the activity and makes a new one of it with what it saved. */
    void scheduleRecreate(final Activity activity) {
        mH.post(new Runnable() {
            public void run() {
                final Record old = find(activity);
                if (old == null || activity.mDestroyed || activity.mFinished) return;
                final boolean front = old == top();
                if (activity.mResumed) {
                    activity.onWindowFocusChanged(false);
                    activity.performPause();
                }
                final android.os.Bundle state = new android.os.Bundle();
                if (!activity.mStopped) activity.performStop();
                activity.performSaveInstanceState(state);
                final Object kept = activity.onRetainNonConfigurationInstance();
                final int place = old.decor == null || front || !hidesStopped() ? -1
                        : android.view.WindowManagerGlobal.getInstance().getPlace(old.decor);
                if (old.decor != null) {
                    activity.getWindowManager().removeViewImmediate(old.decor);
                    old.decor = null;
                }
                activity.performDestroy();
                try {
                    final Activity made = createActivity(activity.getIntent(), activity.getComponentName());
                    made.mCallingActivity = activity.mCallingActivity;
                    made.mRetained = kept;
                    final Record r = old;
                    r.activity = made;
                    made.performCreate(state);
                    made.performStart();
                    made.performRestoreInstanceState(state);
                    if (front) made.performResume();
                    if (!made.mFinished) makeVisible(r);
                    if (place >= 0 && r.decor != null) android.view.WindowManagerGlobal.getInstance().setPlace(r.decor, place);
                    if (!front && (isCovered(r) || !hidesStopped())) {
                        made.performStop();
                    } else if (!front) {
                        made.performResume();
                        made.performPause();
                    }
                } catch (ReflectiveOperationException e) {
                    throw new RuntimeException("Unable to recreate activity " + activity.getComponentName(), e);
                }
            }
        });
    }

    void scheduleFinish(final Activity activity) {
        mH.post(new Runnable() {
            public void run() {
                destroyActivity(activity);
            }
        });
    }

    private void destroyActivity(Activity activity) {
        Record r = find(activity);
        if (r == null || activity.mDestroyed) return;
        boolean wasTop = r == top();
        if (activity.mResumed) {
            activity.onWindowFocusChanged(false);
            activity.performPause();
        }
        mStack.remove(r);
        if (r.resultTo != null) {
            r.resultTo.results.add(new Result(r.requestCode, activity.getResultCode(), activity.getResultData()));
        }
        Record next = wasTop ? top() : null;
        if (next != null && !next.activity.mDestroyed) {
            // The activity below comes back, with the results it waited for.
            Activity below = next.activity;
            if (below.mStopped) {
                below.performRestart();
                below.performStart();
            }
            if (!below.mFinished) {
                for (Result result : next.results) {
                    below.dispatchActivityResult(result.requestCode, result.resultCode, result.data);
                }
                next.results.clear();
            }
            below.performResume();
            if (!below.mFinished) below.onWindowFocusChanged(true);
        }
        if (!activity.mStopped) activity.performStop();
        if (r.decor != null) {
            activity.getWindowManager().removeViewImmediate(r.decor);
            r.decor = null;
        }
        activity.performDestroy();
        if (hidesStopped()) updateStopped(false);
        if (mStack.isEmpty()) {
            // The task is empty: Android would leave a cached process behind;
            // for a desktop session this is the end.
            Looper.shutdownMainLooperForSessionEnd();
        }
    }

    /** Blocks until the host requests the end of the session. */
    private static native void nativeWaitForStopRequest();
}
