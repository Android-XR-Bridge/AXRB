package android.os;

public final class CancellationSignal {
    public interface OnCancelListener {
        void onCancel();
    }

    private boolean mCanceled;
    private OnCancelListener mListener;
    private Thread mCanceling;  // The thread that runs the listener.

    public CancellationSignal() {}

    public synchronized boolean isCanceled() {
        return mCanceled;
    }

    public void throwIfCanceled() {
        if (isCanceled()) throw new OperationCanceledException();
    }

    public void cancel() {
        OnCancelListener l;
        synchronized (this) {
            if (mCanceled) return;
            mCanceled = true;
            mCanceling = Thread.currentThread();
            l = mListener;
        }
        try {
            if (l != null) l.onCancel();
        } finally {
            synchronized (this) {
                mCanceling = null;
                notifyAll();
            }
        }
    }

    /** Waits until the old listener has returned: what it cancels may be gone after this. */
    public void setOnCancelListener(OnCancelListener listener) {
        boolean fire;
        synchronized (this) {
            boolean interrupted = false;
            while (mCanceling != null && mCanceling != Thread.currentThread()) {
                try {
                    wait();
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted) Thread.currentThread().interrupt();
            mListener = listener;
            fire = mCanceled && listener != null;
        }
        if (fire) listener.onCancel();
    }
}
