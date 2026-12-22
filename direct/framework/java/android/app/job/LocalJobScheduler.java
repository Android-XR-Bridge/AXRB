package android.app.job;

import android.content.ComponentName;
import android.content.Context;
import android.net.ConnectivityManager;
import android.net.Network;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ThreadFactory;
import java.util.concurrent.TimeUnit;

/**
 * The JobScheduler of this process. Jobs run while the app runs: a timer
 * thread waits out delays and the JobService callbacks run on the main
 * looper, one fresh service instance per execution. Network, charging,
 * battery and storage constraints count as satisfied (the host is online and
 * on power); device idle never happens while the app is in use, so idle jobs
 * only run at their override deadline. Persisted jobs do not survive the process.
 */
public final class LocalJobScheduler extends JobScheduler {
    private static final String TAG = "JobScheduler";
    private static final long EXECUTION_LIMIT_MILLIS = 10 * 60 * 1000L;

    private static LocalJobScheduler sInstance;

    private static final class Job {
        final JobInfo info;
        ScheduledFuture<?> pending;
        ScheduledFuture<?> timeout;
        JobService running;
        JobParameters params;
        int failures;

        Job(JobInfo info) {
            this.info = info;
        }
    }

    private final Context mContext;
    private final Handler mMain = new Handler(Looper.getMainLooper());
    private final HashMap<Integer, Job> mJobs = new HashMap<Integer, Job>();
    private final ScheduledExecutorService mTimer = Executors.newSingleThreadScheduledExecutor(new ThreadFactory() {
        public Thread newThread(Runnable r) {
            Thread t = new Thread(r, "JobScheduler");
            t.setDaemon(true);
            return t;
        }
    });

    private LocalJobScheduler(Context context) {
        mContext = context;
    }

    public static synchronized LocalJobScheduler get(Context context) {
        if (sInstance == null) {
            Context app = context.getApplicationContext();
            sInstance = new LocalJobScheduler(app != null ? app : context);
        }
        return sInstance;
    }

    private Class<?> serviceClass(ComponentName c) {
        if (c == null || !c.getPackageName().equals(mContext.getPackageName())) {
            throw new IllegalArgumentException("Cannot schedule job in another application: " + c);
        }
        try {
            Class<?> cls = mContext.getClassLoader().loadClass(c.getClassName());
            if (!JobService.class.isAssignableFrom(cls)) {
                throw new IllegalArgumentException("Scheduled service " + c + " is not a JobService");
            }
            return cls;
        } catch (ClassNotFoundException e) {
            throw new IllegalArgumentException("No such service " + c);
        }
    }

    @Override
    public int schedule(JobInfo job) {
        serviceClass(job.getService());
        Job j = new Job(job);
        Job old;
        synchronized (mJobs) {
            old = mJobs.put(job.getId(), j);
            if (old != null && old.pending != null) old.pending.cancel(false);
        }
        if (old != null && old.running != null) stopOnMain(old, JobParameters.STOP_REASON_CANCELLED_BY_APP);
        arm(j, initialDelay(job));
        return RESULT_SUCCESS;
    }

    private static long initialDelay(JobInfo job) {
        if (job.isPeriodic()) return job.getIntervalMillis() - job.getFlexMillis();
        if (job.isRequireDeviceIdle()) return job.getMaxExecutionDelayMillis() > 0 ? job.getMaxExecutionDelayMillis() : -1;
        return job.getMinLatencyMillis();
    }

    private void arm(final Job j, long delayMillis) {
        if (delayMillis < 0) {
            Log.i(TAG, "job " + j.info.getId() + " waits for device idle, which does not occur while the app runs");
            return;
        }
        synchronized (mJobs) {
            if (mJobs.get(j.info.getId()) != j) return;
            j.pending = mTimer.schedule(new Runnable() {
                public void run() {
                    mMain.post(new Runnable() {
                        public void run() {
                            start(j);
                        }
                    });
                }
            }, delayMillis, TimeUnit.MILLISECONDS);
        }
    }

