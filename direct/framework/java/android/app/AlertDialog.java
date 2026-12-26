package android.app;

import android.content.Context;
import android.content.DialogInterface;
import android.content.res.TypedArray;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.CompoundButton;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** A dialog with a title, a message or a list or a view of the app's own, and up to three buttons. */
public class AlertDialog extends Dialog {
    private CharSequence mMessage;
    private CharSequence mTitle;
    private View mView;
    private final CharSequence[] mButtonText = new CharSequence[3];
    private final DialogInterface.OnClickListener[] mButtonListener = new DialogInterface.OnClickListener[3];

    // A list: what a click does depends on the kind.
    private CharSequence[] mItems;
    private DialogInterface.OnClickListener mItemListener;
    private boolean[] mCheckedItems;  // multiple choice
    private DialogInterface.OnMultiChoiceClickListener mMultiListener;
    private boolean mSingleChoice;
    private int mCheckedItem = -1;

    // Once created.
    private TextView mTitleView;
    private TextView mMessageView;

    protected AlertDialog(Context context) {
        this(context, 0);
    }

    protected AlertDialog(Context context, int themeResId) {
        super(context, themeResId != 0 ? themeResId : themeOf(context, android.R.attr.alertDialogTheme));
    }

    /** In a context that already has the dialog's theme. */
    private AlertDialog(Context context, boolean themed) {
        super(context, themed);
    }

    protected AlertDialog(Context context, boolean cancelable, OnCancelListener cancelListener) {
        this(context, 0);
        setCancelable(cancelable);
        setOnCancelListener(cancelListener);
    }

    public void setMessage(CharSequence message) {
        mMessage = message;
        if (mMessageView != null) mMessageView.setText(message);
    }

    @Override
    public void setTitle(CharSequence title) {
        mTitle = title;
        super.setTitle(title);
        if (mTitleView != null) mTitleView.setText(title);
    }

    /** The app's own view, below the message. */
    public void setView(View view) {
        mView = view;
    }

    public void setIcon(int resId) {}

    public void setIcon(Drawable icon) {}

    public void setButton(int whichButton, CharSequence text, DialogInterface.OnClickListener listener) {
        int i = -whichButton - 1;
        if (i < 0 || i > 2) throw new IllegalArgumentException("Button does not exist");
        mButtonText[i] = text;
        mButtonListener[i] = listener;
        if (mButtons[i] != null) mButtons[i].setText(text);
    }

    // A click reports to the listener and dismisses the dialog, as on Android.
    // Apps get the widgets to style them or to replace that.
    private final Button[] mButtons = new Button[3];

    public Button getButton(int whichButton) {
        final int i = -whichButton - 1;
        if (i < 0 || i > 2 || mButtonText[i] == null) return null;
        if (mButtons[i] == null) {
            final float d = density();
            Button b = new Button(getContext());
            b.setBackground(new ColorDrawable(0));
            b.setTextColor(themeColor(android.R.attr.colorAccent, 0xFF009688));
            b.setMinimumWidth(Math.round(64 * d));
            b.setText(mButtonText[i]);
            b.setOnClickListener(new View.OnClickListener() {
                public void onClick(View v) {
                    if (mButtonListener[i] != null) mButtonListener[i].onClick(AlertDialog.this, whichButton);
                    dismiss();
                }
            });
            mButtons[i] = b;
        }
        return mButtons[i];
    }

    private float density() {
        return getContext().getResources().getDisplayMetrics().density;
    }

    private int themeColor(int attribute, int fallback) {
        final TypedArray a = getContext().obtainStyledAttributes(new int[] {attribute});
        final int color = a.getColor(0, fallback);
        a.recycle();
        return color;
    }

