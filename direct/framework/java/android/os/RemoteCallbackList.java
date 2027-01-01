package android.os;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.function.Consumer;

/** Callbacks of clients. They live in this process and so never die on their own. */
public class RemoteCallbackList<E extends IInterface> {
    private final LinkedHashMap<IBinder, Object[]> mCallbacks = new LinkedHashMap<>();  // {callback, cookie}
    private ArrayList<Object[]> mBroadcast;
    private boolean mKilled;

    public boolean register(E callback) {
        return register(callback, null);
    }

    public boolean register(E callback, Object cookie) {
        synchronized (mCallbacks) {
            if (mKilled) return false;
            mCallbacks.put(callback.asBinder(), new Object[] {callback, cookie});
            return true;
        }
    }

    public boolean unregister(E callback) {
        synchronized (mCallbacks) {
            return mCallbacks.remove(callback.asBinder()) != null;
        }
    }

    public void kill() {
        synchronized (mCallbacks) {
            mCallbacks.clear();
            mKilled = true;
        }
    }

    public void onCallbackDied(E callback) {}

    public void onCallbackDied(E callback, Object cookie) {
        onCallbackDied(callback);
    }

    public int beginBroadcast() {
        synchronized (mCallbacks) {
            if (mBroadcast != null) throw new IllegalStateException("beginBroadcast() called while already in a broadcast");
            mBroadcast = new ArrayList<>(mCallbacks.values());
            return mBroadcast.size();
        }
    }

    @SuppressWarnings("unchecked")
    public E getBroadcastItem(int index) {
        return (E) mBroadcast.get(index)[0];
    }

    public Object getBroadcastCookie(int index) {
        return mBroadcast.get(index)[1];
    }

    public void finishBroadcast() {
        synchronized (mCallbacks) {
            if (mBroadcast == null) throw new IllegalStateException("finishBroadcast() called outside of a broadcast");
            mBroadcast = null;
        }
    }

    public void broadcast(Consumer<E> callback) {
        final int count = beginBroadcast();
        try {
            for (int i = 0; i < count; i++) callback.accept(getBroadcastItem(i));
        } finally {
            finishBroadcast();
        }
    }

    public int getRegisteredCallbackCount() {
        synchronized (mCallbacks) {
            return mCallbacks.size();
        }
    }

    private Object[] registered(int index) {
        synchronized (mCallbacks) {
            for (Map.Entry<IBinder, Object[]> e : mCallbacks.entrySet()) if (index-- == 0) return e.getValue();
        }
        return new Object[2];
    }

    @SuppressWarnings("unchecked")
    public E getRegisteredCallbackItem(int index) {
        return (E) registered(index)[0];
    }

    public Object getRegisteredCallbackCookie(int index) {
        return registered(index)[1];
    }
}