    private void start(final Job j) {
        synchronized (mJobs) {
            if (mJobs.get(j.info.getId()) != j || j.running != null) return;
            j.pending = null;
        }
        JobService service;
        try {
            service = (JobService) serviceClass(j.info.getService()).getDeclaredConstructor().newInstance();
        } catch (ReflectiveOperationException | RuntimeException e) {
            Log.e(TAG, "cannot create " + j.info.getService().getClassName() + "; dropping job " + j.info.getId(), e);
            synchronized (mJobs) {
                if (mJobs.get(j.info.getId()) == j) mJobs.remove(j.info.getId());
            }
            return;
        }
        Network network = null;
        if (j.info.getRequiredNetwork() != null) {
            ConnectivityManager cm = (ConnectivityManager) mContext.getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm != null) network = cm.getActiveNetwork();
        }
        boolean deadline = !j.info.isPeriodic() && j.info.isRequireDeviceIdle();
        final JobParameters params = new JobParameters(j.info, deadline, network);
        service.attach(mContext, this);
        service.onCreate();
        j.running = service;
        j.params = params;
        Log.i(TAG, "starting job " + j.info.getId() + " (" + j.info.getService().getClassName() + ")");
        if (!service.onStartJob(params)) {
            finish(j, params, false);
            return;
        }
        j.timeout = mTimer.schedule(new Runnable() {
            public void run() {
                mMain.post(new Runnable() {
                    public void run() {
                        if (params.mFinished || j.running == null) return;
                        params.mStopReason = JobParameters.STOP_REASON_TIMEOUT;
                        finish(j, params, j.running.onStopJob(params));
                    }
                });
            }
        }, EXECUTION_LIMIT_MILLIS, TimeUnit.MILLISECONDS);
    }

    void jobFinished(JobService service, final JobParameters params, final boolean wantsReschedule) {
        final Job j;
        synchronized (mJobs) {
            j = mJobs.get(params.getJobId());
        }
        if (j == null || j.params != params) return;
        mMain.post(new Runnable() {
            public void run() {
                finish(j, params, wantsReschedule);
            }
        });
    }

    /** Ends one execution (main thread) and arms the next one, if any. */
    private void finish(Job j, JobParameters params, boolean reschedule) {
        if (params.mFinished) return;
        params.mFinished = true;
        if (j.timeout != null) j.timeout.cancel(false);
        JobService service = j.running;
        j.running = null;
        j.params = null;
        if (service != null) service.onDestroy();
        synchronized (mJobs) {
            if (mJobs.get(j.info.getId()) != j) return; // canceled or replaced meanwhile
            if (!reschedule && !j.info.isPeriodic()) {
                mJobs.remove(j.info.getId());
                return;
            }
        }
        if (reschedule) {
            j.failures++;
            arm(j, backoff(j));
        } else {
            j.failures = 0;
            arm(j, j.info.getIntervalMillis());
        }
    }

    private static long backoff(Job j) {
        long initial = j.info.getInitialBackoffMillis();
        long delay;
        if (j.info.getBackoffPolicy() == JobInfo.BACKOFF_POLICY_LINEAR) {
            delay = initial * j.failures;
        } else {
            delay = initial << Math.min(j.failures - 1, 20);
        }
        return Math.min(delay, JobInfo.MAX_BACKOFF_DELAY_MILLIS);
    }

    private void stopOnMain(final Job j, final int reason) {
        mMain.post(new Runnable() {
            public void run() {
                JobParameters params = j.params;
                if (params == null || params.mFinished || j.running == null) return;
                params.mStopReason = reason;
                j.running.onStopJob(params);
                finish(j, params, false);
            }
        });
    }

    @Override
    public void cancel(int jobId) {
        Job j;
        synchronized (mJobs) {
            j = mJobs.remove(jobId);
            if (j != null && j.pending != null) j.pending.cancel(false);
        }
        if (j != null && j.running != null) stopOnMain(j, JobParameters.STOP_REASON_CANCELLED_BY_APP);
    }

    @Override
    public void cancelAll() {
        ArrayList<Integer> ids;
        synchronized (mJobs) {
            ids = new ArrayList<Integer>(mJobs.keySet());
        }
        for (int id : ids) cancel(id);
    }

    @Override
    public List<JobInfo> getAllPendingJobs() {
        ArrayList<JobInfo> out = new ArrayList<JobInfo>();
        synchronized (mJobs) {
            for (Job j : mJobs.values()) out.add(j.info);
        }
        return out;
    }

    @Override
    public JobInfo getPendingJob(int jobId) {
        synchronized (mJobs) {
            Job j = mJobs.get(jobId);
            return j != null ? j.info : null;
        }
    }
}