    private TextView text(CharSequence text, float size, int colorAttribute) {
        final TextView v = new TextView(getContext());
        v.setTextSize(size);
        v.setTextColor(themeColor(colorAttribute, 0xDE000000));
        v.setText(text);
        return v;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        final Context context = getContext();
        final float d = density();
        final int side = Math.round(24 * d);
        final int fill = ViewGroup.LayoutParams.MATCH_PARENT, wrap = ViewGroup.LayoutParams.WRAP_CONTENT;
        final LinearLayout column = new LinearLayout(context);
        column.setOrientation(LinearLayout.VERTICAL);
        column.setMinimumWidth(Math.round(280 * d));
        if (mTitle != null && mTitle.length() > 0) {
            mTitleView = text(mTitle, 20, android.R.attr.textColorPrimary);
            mTitleView.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            mTitleView.setPadding(side, Math.round(18 * d), side, 0);
            column.addView(mTitleView, new LinearLayout.LayoutParams(wrap, wrap));
        }
        if (mMessage != null || mItems != null) {
            // Scrolls when the display is too small for all of it.
            final LinearLayout inner = new LinearLayout(context);
            inner.setOrientation(LinearLayout.VERTICAL);
            if (mMessage != null) {
                mMessageView = text(mMessage, 16, android.R.attr.textColorPrimary);
                mMessageView.setPadding(side, Math.round(20 * d), side, Math.round(12 * d));
                inner.addView(mMessageView, new LinearLayout.LayoutParams(wrap, wrap));
            }
            for (int i = 0; mItems != null && i < mItems.length; i++) {
                inner.addView(item(i, side), new LinearLayout.LayoutParams(fill, Math.round(48 * d)));
            }
            final ScrollView scroll = new ScrollView(context);
            scroll.addView(inner, new FrameLayout.LayoutParams(fill, wrap));
            column.addView(scroll, new LinearLayout.LayoutParams(fill, wrap, 1));
        }
        if (mView != null) {
            if (mView.getParent() instanceof ViewGroup) ((ViewGroup) mView.getParent()).removeView(mView);
            final FrameLayout custom = new FrameLayout(context);
            custom.addView(mView, new FrameLayout.LayoutParams(fill, wrap));
            column.addView(custom, new LinearLayout.LayoutParams(fill, wrap, mItems == null && mMessage == null ? 1 : 0));
        }
        final LinearLayout bar = new LinearLayout(context);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(Math.round(12 * d), Math.round(4 * d), Math.round(12 * d), Math.round(4 * d));
        final Button neutral = getButton(BUTTON_NEUTRAL), negative = getButton(BUTTON_NEGATIVE),
                positive = getButton(BUTTON_POSITIVE);
        final LinearLayout.LayoutParams size = new LinearLayout.LayoutParams(wrap, wrap);
        if (neutral != null) bar.addView(neutral, size);
        bar.addView(new View(context), new LinearLayout.LayoutParams(0, 1, 1));  // the others go to the right
        if (negative != null) bar.addView(negative, new LinearLayout.LayoutParams(size));
        if (positive != null) bar.addView(positive, new LinearLayout.LayoutParams(size));
        if (bar.getChildCount() > 1) column.addView(bar, new LinearLayout.LayoutParams(fill, wrap));
        setContentView(column, new ViewGroup.LayoutParams(fill, wrap));
    }

