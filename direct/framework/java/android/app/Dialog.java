package android.app;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.DialogInterface;
import android.content.res.TypedArray;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.ContextThemeWrapper;
import android.view.KeyEvent;
import android.view.LayoutInflater;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.view.WindowManagerGlobal;
import android.view.WindowManagerImpl;
import com.axrb.runtime.DesktopQuestion;
import com.android.internal.policy.PhoneWindow;

/**
 * A dialog window, above its activity's. Where the display shows nothing (a
 * headset app's), the dialog has its lifecycle and listeners but no window of
 * the app's, which keeps the focus: the host asks on the desktop
 * (DesktopQuestion), or takes the text of one with a text field.
 */
public class Dialog implements DialogInterface, Window.Callback, KeyEvent.Callback {
    private static final String TAG = "Dialog";

    private final Context mContext;
    private final PhoneWindow mWindow;
    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private boolean mShowing;
    private DesktopQuestion mQuestion;
    private boolean mCreated;
    private boolean mCancelable = true;
    private boolean mCanceledOnTouchOutside;
    private boolean mTouchOutsideSet;
    private OnCancelListener mOnCancel;
    private OnDismissListener mOnDismiss;
    private OnShowListener mOnShow;
    private OnKeyListener mOnKey;
    private Activity mOwnerActivity;

    public Dialog(Context context) {
        this(context, 0);
    }

    public Dialog(Context context, int themeResId) {
        this(new ContextThemeWrapper(context, themeResId != 0 ? themeResId : themeOf(context, android.R.attr.dialogTheme)), true);
    }

    /** In a context that already has the dialog's theme. */
    Dialog(Context context, boolean themed) {
        mContext = context;
        mWindow = new PhoneWindow(mContext);
        mWindow.setCallback(this);
        for (Context c = context; c instanceof ContextWrapper; c = ((ContextWrapper) c).getBaseContext()) {
            if (!(c instanceof Activity)) continue;
            mOwnerActivity = (Activity) c;
            break;
        }
        mWindow.setWindowManager(new WindowManagerImpl(mContext),
                mOwnerActivity != null ? mOwnerActivity.mToken : null, null);
    }

    /** The style that the context's theme names for a kind of dialog, or 0. */
    static int themeOf(Context context, int attribute) {
        final TypedArray a = context.obtainStyledAttributes(new int[] {attribute});
        final int style = a.getResourceId(0, 0);
        a.recycle();
        return style;
    }

    protected Dialog(Context context, boolean cancelable, OnCancelListener cancelListener) {
        this(context);
        mCancelable = cancelable;
        mOnCancel = cancelListener;
    }

    public final Context getContext() {
        return mContext;
    }

    public final Activity getOwnerActivity() {
        return mOwnerActivity;
    }

    public final void setOwnerActivity(Activity activity) {
        mOwnerActivity = activity;
    }

    public Window getWindow() {
        return mWindow;
    }

    public <T extends View> T findViewById(int id) {
        return mWindow.findViewById(id);
    }

    public void setContentView(int layoutResID) {
        mWindow.setContentView(layoutResID);
    }

    public void setContentView(View view) {
        mWindow.setContentView(view);
    }

    public void setContentView(View view, ViewGroup.LayoutParams params) {
        mWindow.setContentView(view, params);
    }

    public void addContentView(View view, ViewGroup.LayoutParams params) {
        mWindow.addContentView(view, params);
    }

    public void setTitle(CharSequence title) {
        mWindow.setTitle(title);
    }

    public void setTitle(int titleId) {
        setTitle(mContext.getText(titleId));
    }

    public final boolean requestWindowFeature(int featureId) {
        return mWindow.requestFeature(featureId);
    }

    protected void onCreate(android.os.Bundle savedInstanceState) {}

    protected void onStart() {}

    protected void onStop() {}

    void dispatchOnCreate(android.os.Bundle savedInstanceState) {
        if (!mCreated) {
            onCreate(savedInstanceState);
            mCreated = true;
        }
    }

    public void create() {
        dispatchOnCreate(null);
    }

    public void show() {
        if (mShowing) {
            mWindow.getDecorView().setVisibility(View.VISIBLE);
            return;
        }
        dispatchOnCreate(null);
        onStart();
        // One with a text field is typed into in the host's text entry (InputMethodManager).
        if (WindowManagerGlobal.getInstance().showsWindows() || hasEditor(mWindow.getDecorView())) {
            mCanceledOnTouchOutside |= mWindow.isFloating() && !mTouchOutsideSet && mWindow.closesOnTouchOutside();
            mWindow.getDecorView().setVisibility(View.VISIBLE);
            final WindowManager.LayoutParams attributes = mWindow.getAttributes();
            attributes.setTitle(mWindow.getTitle());
            mWindow.getWindowManager().addView(mWindow.getDecorView(), attributes);
            ownerFocusChanged(false);
        } else {
            mQuestion = DesktopQuestion.ask(this, mCancelable);
        }
        mShowing = true;
        Log.i(TAG, "dialog shown: " + mWindow.getTitle());
        if (mOnShow != null) {
            final OnShowListener l = mOnShow;
            mHandler.post(new Runnable() {
                public void run() {
                    l.onShow(Dialog.this);
                }
            });
        }
    }

