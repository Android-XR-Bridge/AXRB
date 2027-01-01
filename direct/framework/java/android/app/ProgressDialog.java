package android.app;

import android.content.Context;
import android.content.DialogInterface;
import android.graphics.drawable.Drawable;
import android.os.Bundle;
import android.view.Gravity;
import android.widget.FrameLayout;
import android.widget.ProgressBar;
import java.text.NumberFormat;

/** A dialog with a progress bar below its message. */
@Deprecated
public class ProgressDialog extends AlertDialog {
    public static final int STYLE_SPINNER = 0;
    public static final int STYLE_HORIZONTAL = 1;

    private int mProgressStyle = STYLE_SPINNER;
    private int mMax = 100;
    private int mProgress;
    private int mSecondaryProgress;
    private boolean mIndeterminate;
    private CharSequence mMessage;
    private String mProgressNumberFormat = "%1d/%2d";
    private NumberFormat mProgressPercentFormat = NumberFormat.getPercentInstance();

    public ProgressDialog(Context context) {
        super(context);
    }

    public ProgressDialog(Context context, int theme) {
        super(context, theme);
    }

    public static ProgressDialog show(Context context, CharSequence title, CharSequence message) {
        return show(context, title, message, false);
    }

    public static ProgressDialog show(Context context, CharSequence title, CharSequence message,
            boolean indeterminate) {
        return show(context, title, message, indeterminate, false, null);
    }

    public static ProgressDialog show(Context context, CharSequence title, CharSequence message,
            boolean indeterminate, boolean cancelable) {
        return show(context, title, message, indeterminate, cancelable, null);
    }

    public static ProgressDialog show(Context context, CharSequence title, CharSequence message,
            boolean indeterminate, boolean cancelable, DialogInterface.OnCancelListener cancelListener) {
        ProgressDialog dialog = new ProgressDialog(context);
        dialog.setTitle(title);
        dialog.setMessage(message);
        dialog.setIndeterminate(indeterminate);
        dialog.setCancelable(cancelable);
        dialog.setOnCancelListener(cancelListener);
        dialog.show();
        return dialog;
    }

    private ProgressBar mBar;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        final Context context = getContext();
        final boolean horizontal = mProgressStyle == STYLE_HORIZONTAL;
        mBar = new ProgressBar(context, null,
                horizontal ? android.R.attr.progressBarStyleHorizontal : android.R.attr.progressBarStyle);
        final FrameLayout box = new FrameLayout(context);
        final int side = Math.round(24 * context.getResources().getDisplayMetrics().density);
        box.setPadding(side, side / 2, side, side);
        box.addView(mBar, new FrameLayout.LayoutParams(
                horizontal ? FrameLayout.LayoutParams.MATCH_PARENT : FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        setView(box);
        updateBar();
        super.onCreate(savedInstanceState);
    }

    private void updateBar() {
        if (mBar == null) return;
        mBar.setIndeterminate(mIndeterminate);
        mBar.setMax(mMax);
        mBar.setProgress(mProgress);
        mBar.setSecondaryProgress(mSecondaryProgress);
    }

    public void setProgress(int value) {
        mProgress = Math.max(0, Math.min(value, mMax));
        updateBar();
    }

    public int getProgress() {
        return mProgress;
    }

    public void setSecondaryProgress(int secondaryProgress) {
        mSecondaryProgress = Math.max(0, Math.min(secondaryProgress, mMax));
        updateBar();
    }

    public int getSecondaryProgress() {
        return mSecondaryProgress;
    }

    public void setMax(int max) {
        mMax = Math.max(0, max);
        if (mProgress > mMax) mProgress = mMax;
        updateBar();
    }

    public int getMax() {
        return mMax;
    }

    public void incrementProgressBy(int diff) {
        setProgress(mProgress + diff);
    }

    public void incrementSecondaryProgressBy(int diff) {
        setSecondaryProgress(mSecondaryProgress + diff);
    }

    public void setProgressDrawable(Drawable d) {}

    public void setIndeterminateDrawable(Drawable d) {}

    public void setIndeterminate(boolean indeterminate) {
        mIndeterminate = indeterminate;
        updateBar();
    }

    public boolean isIndeterminate() {
        return mIndeterminate;
    }

    @Override
    public void setMessage(CharSequence message) {
        mMessage = message;
        super.setMessage(message);
    }

    public void setProgressStyle(int style) {
        mProgressStyle = style;
    }

    public void setProgressNumberFormat(String format) {
        mProgressNumberFormat = format;
    }

    public void setProgressPercentFormat(NumberFormat format) {
        mProgressPercentFormat = format;
    }
}
