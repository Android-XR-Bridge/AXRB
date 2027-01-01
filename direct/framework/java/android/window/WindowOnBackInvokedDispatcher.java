package android.window;

import java.util.ArrayList;

/** The dispatcher of an Activity or Dialog: the back key goes to the latest callback of the highest priority. */
public final class WindowOnBackInvokedDispatcher implements OnBackInvokedDispatcher {
    private final ArrayList<OnBackInvokedCallback> mCallbacks = new ArrayList<>();
    private final ArrayList<Integer> mPriorities = new ArrayList<>();

    @Override
    public synchronized void registerOnBackInvokedCallback(int priority, OnBackInvokedCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback must not be null");
        unregisterOnBackInvokedCallback(callback);
        mCallbacks.add(callback);
        mPriorities.add(priority);
    }

    @Override
    public synchronized void unregisterOnBackInvokedCallback(OnBackInvokedCallback callback) {
        int i = mCallbacks.indexOf(callback);
        if (i < 0) return;
        mCallbacks.remove(i);
        mPriorities.remove(i);
    }

    /** Invokes the top callback; false when there is none (the default back handling applies). */
    public boolean dispatch() {
        OnBackInvokedCallback top = null;
        synchronized (this) {
            int best = Integer.MIN_VALUE;
            for (int i = 0; i < mCallbacks.size(); ++i) {
                if (mPriorities.get(i) < 0 || mPriorities.get(i) < best) continue;
                best = mPriorities.get(i);
                top = mCallbacks.get(i);
            }
        }
        if (top == null) return false;
        top.onBackInvoked();
        return true;
    }
}
