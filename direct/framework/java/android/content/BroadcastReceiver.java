package android.content;

import android.os.Bundle;

/** Receives intents that are sent to more than one component. */
public abstract class BroadcastReceiver {
    private PendingResult mPending;

    public BroadcastReceiver() {}

    public abstract void onReceive(Context context, Intent intent);

    /** Keeps the broadcast going after onReceive() returned, until its finish(). */
    public final PendingResult goAsync() {
        final PendingResult result = mPending;
        mPending = null;
        return result;
    }

    /** @hide The broadcast being received (null: goAsync() took it). */
    public final PendingResult getPendingResult() {
        return mPending;
    }

    /** @hide */
    public final void setPendingResult(PendingResult result) {
        mPending = result;
    }

    private PendingResult ordered() {
        if (mPending == null) throw new IllegalStateException("Call while result is not pending");
        return mPending;
    }

    public final void setResultCode(int code) {
        ordered().setResultCode(code);
    }

    public final int getResultCode() {
        return mPending != null ? mPending.getResultCode() : 0;
    }

    public final void setResultData(String data) {
        ordered().setResultData(data);
    }

    public final String getResultData() {
        return mPending != null ? mPending.getResultData() : null;
    }

    public final void setResultExtras(Bundle extras) {
        ordered().setResultExtras(extras);
    }

    public final Bundle getResultExtras(boolean makeMap) {
        return mPending != null ? mPending.getResultExtras(makeMap) : null;
    }

    public final void setResult(int code, String data, Bundle extras) {
        ordered().setResult(code, data, extras);
    }

    public final boolean getAbortBroadcast() {
        return mPending != null && mPending.getAbortBroadcast();
    }

    public final void abortBroadcast() {
        ordered().abortBroadcast();
    }

    public final void clearAbortBroadcast() {
        if (mPending != null) mPending.clearAbortBroadcast();
    }

    public final boolean isOrderedBroadcast() {
        return mPending != null && mPending.mOrdered;
    }

    public final boolean isInitialStickyBroadcast() {
        return false;
    }

    public final void setOrderedHint(boolean isOrdered) {}

    public final void setDebugUnregister(boolean debug) {}

    public final boolean getDebugUnregister() {
        return false;
    }

    public android.os.IBinder peekService(Context myContext, Intent service) {
        return null;
    }

    /** The state of a broadcast on its way from one receiver to the next. */
    public static class PendingResult {
        private int mCode;
        private String mData;
        private Bundle mExtras;
        private boolean mAbort;
        private boolean mFinished;
        private final boolean mOrdered;
        private final Runnable mNext;

        /** @hide */
        public PendingResult(int code, String data, Bundle extras, boolean ordered, Runnable next) {
            mCode = code;
            mData = data;
            mExtras = extras;
            mOrdered = ordered;
            mNext = next;
        }

        public final void setResultCode(int code) {
            mCode = code;
        }

        public final int getResultCode() {
            return mCode;
        }

        public final void setResultData(String data) {
            mData = data;
        }

        public final String getResultData() {
            return mData;
        }

        public final void setResultExtras(Bundle extras) {
            mExtras = extras;
        }

        public final Bundle getResultExtras(boolean makeMap) {
            if (mExtras == null && makeMap) mExtras = new Bundle();
            return mExtras;
        }

        public final void setResult(int code, String data, Bundle extras) {
            mCode = code;
            mData = data;
            mExtras = extras;
        }

        public final boolean getAbortBroadcast() {
            return mAbort;
        }

        public final void abortBroadcast() {
            mAbort = true;
        }

        public final void clearAbortBroadcast() {
            mAbort = false;
        }

        public final void finish() {
            synchronized (this) {
                if (mFinished) throw new IllegalStateException("Broadcast already finished");
                mFinished = true;
            }
            if (mNext != null) mNext.run();
        }
    }
}