    public boolean isShowing() {
        return mShowing;
    }

    public void hide() {
        if (mShowing) mWindow.getDecorView().setVisibility(View.GONE);
    }

    private static boolean hasEditor(View view) {
        if (view.onCheckIsTextEditor()) return true;
        if (!(view instanceof ViewGroup)) return false;
        final ViewGroup group = (ViewGroup) view;
        for (int i = 0; i < group.getChildCount(); i++) {
            if (hasEditor(group.getChildAt(i))) return true;
        }
        return false;
    }

    private void ownerFocusChanged(boolean focused) {
        final boolean takesFocus = (mWindow.getAttributes().flags & WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE) == 0;
        if (takesFocus && mOwnerActivity != null && mOwnerActivity.hasWindowFocus()) {
            mOwnerActivity.onWindowFocusChanged(focused);
        }
    }

    public void dismiss() {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            mHandler.post(new Runnable() {
                public void run() {
                    dismiss();
                }
            });
            return;
        }
        if (!mShowing) return;
        mShowing = false;
        if (mQuestion != null) mQuestion.close();
        mQuestion = null;
        final View decor = mWindow.peekDecorView();
        if (decor != null && decor.getParent() != null) {
            mWindow.getWindowManager().removeViewImmediate(decor);
            ownerFocusChanged(true);
        }
        onStop();
        if (mOnDismiss != null) mOnDismiss.onDismiss(this);
    }

    public void cancel() {
        if (mOnCancel != null) mOnCancel.onCancel(this);
        dismiss();
    }

    public void setCancelable(boolean flag) {
        mCancelable = flag;
    }

    public void setCanceledOnTouchOutside(boolean cancel) {
        mCanceledOnTouchOutside = cancel;
        mTouchOutsideSet = true;
        if (cancel) mCancelable = true;
    }

    public void setOnCancelListener(OnCancelListener listener) {
        mOnCancel = listener;
    }

    public void setOnDismissListener(OnDismissListener listener) {
        mOnDismiss = listener;
    }

    public void setOnShowListener(OnShowListener listener) {
        mOnShow = listener;
    }

    public void setOnKeyListener(OnKeyListener onKeyListener) {
        mOnKey = onKeyListener;
    }

    private final android.window.WindowOnBackInvokedDispatcher mBackDispatcher = new android.window.WindowOnBackInvokedDispatcher();

    public android.window.OnBackInvokedDispatcher getOnBackInvokedDispatcher() {
        return mBackDispatcher;
    }

    public void onBackPressed() {
        if (mCancelable) cancel();
    }

    public boolean onKeyDown(int keyCode, KeyEvent event) {
        return false;
    }

    public boolean onKeyLongPress(int keyCode, KeyEvent event) {
        return false;
    }

    public boolean onKeyUp(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK && mCancelable) {
            if (!mBackDispatcher.dispatch()) onBackPressed();
            return true;
        }
        return false;
    }

    public boolean onKeyMultiple(int keyCode, int repeatCount, KeyEvent event) {
        return false;
    }

    public boolean onTouchEvent(MotionEvent event) {
        if (!mCancelable || !mCanceledOnTouchOutside || !mShowing || event.getAction() != MotionEvent.ACTION_UP) return false;
        final View decor = mWindow.getDecorView();
        final int slop = ViewConfiguration.get(mContext).getScaledWindowTouchSlop();
        final float x = event.getX(), y = event.getY();
        if (x >= -slop && y >= -slop && x <= decor.getWidth() + slop && y <= decor.getHeight() + slop) return false;
        cancel();
        return true;
    }

    public boolean dispatchKeyEvent(KeyEvent event) {
        if (mOnKey != null && mOnKey.onKey(this, event.getKeyCode(), event)) return true;
        if (mWindow.superDispatchKeyEvent(event)) return true;
        return event.dispatch(this, mWindow.getDecorView().getKeyDispatcherState(), this);
    }

    public boolean dispatchTouchEvent(MotionEvent ev) {
        if (mWindow.superDispatchTouchEvent(ev)) return true;
        return onTouchEvent(ev);
    }

    public void onWindowFocusChanged(boolean hasFocus) {}

    public void onAttachedToWindow() {}

    public void onDetachedFromWindow() {}

    public void onContentChanged() {}

    public void onWindowAttributesChanged(WindowManager.LayoutParams params) {}

    public LayoutInflater getLayoutInflater() {
        return LayoutInflater.from(mContext);
    }
}
