package android.os;

import java.util.ArrayDeque;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.Executor;
import java.util.concurrent.FutureTask;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.RejectedExecutionHandler;
import java.util.concurrent.SynchronousQueue;
import java.util.concurrent.ThreadFactory;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Runs doInBackground on a worker thread and delivers onPreExecute,
 * onProgressUpdate, onPostExecute and onCancelled on the main looper.
 */
@Deprecated
public abstract class AsyncTask<Params, Progress, Result> {
    private static final ThreadFactory THREAD_FACTORY = new ThreadFactory() {
        private final AtomicInteger mCount = new AtomicInteger(1);

        public Thread newThread(Runnable r) {
            Thread t = new Thread(r, "AsyncTask #" + mCount.getAndIncrement());
            t.setDaemon(true);
            return t;
        }
    };

    // Takes the overflow when all THREAD_POOL_EXECUTOR threads are busy.
    private static ThreadPoolExecutor sBackupExecutor;

    private static final RejectedExecutionHandler OVERFLOW = new RejectedExecutionHandler() {
        public void rejectedExecution(Runnable r, ThreadPoolExecutor e) {
            ThreadPoolExecutor backup;
            synchronized (AsyncTask.class) {
                if (sBackupExecutor == null) {
                    sBackupExecutor = new ThreadPoolExecutor(5, 5, 3, TimeUnit.SECONDS,
                            new LinkedBlockingQueue<Runnable>(), THREAD_FACTORY);
                    sBackupExecutor.allowCoreThreadTimeOut(true);
                }
                backup = sBackupExecutor;
            }
            backup.execute(r);
        }
    };

    public static final Executor THREAD_POOL_EXECUTOR = new ThreadPoolExecutor(1, 20, 3, TimeUnit.SECONDS,
            new SynchronousQueue<Runnable>(), THREAD_FACTORY, OVERFLOW);

    /** Runs tasks one at a time, in submission order, on THREAD_POOL_EXECUTOR. */
    public static final Executor SERIAL_EXECUTOR = new Executor() {
        private final ArrayDeque<Runnable> mTasks = new ArrayDeque<Runnable>();
        private Runnable mActive;

        public synchronized void execute(final Runnable r) {
            mTasks.offer(new Runnable() {
                public void run() {
                    try {
                        r.run();
                    } finally {
                        scheduleNext();
                    }
                }
            });
            if (mActive == null) scheduleNext();
        }

        private synchronized void scheduleNext() {
            mActive = mTasks.poll();
            if (mActive != null) THREAD_POOL_EXECUTOR.execute(mActive);
        }
    };

    public enum Status {
        PENDING,
        RUNNING,
        FINISHED,
    }

    private static Handler sHandler;

    private final FutureTask<Result> mFuture;
    private volatile Status mStatus = Status.PENDING;
    private final AtomicBoolean mCancelled = new AtomicBoolean();
    private final AtomicBoolean mTaskInvoked = new AtomicBoolean();
    private volatile Params[] mParams;

    private static Handler getHandler() {
        synchronized (AsyncTask.class) {
            if (sHandler == null) sHandler = new Handler(Looper.getMainLooper());
            return sHandler;
        }
    }

    public AsyncTask() {
        mFuture = new FutureTask<Result>(new Callable<Result>() {
            public Result call() throws Exception {
                mTaskInvoked.set(true);
                Result result = null;
                try {
                    result = doInBackground(mParams);
                } catch (Throwable t) {
                    mCancelled.set(true);
                    throw t;
                } finally {
                    postResult(result);
                }
                return result;
            }
        }) {
            @Override
            protected void done() {
                // Cancelled before the work started: onCancelled is still delivered.
                if (!mTaskInvoked.get()) postResult(null);
            }
        };
    }

    private void postResult(final Result result) {
        getHandler().post(new Runnable() {
            public void run() {
                finish(result);
            }
        });
    }

    private void finish(Result result) {
        if (isCancelled()) {
            onCancelled(result);
        } else {
            onPostExecute(result);
        }
        mStatus = Status.FINISHED;
    }

    public final Status getStatus() {
        return mStatus;
    }

    @SuppressWarnings("unchecked")
    protected abstract Result doInBackground(Params... params);

    protected void onPreExecute() {}

    protected void onPostExecute(Result result) {}

    @SuppressWarnings("unchecked")
    protected void onProgressUpdate(Progress... values) {}

    protected void onCancelled(Result result) {
        onCancelled();
    }

    protected void onCancelled() {}

    public final boolean isCancelled() {
        return mCancelled.get();
    }

    public final boolean cancel(boolean mayInterruptIfRunning) {
        mCancelled.set(true);
        return mFuture.cancel(mayInterruptIfRunning);
    }

    public final Result get() throws InterruptedException, ExecutionException {
        return mFuture.get();
    }

    public final Result get(long timeout, TimeUnit unit)
            throws InterruptedException, ExecutionException, TimeoutException {
        return mFuture.get(timeout, unit);
    }

    @SafeVarargs
    public final AsyncTask<Params, Progress, Result> execute(Params... params) {
        return executeOnExecutor(SERIAL_EXECUTOR, params);
    }

    @SafeVarargs
    public final AsyncTask<Params, Progress, Result> executeOnExecutor(Executor exec, Params... params) {
        if (mStatus != Status.PENDING) {
            if (mStatus == Status.RUNNING) {
                throw new IllegalStateException("Cannot execute task: the task is already running.");
            }
            throw new IllegalStateException(
                    "Cannot execute task: the task has already been executed (a task can be executed only once)");
        }
        mStatus = Status.RUNNING;
        onPreExecute();
        mParams = params;
        exec.execute(mFuture);
        return this;
    }

    public static void execute(Runnable runnable) {
        SERIAL_EXECUTOR.execute(runnable);
    }

    @SafeVarargs
    protected final void publishProgress(final Progress... values) {
        if (isCancelled()) return;
        getHandler().post(new Runnable() {
            public void run() {
                onProgressUpdate(values);
            }
        });
    }
}
