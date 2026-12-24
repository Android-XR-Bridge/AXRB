package axrb.test.threads;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.SynchronousQueue;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/** Java threads that call native code, and end. */
public class MainActivity extends Activity {
    static {
        System.loadLibrary("threadstest");
    }

    static native int use(Object object);

    static native void attach(int rounds);

    static native long self();

    static native int join(long thread);

    static native void sleep();

    static native void signalAll(boolean on);

    static native void addPipe();

    static native int pipes();

    static native int count();

    static native String left();

    static native int signals();

    private static final AtomicInteger sWrong = new AtomicInteger(), sCalled = new AtomicInteger();

    static void called() {
        sCalled.incrementAndGet();
    }

    private static void result(String name, Object value) {
        Log.i("ContainerTest", "RESULT " + name + "=" + value);
    }

    private static Thread worker(Runnable after) {
        return new Thread(() -> {
            if (use(new Object()) != 7) sWrong.incrementAndGet();
            if (after != null) after.run();
        });
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try {
                left();
                test();
            } catch (Throwable e) {
                result("error", e);
            }
            result("done", sWrong.get() + " wrong");
            runOnUiThread(this::finish);
        }).start();
    }

    private static void test() throws Exception {
        final int before = count();

        // More, one after the other, than there may be at a time (512). What
        // native code left on each is gone when join returns.
        for (int i = 0; i < 600; i++) {
            Thread t = worker(null);
            t.start();
            t.join();
        }
        result("one_by_one", left() + ", " + (count() - before) + " more threads");

        // An uncaught exception ends the thread as well.
        AtomicInteger caught = new AtomicInteger();
        for (int i = 0; i < 20; i++) {
            Thread t = worker(() -> {
                throw new IllegalStateException("on the dying thread");
            });
            t.setUncaughtExceptionHandler((thread, e) -> {
                if (self() != 0) caught.incrementAndGet();  // native code still runs
            });
            t.start();
            t.join();
        }
        result("exception", left() + ", " + caught + " caught, " + (count() - before) + " more threads");

        // Threads of native code end once, however often they detach.
        attach(20);
        result("attached", left() + ", " + sCalled + " calls, " + (count() - before) + " more threads");

        // Nobody can join a thread that Java made.
        CountDownLatch known = new CountDownLatch(1), joined = new CountDownLatch(1);
        long[] thread = new long[1];
        Thread waiting = worker(() -> {
            thread[0] = self();
            known.countDown();
            try {
                joined.await();
            } catch (InterruptedException e) {
                sWrong.incrementAndGet();
            }
        });
        waiting.start();
        known.await();
        result("join", join(thread[0]) == 22 ? "EINVAL" : "wrong");
        joined.countDown();
        waiting.join();
        left();

        // Threads with a message loop that also serves a native descriptor.
        for (int i = 0; i < 10; i++) {
            HandlerThread loop = new HandlerThread("loop");
            loop.start();
            new Handler(loop.getLooper()).post(MainActivity::addPipe);
            for (int k = 0; k < 200 && pipes() <= i; k++) Thread.sleep(10);
            loop.quitSafely();
            loop.join();
        }
        // The runtime's own thread behind each loop ends a little later.
        for (int i = 0; i < 200 && count() > before; i++) Thread.sleep(10);
        result("looper", pipes() + " pipes, " + (count() - before) + " more threads");

        // Bursts on a pool whose threads end in between, all of them signalled.
        signalAll(true);
        ThreadPoolExecutor pool = new ThreadPoolExecutor(0, 64, 1, TimeUnit.MILLISECONDS, new SynchronousQueue<>());
        for (int i = 0; i < 25; i++) {
            CountDownLatch tasks = new CountDownLatch(8);
            for (int k = 0; k < 8; k++) {
                pool.execute(() -> {
                    use(tasks);
                    tasks.countDown();
                });
            }
            tasks.await();
            Thread.sleep(5);
        }
        pool.shutdown();
        if (!pool.awaitTermination(10, TimeUnit.SECONDS)) sWrong.incrementAndGet();
        int signals = signals();
        signalAll(false);
        // The pool is done before its last threads are.
        for (int i = 0; i < 200 && count() > before; i++) Thread.sleep(10);
        result("pool", (left().matches("(\\d+) keys, \\1 locals, 0 wrong") ? "ok, " : "wrong, ") + (count() - before) + " more threads, " + (signals > 0 ? "signalled" : "no signals"));

        // Still in native code when the process ends.
        for (int i = 0; i < 4; i++) {
            Thread t = worker(MainActivity::sleep);
            t.setDaemon(true);
            t.start();
        }
    }
}
