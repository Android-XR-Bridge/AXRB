package android.app.job;

import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.IBinder;

/** Base of the app's job handlers; LocalJobScheduler creates and drives instances in this process. */
public abstract class JobService extends Service {
    public static final String PERMISSION_BIND = "android.permission.BIND_JOB_SERVICE";

    private LocalJobScheduler mScheduler;

    public JobService() {}

    void attach(Context base, LocalJobScheduler scheduler) {
        attachBaseContext(base);
        mScheduler = scheduler;
    }

    @Override
    public final IBinder onBind(Intent intent) {
        return null;
    }

    public abstract boolean onStartJob(JobParameters params);

    public abstract boolean onStopJob(JobParameters params);

    public final void jobFinished(JobParameters params, boolean wantsReschedule) {
        if (mScheduler != null) mScheduler.jobFinished(this, params, wantsReschedule);
    }
}