    private View item(final int index, int side) {
        if (mCheckedItems == null && !mSingleChoice) {
            final TextView row = text(mItems[index], 16, android.R.attr.textColorPrimary);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(side, 0, side, 0);
            row.setOnClickListener(new View.OnClickListener() {
                public void onClick(View v) {
                    if (mItemListener != null) mItemListener.onClick(AlertDialog.this, index);
                    dismiss();
                }
            });
            return row;
        }
        final CheckBox box = new CheckBox(getContext());
        box.setText(mItems[index]);
        box.setChecked(mSingleChoice ? index == mCheckedItem : mCheckedItems[index]);
        box.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            public void onCheckedChanged(CompoundButton button, boolean checked) {
                if (!mSingleChoice) {
                    mCheckedItems[index] = checked;
                    if (mMultiListener != null) mMultiListener.onClick(AlertDialog.this, index, checked);
                    return;
                }
                if (!checked && index != mCheckedItem) return;  // another one was chosen
                mCheckedItem = index;
                final ViewGroup rows = (ViewGroup) button.getParent();
                for (int i = 0; i < rows.getChildCount(); i++) {
                    final View row = rows.getChildAt(i);
                    if (row instanceof CheckBox) ((CheckBox) row).setChecked(row == button);
                }
                if (checked && mItemListener != null) mItemListener.onClick(AlertDialog.this, index);
            }
        });
        return box;
    }

    @Override
    public void show() {
        android.util.Log.i("AlertDialog", "\"" + mTitle + "\": " + mMessage);
        super.show();
    }

    public static class Builder {
        private final Context mContext;
        private CharSequence mTitle;
        private CharSequence mMessage;
        private boolean mCancelable = true;
        private DialogInterface.OnCancelListener mOnCancel;
        private DialogInterface.OnDismissListener mOnDismiss;
        private final CharSequence[] mText = new CharSequence[3];
        private final DialogInterface.OnClickListener[] mListeners = new DialogInterface.OnClickListener[3];
        private DialogInterface.OnKeyListener mOnKey;
        private View mView;
        private int mViewResource;
        private CharSequence[] mItems;
        private DialogInterface.OnClickListener mItemListener;
        private boolean[] mCheckedItems;
        private DialogInterface.OnMultiChoiceClickListener mMultiListener;
        private boolean mSingleChoice;
        private int mCheckedItem = -1;

        public Builder(Context context) {
            this(context, 0);
        }

        public Builder(Context context, int themeResId) {
            mContext = new android.view.ContextThemeWrapper(context,
                    themeResId != 0 ? themeResId : themeOf(context, android.R.attr.alertDialogTheme));
        }

        /** Has the theme of the dialog: views for it are inflated with this one. */
        public Context getContext() {
            return mContext;
        }

        public Builder setTitle(CharSequence title) {
            mTitle = title;
            return this;
        }

        public Builder setTitle(int titleId) {
            return setTitle(mContext.getText(titleId));
        }

        public Builder setMessage(CharSequence message) {
            mMessage = message;
            return this;
        }

        public Builder setMessage(int messageId) {
            return setMessage(mContext.getText(messageId));
        }

        public Builder setPositiveButton(CharSequence text, DialogInterface.OnClickListener listener) {
            mText[0] = text;
            mListeners[0] = listener;
            return this;
        }

        public Builder setPositiveButton(int textId, DialogInterface.OnClickListener listener) {
            return setPositiveButton(mContext.getText(textId), listener);
        }

        public Builder setNegativeButton(CharSequence text, DialogInterface.OnClickListener listener) {
            mText[1] = text;
            mListeners[1] = listener;
            return this;
        }

        public Builder setNegativeButton(int textId, DialogInterface.OnClickListener listener) {
            return setNegativeButton(mContext.getText(textId), listener);
        }

        public Builder setNeutralButton(CharSequence text, DialogInterface.OnClickListener listener) {
            mText[2] = text;
            mListeners[2] = listener;
            return this;
        }

        public Builder setNeutralButton(int textId, DialogInterface.OnClickListener listener) {
            return setNeutralButton(mContext.getText(textId), listener);
        }

        public Builder setItems(CharSequence[] items, DialogInterface.OnClickListener listener) {
            mItems = items;
            mItemListener = listener;
            return this;
        }

        public Builder setItems(int itemsId, DialogInterface.OnClickListener listener) {
            return setItems(mContext.getResources().getTextArray(itemsId), listener);
        }

        public Builder setSingleChoiceItems(CharSequence[] items, int checkedItem,
                DialogInterface.OnClickListener listener) {
            mSingleChoice = true;
            mCheckedItem = checkedItem;
            return setItems(items, listener);
        }

        public Builder setSingleChoiceItems(int itemsId, int checkedItem, DialogInterface.OnClickListener listener) {
            return setSingleChoiceItems(mContext.getResources().getTextArray(itemsId), checkedItem, listener);
        }

        public Builder setMultiChoiceItems(CharSequence[] items, boolean[] checkedItems,
                DialogInterface.OnMultiChoiceClickListener listener) {
            mItems = items;
            mCheckedItems = checkedItems != null ? checkedItems : new boolean[items.length];
            mMultiListener = listener;
            return this;
        }

        public Builder setMultiChoiceItems(int itemsId, boolean[] checkedItems,
                DialogInterface.OnMultiChoiceClickListener listener) {
            return setMultiChoiceItems(mContext.getResources().getTextArray(itemsId), checkedItems, listener);
        }

        public Builder setIcon(int iconId) {
            return this;
        }

        public Builder setIcon(Drawable icon) {
            return this;
        }

        public Builder setOnKeyListener(DialogInterface.OnKeyListener onKeyListener) {
            mOnKey = onKeyListener;
            return this;
        }

        public Builder setCancelable(boolean cancelable) {
            mCancelable = cancelable;
            return this;
        }

        public Builder setOnCancelListener(DialogInterface.OnCancelListener onCancelListener) {
            mOnCancel = onCancelListener;
            return this;
        }

        public Builder setOnDismissListener(DialogInterface.OnDismissListener onDismissListener) {
            mOnDismiss = onDismissListener;
            return this;
        }

        public Builder setView(View view) {
            mView = view;
            return this;
        }

        public Builder setView(int layoutResId) {
            mViewResource = layoutResId;
            return this;
        }

        public AlertDialog create() {
            AlertDialog d = new AlertDialog(mContext, true);
            d.setTitle(mTitle);
            d.setMessage(mMessage);
            for (int i = 0; i < 3; i++) {
                if (mText[i] != null) d.setButton(-(i + 1), mText[i], mListeners[i]);
            }
            d.setCancelable(mCancelable);
            d.setOnCancelListener(mOnCancel);
            d.setOnDismissListener(mOnDismiss);
            if (mOnKey != null) d.setOnKeyListener(mOnKey);
            d.mItems = mItems;
            d.mItemListener = mItemListener;
            d.mCheckedItems = mCheckedItems;
            d.mMultiListener = mMultiListener;
            d.mSingleChoice = mSingleChoice;
            d.mCheckedItem = mCheckedItem;
            if (mView != null) {
                d.setView(mView);
            } else if (mViewResource != 0) {
                d.setView(d.getLayoutInflater().inflate(mViewResource, null));
            }
            return d;
        }

        public AlertDialog show() {
            AlertDialog d = create();
            d.show();
            return d;
        }
    }
}
