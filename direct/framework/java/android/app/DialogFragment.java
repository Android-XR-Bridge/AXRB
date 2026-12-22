package android.app;

import android.content.DialogInterface;
import android.os.Bundle;
import android.view.LayoutInflater;
import android.view.View;

/** A fragment that owns a Dialog: created with the fragment, shown while started, dismissed on destroy. */
@Deprecated
public class DialogFragment extends Fragment implements DialogInterface.OnCancelListener,
        DialogInterface.OnDismissListener {
    public static final int STYLE_NORMAL = 0;
    public static final int STYLE_NO_TITLE = 1;
    public static final int STYLE_NO_FRAME = 2;
    public static final int STYLE_NO_INPUT = 3;

    private int mStyle = STYLE_NORMAL;
    private int mTheme;
    private boolean mCancelable = true;
    private boolean mShowsDialog = true;
    private Dialog mDialog;
    private boolean mViewDestroyed;
    private boolean mDismissed = true;

    public DialogFragment() {}

    public void setStyle(int style, int theme) {
        mStyle = style;
        if (theme != 0) mTheme = theme;
    }

    public int getTheme() {
        return mTheme;
    }

    public void show(FragmentManager manager, String tag) {
        mDismissed = false;
        manager.beginTransaction().add(this, tag).commit();
    }

    public int show(FragmentTransaction transaction, String tag) {
        mDismissed = false;
        transaction.add(this, tag);
        return transaction.commit();
    }

    public void showNow(FragmentManager manager, String tag) {
        mDismissed = false;
        manager.beginTransaction().add(this, tag).commitNow();
    }

    public void dismiss() {
        dismissInternal();
    }

    public void dismissAllowingStateLoss() {
        dismissInternal();
    }

    private void dismissInternal() {
        if (mDismissed) return;
        mDismissed = true;
        if (mDialog != null) {
            mViewDestroyed = true; // our own onDismiss must not dismiss again
            mDialog.dismiss();
        }
        FragmentManager fm = getFragmentManager();
        if (fm != null && isAdded()) fm.beginTransaction().remove(this).commitAllowingStateLoss();
    }

    public Dialog getDialog() {
        return mDialog;
    }

    public void setCancelable(boolean cancelable) {
        mCancelable = cancelable;
        if (mDialog != null) mDialog.setCancelable(cancelable);
    }

    public boolean isCancelable() {
        return mCancelable;
    }

    public void setShowsDialog(boolean showsDialog) {
        mShowsDialog = showsDialog;
    }

    public boolean getShowsDialog() {
        return mShowsDialog;
    }

    public Dialog onCreateDialog(Bundle savedInstanceState) {
        return new Dialog(getActivity(), getTheme());
    }

    public void onCancel(DialogInterface dialog) {}

    public void onDismiss(DialogInterface dialog) {
        if (!mViewDestroyed) dismissInternal();
    }

    @Override
    public void onActivityCreated(Bundle savedInstanceState) {
        super.onActivityCreated(savedInstanceState);
        if (!mShowsDialog || mDialog != null) return;
        mDismissed = false;
        mViewDestroyed = false;
        mDialog = onCreateDialog(savedInstanceState);
        if (mDialog == null) return;
        if (mStyle == STYLE_NO_TITLE || mStyle == STYLE_NO_FRAME || mStyle == STYLE_NO_INPUT) {
            mDialog.requestWindowFeature(android.view.Window.FEATURE_NO_TITLE);
        }
        // Fragments get no view hierarchy in this runtime; the dialog hosts the fragment's view instead.
        View view = onCreateView(LayoutInflater.from(mDialog.getContext()), null, savedInstanceState);
        if (view != null) mDialog.setContentView(view);
        if (getActivity() != null) mDialog.setOwnerActivity(getActivity());
        mDialog.setCancelable(mCancelable);
        mDialog.setOnCancelListener(this);
        mDialog.setOnDismissListener(this);
    }

    @Override
    public void onStart() {
        super.onStart();
        if (mDialog != null) {
            mViewDestroyed = false;
            mDialog.show();
        }
    }

    @Override
    public void onStop() {
        super.onStop();
        if (mDialog != null) mDialog.hide();
    }

    @Override
    public void onDestroy() {
        super.onDestroy();
        if (mDialog != null) {
            mViewDestroyed = true;
            mDialog.dismiss();
            mDialog = null;
        }
    }
}
