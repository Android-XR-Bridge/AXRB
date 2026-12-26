package axrb.test.looper;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.MessageQueue;
import android.os.MessageQueue.OnFileDescriptorEventListener;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import android.util.Log;
import java.io.FileDescriptor;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/** Descriptors that a MessageQueue watches: the main thread's and another one's. */
public class MainActivity extends Activity {
    private static final int INPUT = OnFileDescriptorEventListener.EVENT_INPUT;
    private static final int OUTPUT = OnFileDescriptorEventListener.EVENT_OUTPUT;
    private static final int ERROR = OnFileDescriptorEventListener.EVENT_ERROR;

    private interface Test {
        void run(Looper looper) throws Exception;
    }

    /** Reads what there is, notes what it is told and gives the answer it was given. */
    private static class Listener implements OnFileDescriptorEventListener {
        private final Looper looper;
        private final FileDescriptor watched;
        final BlockingQueue<Integer> told = new LinkedBlockingQueue<>();
        volatile int answer;

        Listener(Looper looper, FileDescriptor watched, int answer) {
            this.looper = looper;
            this.watched = watched;
            this.answer = answer;
        }

        @Override
        public int onFileDescriptorEvents(FileDescriptor fd, int events) {
            final int next = answer;
            try {
                if ((events & INPUT) != 0) Os.read(fd, new byte[16], 0, 16);
            } catch (Exception e) {
                Log.e("Test", "read", e);
                events = -1;
            }
            told.add(fd == watched && looper.isCurrentThread() ? events : -2);
            return next;
        }

        void hears(int events) throws InterruptedException {
            final Integer got = told.poll(5, TimeUnit.SECONDS);
            if (got == null) throw new AssertionError("not told of " + events);
            same(got, events);
        }

        void hearsNothing() throws InterruptedException {
            same(String.valueOf(told.poll(150, TimeUnit.MILLISECONDS)), "null");
        }
    }

