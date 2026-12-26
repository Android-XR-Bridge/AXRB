package axrb.test.threads;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import java.util.Random;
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

    /** An environment variable (--env), or null. */
    static native String setting(String name);

    static native int use(Object object);

    static native void work(int microseconds);

    static native void lock(boolean on);

    static native void attach(int rounds);

    static native void exiting();

    static native long self();

    static native int join(long thread);

    static native void sleep();

    static native void signalAll(boolean on);

    static native void collect(boolean on);

    static native int stops();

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

    /** What the threads left, once the last one beyond `before` has gone: sometimes a little after its join. */
    private static String settled(int before) throws InterruptedException {
        for (int i = 0; i < 1000 && count() > before; i++) Thread.sleep(10);
        return left() + ", " + (count() - before) + " more threads";
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try {
                left();
                if (setting("EXIT") != null) {
                    use(this);
                    exiting();
                    System.exit(5);
                }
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
        if (setting("BURSTS") == null) {
            oneAtATime(before);
            pool(before, 25);
        } else {
            pool(before, Integer.parseInt(setting("BURSTS")));
        }

        // Still in native code when the process ends.
        for (int i = 0; i < 4; i++) {
            Thread t = worker(MainActivity::sleep);
            t.setDaemon(true);
            t.start();
        }
    }

    private static void oneAtATime(int before) throws Exception {
        // More, one after the other, than there may be at a time (512).
        for (int i = 0; i < 600; i++) {
            Thread t = worker(null);
            t.start();
            t.join();
        }
        Log.i("ContainerTest", (count() - before) + " of 600 threads still ending");
        result("one_by_one", settled(before));

        // The native code that runs last may need a lock of whoever joins.
        CountDownLatch used = new CountDownLatch(1), end = new CountDownLatch(1);
        Thread locked = worker(() -> {
            used.countDown();
            try {
                end.await();
            } catch (InterruptedException e) {
                sWrong.incrementAndGet();
            }
        });
        locked.start();
        used.await();
        lock(true);
        end.countDown();
        locked.join(5000);
        String joined = locked.isAlive() ? "join waits for a destructor" : "joined";
        lock(false);
        locked.join();
        result("locked", joined + ", " + settled(before));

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
        result("exception", settled(before) + ", " + caught + " caught");

        // Threads of native code end once, however often they detach.
        attach(20);
        result("attached", settled(before) + ", " + sCalled + " calls");

        // Nobody can join a thread that Java made.
        CountDownLatch known = new CountDownLatch(1), tried = new CountDownLatch(1);
        long[] thread = new long[1];
        Thread waiting = worker(() -> {
            thread[0] = self();
            known.countDown();
            try {
                tried.await();
            } catch (InterruptedException e) {
                sWrong.incrementAndGet();
            }
        });
        waiting.start();
        known.await();
        result("join", join(thread[0]) == 22 ? "EINVAL" : "wrong");
        tried.countDown();
        waiting.join();
        settled(before);

        // Threads with a message loop that also serves a native descriptor.
        for (int i = 0; i < 10; i++) {
            HandlerThread loop = new HandlerThread("loop");
            loop.start();
            new Handler(loop.getLooper()).post(MainActivity::addPipe);
            for (int k = 0; k < 200 && pipes() <= i; k++) Thread.sleep(10);
            loop.quitSafely();
            loop.join();
        }
        settled(before);
        result("looper", pipes() + " pipes, " + (count() - before) + " more threads");
    }

    private static void pool(int before, int bursts) throws Exception {
        // Bursts on a pool whose threads end in between, all of them signalled
        // and stopped by a garbage collector.
        signalAll(true);
        collect(true);
        Random random = new Random(1);
        ThreadPoolExecutor pool = new ThreadPoolExecutor(0, 64, 1, TimeUnit.MILLISECONDS, new SynchronousQueue<>());
        for (int i = 0; i < bursts; i++) {
            CountDownLatch tasks = new CountDownLatch(8);
            for (int k = 0; k < 8; k++) {
                final int time = random.nextInt(2000);
                pool.execute(() -> {
                    use(tasks);
                    work(time);
                    tasks.countDown();
                });
            }
            tasks.await();
            Thread.sleep(random.nextInt(8));
        }
        pool.shutdown();
        if (!pool.awaitTermination(10, TimeUnit.SECONDS)) sWrong.incrementAndGet();
        collect(false);
        signalAll(false);
        String end = settled(before);
        result("pool", (end.matches("(\\d+) keys, \\1 locals, 0 wrong, 0 more threads") ? "ok" : end) + ", " + (signals() > 0 ? "signalled" : "no signals") + ", " + (stops() > 0 ? "stopped" : "never stopped"));
        Log.i("ContainerTest", signals() + " signals, " + stops() + " stops");
    }
}
