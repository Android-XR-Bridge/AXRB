package android.view;

/**
 * Input for native code: the framework puts a window's events in, native code
 * takes them through AInputQueue (the runtime's libandroid.so). Keys it
 * finishes without handling come back to the window's views
 * (ViewRootImpl.dispatchUnhandledKey).
 */
public final class InputQueue {
    public interface Callback {
        void onInputQueueCreated(InputQueue queue);

        void onInputQueueDestroyed(InputQueue queue);
    }

    /** The AInputQueue*. */
    private long mPtr;

    /** Hidden. */
    public InputQueue() {
        mPtr = nativeInit();
    }

    /** Hidden: the AInputQueue*, for android.app.NativeActivity. */
    public long getNativePtr() {
        return mPtr;
    }

    /** Hidden. */
    public void dispose() {
        if (mPtr != 0) nativeDispose(mPtr);
        mPtr = 0;
    }

    void send(MotionEvent e) {
        if (mPtr == 0) return;
        nativeSendMotion(mPtr, e.getSource(), e.getAction(), e.getX(), e.getY(), e.getRawX(), e.getRawY(),
                e.getAxisValue(MotionEvent.AXIS_VSCROLL), e.getDownTime(), e.getEventTime());
    }

    void send(KeyEvent e) {
        if (mPtr == 0) return;
        nativeSendKey(mPtr, e.getSource(), e.getAction(), e.getKeyCode(), e.getUnicodeChar(), e.getMetaState(),
                e.getRepeatCount(), e.getDownTime(), e.getEventTime());
    }

    private static native long nativeInit();

    private static native void nativeDispose(long queue);

    private static native void nativeSendMotion(long queue, int source, int action, float x, float y, float rawX,
            float rawY, float vscroll, long downTime, long eventTime);

    private static native void nativeSendKey(long queue, int source, int action, int keyCode, int unicode, int meta,
            int repeat, long downTime, long eventTime);
}