    private static void same(Object got, Object want) {
        if (!want.equals(got)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    private static void test(String name, Looper looper, Test test) {
        String result = "ok";
        try {
            test.run(looper);
        } catch (Throwable e) {
            Log.e("Test", name, e);
            result = String.valueOf(e).replace('\n', ' ');
        }
        Log.i("Test", "RESULT " + name + "=" + result);
    }

    private static FileDescriptor[] pair() throws ErrnoException {
        final FileDescriptor[] ends = {new FileDescriptor(), new FileDescriptor()};
        Os.socketpair(OsConstants.AF_UNIX, OsConstants.SOCK_STREAM, 0, ends[0], ends[1]);
        return ends;
    }

    private static void write(FileDescriptor fd) throws Exception {
        same(Os.write(fd, new byte[1], 0, 1), 1);
    }

    private static void close(FileDescriptor... all) throws ErrnoException {
        for (FileDescriptor fd : all) Os.close(fd);
    }

    /** Everything posted so far has been done. */
    private static void settle(Looper looper) throws InterruptedException {
        final CountDownLatch done = new CountDownLatch(1);
        new Handler(looper).post(done::countDown);
        same(done.await(5, TimeUnit.SECONDS), true);
    }

    // ------------------------------------------------------------------------------

    private static void input(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final FileDescriptor[] a = pair(), b = Os.pipe();
        final Listener first = new Listener(looper, a[0], INPUT), second = new Listener(looper, b[0], INPUT);
        queue.addOnFileDescriptorEventListener(a[0], INPUT, first);
        queue.addOnFileDescriptorEventListener(b[0], INPUT, second);
        first.hearsNothing();
        for (int i = 0; i < 20; i++) {
            write(a[1]);
            first.hears(INPUT);
            write(b[1]);
            second.hears(INPUT);
        }
        queue.removeOnFileDescriptorEventListener(a[0]);
        queue.removeOnFileDescriptorEventListener(b[0]);
        write(a[1]);
        write(b[1]);
        first.hearsNothing();
        second.hearsNothing();
        close(a);
        close(b);
    }

    private static void output(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final FileDescriptor[] a = Os.pipe();
        final Listener listener = new Listener(looper, a[1], OUTPUT);
        queue.addOnFileDescriptorEventListener(a[1], OUTPUT, listener);
        // It can be written to all the time; messages have their turn too.
        for (int i = 0; i < 20; i++) {
            listener.hears(OUTPUT);
            settle(looper);
        }
        listener.answer = 0;
        settle(looper);
        settle(looper);
        listener.told.clear();
        listener.hearsNothing();
        close(a);
    }

    /** Told without having asked for it. */
    private static void error(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final FileDescriptor[] a = Os.pipe(), b = Os.pipe();
        final Listener reader = new Listener(looper, a[0], 0), writer = new Listener(looper, b[1], 0);
        queue.addOnFileDescriptorEventListener(a[0], INPUT, reader);
        reader.hearsNothing();
        close(a[1]);
        reader.hears(ERROR);
        reader.hearsNothing();
        close(b[0]);
        queue.addOnFileDescriptorEventListener(b[1], ERROR, writer);
        writer.hears(ERROR);
        writer.hearsNothing();
        close(a[0], b[1]);
    }

    private static void otherEvents(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final FileDescriptor[] a = pair();
        final FileDescriptor watched = a[0];
        final BlockingQueue<Integer> told = new LinkedBlockingQueue<>();
        queue.addOnFileDescriptorEventListener(watched, INPUT, (fd, events) -> {
            told.add(events);
            if (events == OUTPUT) return INPUT;
            try {
                Os.read(fd, new byte[1], 0, 1);
            } catch (Exception e) {
                told.add(-1);
            }
            return OUTPUT;
        });
        for (int i = 0; i < 10; i++) {
            write(a[1]);
            same(told.poll(5, TimeUnit.SECONDS), INPUT);
            same(told.poll(5, TimeUnit.SECONDS), OUTPUT);
        }
        same(String.valueOf(told.poll(150, TimeUnit.MILLISECONDS)), "null");
        queue.removeOnFileDescriptorEventListener(watched);
        close(a);
    }

    private static void addedAgain(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final FileDescriptor[] a = pair();
        final Listener first = new Listener(looper, a[0], INPUT), second = new Listener(looper, a[0], OUTPUT), third = new Listener(looper, a[0], INPUT);
        queue.addOnFileDescriptorEventListener(a[0], INPUT, first);
        write(a[1]);
        first.hears(INPUT);
        queue.addOnFileDescriptorEventListener(a[0], OUTPUT, second);
        second.hears(OUTPUT);
        queue.addOnFileDescriptorEventListener(a[0], INPUT, third);
        settle(looper);
        second.told.clear();
        write(a[1]);
        third.hears(INPUT);
        second.hearsNothing();
        first.hearsNothing();
        queue.addOnFileDescriptorEventListener(a[0], 0, first);  // the same as removing it
        write(a[1]);
        first.hearsNothing();
        third.hearsNothing();
        close(a);
    }

    /** What the listener does to its descriptor counts, not what it returns. */
    private static void fromInside(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final FileDescriptor[] a = pair(), b = pair();
        final AtomicInteger calls = new AtomicInteger();
        final Listener next = new Listener(looper, a[0], INPUT);
        queue.addOnFileDescriptorEventListener(a[0], INPUT, (fd, events) -> {
            calls.incrementAndGet();
            queue.addOnFileDescriptorEventListener(fd, INPUT, next);
            return 0;
        });
        queue.addOnFileDescriptorEventListener(b[0], INPUT, (fd, events) -> {
            calls.incrementAndGet();
            queue.removeOnFileDescriptorEventListener(fd);
            return INPUT;
        });
        write(a[1]);
        next.hears(INPUT);
        write(b[1]);
        next.hearsNothing();
        same(calls.get(), 2);
        write(a[1]);
        next.hears(INPUT);
        same(calls.get(), 2);
        queue.removeOnFileDescriptorEventListener(a[0]);
        close(a);
        close(b);
    }

    /** Removed and closed: the other side is told at once, though the queue waits for nothing. */
    private static void closed(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final Listener[] old = new Listener[5];
        for (int i = 0; i < old.length; i++) {
            final FileDescriptor[] a = pair();
            old[i] = new Listener(looper, a[0], INPUT);
            queue.addOnFileDescriptorEventListener(a[0], INPUT, old[i]);
            write(a[1]);
            old[i].hears(INPUT);
            queue.removeOnFileDescriptorEventListener(a[0]);
            close(a[0]);
            final StructPollfd end = new StructPollfd();
            end.fd = a[1];
            end.events = (short) OsConstants.POLLIN;
            same(Os.poll(new StructPollfd[] {end}, 2000), 1);
            close(a[1]);
        }
        for (Listener listener : old) listener.hearsNothing();
    }

    /** Closed without being removed. Its number is the next descriptor's. */
    private static void numberInUseAgain(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        for (int i = 0; i < 5; i++) {
            final ParcelFileDescriptor[] a = ParcelFileDescriptor.createPipe();
            final Listener old = new Listener(looper, a[0].getFileDescriptor(), INPUT);
            queue.addOnFileDescriptorEventListener(a[0].getFileDescriptor(), INPUT, old);
            write(a[1].getFileDescriptor());
            old.hears(INPUT);
            final int number = a[0].getFd();
            a[0].close();
            final ParcelFileDescriptor[] b = ParcelFileDescriptor.createPipe();
            same(b[0].getFd(), number);
            write(b[1].getFileDescriptor());
            old.hearsNothing();
            final Listener listener = new Listener(looper, b[0].getFileDescriptor(), INPUT);
            queue.addOnFileDescriptorEventListener(b[0].getFileDescriptor(), INPUT, listener);
            listener.hears(INPUT);
            write(b[1].getFileDescriptor());
            listener.hears(INPUT);
            queue.removeOnFileDescriptorEventListener(b[0].getFileDescriptor());
            for (ParcelFileDescriptor p : new ParcelFileDescriptor[] {a[1], b[0], b[1]}) p.close();
            old.hearsNothing();
        }
    }

    /** Many threads add and remove while the queue calls. */
    private static void manyThreads(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final BlockingQueue<Throwable> wrong = new LinkedBlockingQueue<>();
        final Thread[] threads = new Thread[4];
        for (int t = 0; t < threads.length; t++) {
            threads[t] = new Thread(() -> {
                try {
                    for (int i = 0; i < 100; i++) {
                        final FileDescriptor[] a = pair();
                        final Listener listener = new Listener(looper, a[0], INPUT);
                        queue.addOnFileDescriptorEventListener(a[0], INPUT, listener);
                        write(a[1]);
                        listener.hears(INPUT);
                        queue.removeOnFileDescriptorEventListener(a[0]);
                        write(a[1]);
                        close(a);
                        same(listener.told.size(), 0);
                    }
                } catch (Throwable e) {
                    wrong.add(e);
                }
            });
            threads[t].start();
        }
        for (Thread thread : threads) thread.join();
        for (Throwable e : wrong) Log.e("Test", "threads", e);
        same(wrong.size(), 0);
    }

    private static void arguments(Looper looper) throws Exception {
        final MessageQueue queue = looper.getQueue();
        final FileDescriptor[] a = pair();
        int refused = 0;
        try {
            queue.addOnFileDescriptorEventListener(null, INPUT, (fd, events) -> 0);
        } catch (IllegalArgumentException e) {
            refused++;
        }
        try {
            queue.addOnFileDescriptorEventListener(a[0], INPUT, null);
        } catch (IllegalArgumentException e) {
            refused++;
        }
        try {
            queue.removeOnFileDescriptorEventListener(null);
        } catch (IllegalArgumentException e) {
            refused++;
        }
        same(refused, 3);
        queue.removeOnFileDescriptorEventListener(a[0]);
        close(a);
    }

    /** Added before the thread loops. A listener that throws ends the loop, and is gone when it goes on. */
    private static void thrown() throws Exception {
        final FileDescriptor[] a = pair(), b = pair();
        final BlockingQueue<Object> seen = new LinkedBlockingQueue<>();
        final BlockingQueue<Looper> made = new LinkedBlockingQueue<>();
        final CountDownLatch added = new CountDownLatch(1);
        final Thread thread = new Thread(() -> {
            Looper.prepare();
            made.add(Looper.myLooper());
            try {
                added.await();
            } catch (InterruptedException e) {
                seen.add(e);
            }
            for (boolean again = true; again;) {
                again = false;
                try {
                    Looper.loop();
                } catch (IllegalStateException e) {
                    seen.add(e.getMessage());
                    again = true;
                }
            }
            seen.add("end");
        });
        thread.start();
        final Looper looper = made.take();
        final Listener other = new Listener(looper, b[0], INPUT);
        looper.getQueue().addOnFileDescriptorEventListener(a[0], INPUT, (fd, events) -> {
            throw new IllegalStateException("from the listener");
        });
        looper.getQueue().addOnFileDescriptorEventListener(b[0], INPUT, other);
        write(a[1]);
        added.countDown();
        same(seen.poll(5, TimeUnit.SECONDS), "from the listener");
        write(b[1]);
        other.hears(INPUT);
        same(seen.size(), 0);
        looper.quit();
        same(seen.poll(5, TimeUnit.SECONDS), "end");
        // Nobody listens any more.
        looper.getQueue().addOnFileDescriptorEventListener(b[0], INPUT, other);
        write(b[1]);
        other.hearsNothing();
        looper.getQueue().removeOnFileDescriptorEventListener(b[0]);
        close(a);
        close(b);
    }

    private static int lowestFreeNumber() throws Exception {
        final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        final int number = Math.max(pipe[0].getFd(), pipe[1].getFd());
        pipe[0].close();
        pipe[1].close();
        return number;
    }

    /** Threads that end with a listener leave nothing open. */
    private static void ended() throws Exception {
        final int before = lowestFreeNumber();
        for (int i = 0; i < 50; i++) {
            final HandlerThread thread = new HandlerThread("ended");
            thread.start();
            final FileDescriptor[] a = pair();
            final Listener listener = new Listener(thread.getLooper(), a[0], INPUT);
            thread.getLooper().getQueue().addOnFileDescriptorEventListener(a[0], INPUT, listener);
            write(a[1]);
            listener.hears(INPUT);
            thread.quit();
            thread.join();
            write(a[1]);
            close(a);
            same(listener.told.size(), 0);
        }
        for (int i = 0; i < 100 && lowestFreeNumber() > before; i++) Thread.sleep(20);
        same(lowestFreeNumber(), before);
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            final HandlerThread thread = new HandlerThread("test");
            thread.start();
            for (Looper looper : new Looper[] {Looper.getMainLooper(), thread.getLooper()}) {
                final String name = looper == Looper.getMainLooper() ? "main_" : "thread_";
                test(name + "input", looper, MainActivity::input);
                test(name + "output", looper, MainActivity::output);
                test(name + "error", looper, MainActivity::error);
                test(name + "other_events", looper, MainActivity::otherEvents);
                test(name + "added_again", looper, MainActivity::addedAgain);
                test(name + "from_inside", looper, MainActivity::fromInside);
                test(name + "closed", looper, MainActivity::closed);
                test(name + "number_in_use_again", looper, MainActivity::numberInUseAgain);
                test(name + "many_threads", looper, MainActivity::manyThreads);
                test(name + "arguments", looper, MainActivity::arguments);
            }
            thread.quit();
            test("thrown", null, looper -> thrown());
            test("ended", null, looper -> ended());
            runOnUiThread(this::finish);
        }).start();
    }
}
