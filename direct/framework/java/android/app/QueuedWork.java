package android.app;

import android.util.Log;
import java.util.ArrayDeque;

/**
 * The file writes SharedPreferences.apply() leaves for later: one background
 * thread does them in order. Whoever could lose them waits for them, as on
 * Android when an activity is paused or stopped and a service started or
 * stopped, and here also when the process ends in any way Java sees. For the
 * ways it does not see, native code knows how many are left (framework_natives.cpp).
 *
 * AXRB_DIRECT_ASYNC_PREFERENCES=0 turns it off: apply() then writes the file
 * before it returns, as it also does when no thread can be started.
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
    private static volatile boolean sOff = "0".equals(System.getenv("AXRB_DIRECT_ASYNC_PREFERENCES"));

    private QueuedWork() {}

    /** Work is done by who queues it. */
    static boolean isOff() {
        return sOff;
    }

    static void queue(Runnable work) {
        synchronized (sQueue) {
            if (sWriter == null && !sOff) start();
            if (!sOff) {
                sQueue.add(work);
                sQueued++;
                nativeSetCounts(sQueued, sDone);
                sQueue.notifyAll();
                return;
            }
        }
        work.run();
    }

    private static void start() {
        try {
            // For System.exit(). Runtime.halt() and the end of ActivityThread.main() run no hooks.
            Runtime.getRuntime().addShutdownHook(new Thread("queued-work-exit") {
                @Override
                public void run() {
                    synchronized (sQueue) {
                        sOff = true;  // Nothing waits for the thread after this.
                    }
                    waitToFinish();
                }
            });
        } catch (IllegalStateException e) {  // The first write comes from a shutdown hook of the app.
            sOff = true;
            return;
        }
        final Thread writer = new Thread("queued-work") {
            @Override
            public void run() {
                for (;;) runNext();
            }
        };
        writer.setDaemon(true);
        writer.setPriority(Thread.NORM_PRIORITY);  // not that of the thread that happens to be first
        try {
            writer.start();
            sWriter = writer;
        } catch (OutOfMemoryError e) {  // what Java throws when the system gives it no thread
            sOff = true;
            Log.w(TAG, "No thread for writing preferences: apply() writes them itself", e);
        }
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
        } finally {
            synchronized (sQueue) {
                sDone++;
                nativeSetCounts(sQueued, sDone);
                sQueue.notifyAll();
            }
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

    /** What an end of the process that Java does not see has to wait for. */
    private static native void nativeSetCounts(long queued, long done);
}
