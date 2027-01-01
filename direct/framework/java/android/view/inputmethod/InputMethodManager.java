package android.view.inputmethod;

import android.os.IBinder;
import android.os.ResultReceiver;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewRootImpl;
import android.widget.TextView;
import java.util.Collections;
import java.util.List;

/**
 * The application's view of the input method. Text editors receive key events
 * directly. An app with a window on the desktop has the PC's keyboard at all
 * times, and requests to show a soft one report that none was shown. A headset
 * app has no such window: there the host opens one to type into, which is what
 * the soft keyboard is to the app. No input method is listed as installed.
 */
public final class InputMethodManager {
    public static final int SHOW_IMPLICIT = 0x0001;
    public static final int SHOW_FORCED = 0x0002;
    public static final int HIDE_IMPLICIT_ONLY = 0x0001;
    public static final int HIDE_NOT_ALWAYS = 0x0002;
    public static final int RESULT_UNCHANGED_SHOWN = 0;
    public static final int RESULT_UNCHANGED_HIDDEN = 1;
    public static final int RESULT_SHOWN = 2;
    public static final int RESULT_HIDDEN = 3;

    private static InputMethodManager sInstance;

    private View mServedView;
    private View mCurRootView;

    private InputMethodManager() {}

    public static InputMethodManager getInstance() {
        synchronized (InputMethodManager.class) {
            if (sInstance == null) sInstance = new InputMethodManager();
            return sInstance;
        }
    }

    /** The instance if one was created (hidden on Android). */
    public static InputMethodManager peekInstance() {
        synchronized (InputMethodManager.class) {
            return sInstance;
        }
    }

    // --- window and focus tracking (called by the view system) ---------------------------------------

    public void onWindowFocus(View rootView, View focusedView) {
        mCurRootView = rootView;
        mServedView = focusedView != null && focusedView.onCheckIsTextEditor() ? focusedView : null;
    }

    public void onWindowLostFocus(View rootView) {
        if (mCurRootView == rootView) {
            mCurRootView = null;
            mServedView = null;
        }
    }

    /** A view gained or lost focus. */
    public void focusIn(View view) {
        if (view != null && view.onCheckIsTextEditor() && view.getRootView() == mCurRootView) mServedView = view;
    }

    public void focusOut(View view) {
        if (mServedView == view) mServedView = null;
    }

    /** Keys go straight to the focused view; no input method consumes them first. */
    public boolean dispatchKeyEvent(ViewRootImpl root, KeyEvent event) {
        return false;
    }

    // --- public API ---------------------------------------------------------------------------------------

    public boolean isActive(View view) {
        return view != null && view == mServedView;
    }

    public InputMethodSubtype getCurrentInputMethodSubtype() {
        return new InputMethodSubtype("en_US", "keyboard", "");
    }

    public boolean isActive() {
        return mServedView != null;
    }

    public boolean isAcceptingText() {
        return mServedView != null;
    }

    public boolean isFullscreenMode() {
        return false;
    }

    public void restartInput(View view) {}

    public void updateSelection(View view, int selStart, int selEnd, int candidatesStart, int candidatesEnd) {}

    public void displayCompletions(View view, Object[] completions) {}

    public void viewClicked(View view) {}

    public boolean showSoftInput(View view, int flags) {
        return showSoftInput(view, flags, null);
    }

    public boolean showSoftInput(View view, int flags, ResultReceiver resultReceiver) {
        final boolean was = nativeIsShown();
        final boolean shown = view != null && show(view);
        if (shown) mServedView = view;
        if (resultReceiver != null) {
            resultReceiver.send(!shown ? RESULT_UNCHANGED_HIDDEN : was ? RESULT_UNCHANGED_SHOWN : RESULT_SHOWN, null);
        }
        return shown;
    }

    private static boolean show(View view) {
        if (!(view instanceof TextView)) return nativeShow("", "", false);
        final TextView text = (TextView) view;
        final CharSequence hint = text.getHint();
        final int type = text.getInputType();
        final int variation = type & InputType.TYPE_MASK_VARIATION;
        final boolean secret = (type & InputType.TYPE_MASK_CLASS) == InputType.TYPE_CLASS_NUMBER
                ? variation == InputType.TYPE_NUMBER_VARIATION_PASSWORD
                : variation == InputType.TYPE_TEXT_VARIATION_PASSWORD
                        || variation == InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD;
        return nativeShow(text.getText().toString(), hint == null ? "" : hint.toString(), secret);
    }

    /** The text of an editor changed: the host's window shows it. */
    public void textChanged(View view) {
        if (view == mServedView && nativeIsShown()) show(view);
    }

    private static native boolean nativeShow(String text, String hint, boolean secret);

    private static native boolean nativeHide();

    private static native boolean nativeIsShown();

    public boolean hideSoftInputFromWindow(IBinder windowToken, int flags) {
        return hideSoftInputFromWindow(windowToken, flags, null);
    }

    public boolean hideSoftInputFromWindow(IBinder windowToken, int flags, ResultReceiver resultReceiver) {
        final boolean hidden = nativeHide();
        if (resultReceiver != null) resultReceiver.send(hidden ? RESULT_HIDDEN : RESULT_UNCHANGED_HIDDEN, null);
        return hidden;
    }

    public void toggleSoftInput(int showFlags, int hideFlags) {
        if (!nativeHide() && mServedView != null) show(mServedView);
    }

    public void toggleSoftInputFromWindow(IBinder windowToken, int showFlags, int hideFlags) {
        toggleSoftInput(showFlags, hideFlags);
    }

    public List<Object> getInputMethodList() {
        return Collections.emptyList();
    }

    public List<Object> getEnabledInputMethodList() {
        return Collections.emptyList();
    }

    public void showInputMethodPicker() {}
}
