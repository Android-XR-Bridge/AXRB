package android.app;

import android.util.Log;
import java.util.ArrayDeque;

/**
 * The file writes SharedPreferences.apply() leaves for later: one background
 * thread does them in order. Whoever could lose them waits for them, as on
 * Android when an activity is paused or stopped and a service started or
 * stopped, and here also when the process ends in any way Java sees.
 *
 * Runtime-internal (hidden on Android). There is no thread before the first
 * write. Plain Java without lambdas or java.util.concurrent, whose first use
 * would make an app's first apply() slower than writing the file.
 */
public final class QueuedWork {
    private static final String TAG = "QueuedWork";

    private static final ArrayDeque<Runnable> sQueue = new ArrayDeque<Runnable>();  // also the lock for the rest
    private static long sQueued;  // how many ever
    private static long sDone;
    private static Thread sWriter;
    private static boolean sExiting;

    private QueuedWork() {}

    static void queue(Runnable work) {
        synchronized (sQueue) {
            if (sWriter == null && !sExiting) start();
            if (!sExiting) {
                sQueue.add(work);
                sQueued++;
                sQueue.notifyAll();
                return;
            }
        }
        work.run();  // Nothing waits for the thread any more.
    }

    private static void start() {
        try {
            // For System.exit(). Runtime.halt() and the end of ActivityThread.main() run no hooks.
            Runtime.getRuntime().addShutdownHook(new Thread("queued-work-exit") {
                @Override
                public void run() {
                    synchronized (sQueue) {
                        sExiting = true;
                    }
                    waitToFinish();
                }
            });
        } catch (IllegalStateException e) {  // The first write comes from a shutdown hook of the app.
            sExiting = true;
            return;
        }
        sWriter = new Thread("queued-work") {
            @Override
            public void run() {
                for (;;) runNext();
            }
        };
        sWriter.setDaemon(true);
        sWriter.setPriority(Thread.NORM_PRIORITY);  // not that of the thread that happens to be first
        sWriter.start();
    }

    private static void runNext() {
        final Runnable work;
        synchronized (sQueue) {
            while (sQueue.isEmpty()) {
                try {
                    sQueue.wait();
                } catch (InterruptedException e) {
                    // Not a reason to stop.
                }
            }
            work = sQueue.remove();
        }
        try {
            work.run();
        } catch (Throwable e) {
            Log.e(TAG, "A queued write failed", e);
        }
        synchronized (sQueue) {
            sDone++;
            sQueue.notifyAll();
        }
    }

    /** Returns when all that was queued before is done, also on an interrupted thread. */
    public static void waitToFinish() {
        boolean interrupted = false;
        synchronized (sQueue) {
            final long last = sQueued;
            while (sDone < last && Thread.currentThread() != sWriter) {
                try {
                    sQueue.wait();
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
        }
        if (interrupted) Thread.currentThread().interrupt();
    }
}
