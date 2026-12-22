package android.os;

/** Threads wait while it is closed. */
public class ConditionVariable {
    private boolean mOpen;

    public ConditionVariable() {}

    public ConditionVariable(boolean state) {
        mOpen = state;
    }

    public synchronized void open() {
        mOpen = true;
        notifyAll();
    }

    public synchronized void close() {
        mOpen = false;
    }

    public synchronized void block() {
        while (!mOpen) {
            try {
                wait();
            } catch (InterruptedException e) {
                // It waits on, as documented for a condition without a result.
            }
        }
    }

    public synchronized boolean block(long timeoutMs) {
        if (timeoutMs == 0) {
            block();
            return true;
        }
        final long end = SystemClock.elapsedRealtime() + timeoutMs;
        for (long left = timeoutMs; !mOpen && left > 0; left = end - SystemClock.elapsedRealtime()) {
            try {
                wait(left);
            } catch (InterruptedException e) {
                // As above.
            }
        }
        return mOpen;
    }
}
