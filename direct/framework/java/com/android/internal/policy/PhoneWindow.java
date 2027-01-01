package com.android.internal.policy;

import android.content.Context;
import android.content.res.Resources;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * The window of an activity or a dialog: a decor view holding the title above
 * the content frame. The context's theme decides whether there is a title,
 * what the background is and whether the window fills the display or floats.
 */
public class PhoneWindow extends Window {
    /** DarkActionBar: colorPrimary (primary_material_dark). */
    static final int ACTION_BAR_BACKGROUND = 0xFF212121;
    static final int ACTION_BAR_TITLE = 0xFFFFFFFF;

    private DecorView mDecor;
    private ViewGroup mContentParent;
    private TitleBar mTitleBar;
    private TextView mDialogTitle;
    private CharSequence mTitle;
    private Drawable mBackground;
    private boolean mBackgroundSet;
    private boolean mTranslucent;
    private boolean mFloating;
    private boolean mClipToOutline;
    private boolean mCloseOnTouchOutside;
    private SurfaceView mTakenSurface;
    private android.view.InputQueue.Callback mTakenInputQueue;

    public PhoneWindow(Context context) {
        super(context);
    }

    @Override
    public boolean requestFeature(int featureId) {
        super.requestFeature(featureId);
        if (featureId == FEATURE_NO_TITLE && mTitleBar != null) mTitleBar.setVisibility(View.GONE);
        return true;
    }

    private void readTheme() {
        final TypedArray a = getContext().obtainStyledAttributes(android.R.styleable.Window);
        if (a.getBoolean(android.R.styleable.Window_windowNoTitle, false)) {
            requestFeature(FEATURE_NO_TITLE);
        } else if (!hasFeature(FEATURE_NO_TITLE)
                && a.getBoolean(android.R.styleable.Window_windowActionBar, false)) {
            requestFeature(FEATURE_ACTION_BAR);
        }
        if (!mBackgroundSet) mBackground = a.getDrawable(android.R.styleable.Window_windowBackground);
        mTranslucent = a.getBoolean(android.R.styleable.Window_windowIsTranslucent, false);
        mCloseOnTouchOutside = a.getBoolean(android.R.styleable.Window_windowCloseOnTouchOutside, false);
        mFloating = a.getBoolean(android.R.styleable.Window_windowIsFloating, false);
        mClipToOutline = a.getBoolean(android.R.styleable.Window_windowClipToOutline, false);
        if (mFloating) {
            final WindowManager.LayoutParams p = getAttributes();
            if (p.width == ViewGroup.LayoutParams.MATCH_PARENT) p.width = ViewGroup.LayoutParams.WRAP_CONTENT;
            if (p.height == ViewGroup.LayoutParams.MATCH_PARENT) p.height = ViewGroup.LayoutParams.WRAP_CONTENT;
            if (a.getBoolean(android.R.styleable.Window_backgroundDimEnabled, true)) {
                addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
                if (p.dimAmount == 1f) {  // not set by the app
                    p.dimAmount = a.getFloat(android.R.styleable.Window_backgroundDimAmount, 0.6f);
                }
            }
        }
        a.recycle();
    }

    /** Whether the theme makes a touch beside the window close it. */
    public boolean closesOnTouchOutside() {
        return mCloseOnTouchOutside;
    }

    public boolean isFloating() {
        getDecorView();
        return mFloating;
    }

    /** Whether the theme lets the windows below show through this one or beside it. */
    public boolean showsWhatIsBelow() {
        getDecorView();
        return mFloating || mTranslucent;
    }

    private void installDecor() {
        if (mDecor != null) return;
        Context c = getContext();
        readTheme();
        mDecor = new DecorView(c, this);
        mDecor.setId(View.NO_ID);
        FrameLayout content = new FrameLayout(c);
        content.setId(ID_ANDROID_CONTENT);
        final int fill = mFloating ? ViewGroup.LayoutParams.WRAP_CONTENT : ViewGroup.LayoutParams.MATCH_PARENT;
        if (!hasFeature(FEATURE_NO_TITLE)) {
            LinearLayout column = new LinearLayout(c);
            column.setOrientation(LinearLayout.VERTICAL);
            if (mFloating) {
                final float d = density(c);
                mDialogTitle = new TextView(c);
                mDialogTitle.setTextSize(20);
                mDialogTitle.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
                mDialogTitle.setPadding((int) (24 * d), (int) (18 * d), (int) (24 * d), (int) (10 * d));
                mDialogTitle.setSingleLine();
                column.addView(mDialogTitle, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));
                showDialogTitle();
            } else {
                mTitleBar = new TitleBar(c);
                mTitleBar.title = mTitle;
                column.addView(mTitleBar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                        (int) (56 * density(c) + 0.5f)));
            }
            column.addView(content, mFloating ? new LinearLayout.LayoutParams(fill, fill)
                    : new LinearLayout.LayoutParams(fill, 0, 1f));
            mDecor.addView(column, new FrameLayout.LayoutParams(fill, fill));
        } else {
            mDecor.addView(content, new FrameLayout.LayoutParams(fill, fill));
        }
        if (mBackground != null) mDecor.setBackground(mBackground);
        mDecor.setClipToOutline(mClipToOutline);
        mContentParent = content;
    }

    private void showDialogTitle() {
        mDialogTitle.setText(mTitle);
        mDialogTitle.setVisibility(mTitle == null || mTitle.length() == 0 ? View.GONE : View.VISIBLE);
    }

    static float density(Context c) {
        Resources r = c.getResources();
        return r == null ? 1f : r.getDisplayMetrics().density;
    }

    @Override
    public void setContentView(int layoutResID) {
        installDecor();
        mContentParent.removeAllViews();
        android.view.LayoutInflater.from(getContext()).inflate(layoutResID, mContentParent);
        mContentSet = true;
        Callback cb = getCallback();
        if (cb != null) cb.onContentChanged();
    }

    @Override
    public void setContentView(View view) {
        setContentView(view, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
    }

    @Override
    public void setContentView(View view, ViewGroup.LayoutParams params) {
        installDecor();
        mContentParent.removeAllViews();
        mContentParent.addView(view, params);
        mContentSet = true;
        Callback cb = getCallback();
        if (cb != null) cb.onContentChanged();
    }

    @Override
    public void addContentView(View view, ViewGroup.LayoutParams params) {
        installDecor();
        mContentParent.addView(view, params);
        mContentSet = true;
        Callback cb = getCallback();
        if (cb != null) cb.onContentChanged();
    }

    /**
     * The window surface is a full-window SurfaceView beneath the decor's
     * content, so it outlives setContentView like a real window surface.
     */
    @Override
    public void takeSurface(SurfaceHolder.Callback2 callback) {
        installDecor();
        if (mTakenSurface != null) {
            mDecor.removeView(mTakenSurface);
            mTakenSurface = null;
        }
        if (callback == null) return;
        mTakenSurface = new SurfaceView(getContext());
        mTakenSurface.getHolder().addCallback(callback);
        mDecor.addView(mTakenSurface, 0, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
    }

    @Override
    public void takeInputQueue(android.view.InputQueue.Callback callback) {
        mTakenInputQueue = callback;
    }

    @Override
    public View getDecorView() {
        installDecor();
        return mDecor;
    }

    @Override
    public View peekDecorView() {
        return mDecor;
    }

    @Override
    public void setBackgroundColor(int color) {
        setBackgroundDrawable(new ColorDrawable(color));
    }

    @Override
    public void setBackgroundDrawable(Drawable drawable) {
        mBackground = drawable;
        mBackgroundSet = true;
        if (mDecor != null) mDecor.setBackground(drawable);
    }

    @Override
    public void setBackgroundDrawableResource(int resId) {
        setBackgroundDrawable(getContext().getDrawable(resId));
    }

    @Override
    public void setTitle(CharSequence title) {
        mTitle = title;
        if (mTitleBar != null) {
            mTitleBar.title = title;
            mTitleBar.invalidate();
        }
        if (mDialogTitle != null) showDialogTitle();
    }

    public CharSequence getTitle() {
        return mTitle;
    }

    @Override
    public boolean superDispatchTouchEvent(MotionEvent event) {
        return mDecor != null && mDecor.superDispatchTouchEvent(event);
    }

    @Override
    public boolean superDispatchKeyEvent(KeyEvent event) {
        return mDecor != null && mDecor.superDispatchKeyEvent(event);
    }

    @Override
    public boolean superDispatchGenericMotionEvent(MotionEvent event) {
        return mDecor != null && mDecor.superDispatchGenericMotionEvent(event);
    }

    static final class DecorView extends FrameLayout implements com.android.internal.view.RootViewSurfaceTaker {
        private final PhoneWindow mWindow;

        @Override
        public android.view.InputQueue.Callback willYouTakeTheInputQueue() {
            return mWindow.mTakenInputQueue;
        }

        DecorView(Context context, PhoneWindow window) {
            super(context);
            mWindow = window;
        }

        @Override
        public boolean dispatchTouchEvent(MotionEvent ev) {
            Callback cb = mWindow.getCallback();
            return cb != null ? cb.dispatchTouchEvent(ev) : super.dispatchTouchEvent(ev);
        }

        boolean superDispatchTouchEvent(MotionEvent ev) {
            return super.dispatchTouchEvent(ev);
        }

        @Override
        public boolean dispatchKeyEvent(KeyEvent event) {
            Callback cb = mWindow.getCallback();
            return cb != null ? cb.dispatchKeyEvent(event) : super.dispatchKeyEvent(event);
        }

        boolean superDispatchKeyEvent(KeyEvent event) {
            return super.dispatchKeyEvent(event);
        }

        @Override
        public boolean dispatchGenericMotionEvent(MotionEvent event) {
            Callback cb = mWindow.getCallback();
            return cb != null ? cb.dispatchGenericMotionEvent(event) : super.dispatchGenericMotionEvent(event);
        }

        boolean superDispatchGenericMotionEvent(MotionEvent event) {
            return super.dispatchGenericMotionEvent(event);
        }

        /** Code that has taken the surface draws the whole window: the views stay invisible, as on Android. */
        @Override
        protected boolean drawChild(Canvas canvas, View child, long drawingTime) {
            if (mWindow.mTakenSurface != null && child != mWindow.mTakenSurface) return false;
            return super.drawChild(canvas, child, drawingTime);
        }

        @Override
        protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            Callback cb = mWindow.getCallback();
            if (cb != null) cb.onAttachedToWindow();
        }

        @Override
        protected void onDetachedFromWindow() {
            super.onDetachedFromWindow();
            Callback cb = mWindow.getCallback();
            if (cb != null) cb.onDetachedFromWindow();
        }
    }

    /** The action bar: title on colorPrimary (Widget.Material.ActionBar metrics). */
    static final class TitleBar extends View {
        CharSequence title;
        private final Paint background = new Paint();
        private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);

        TitleBar(Context context) {
            super(context);
            background.setColor(ACTION_BAR_BACKGROUND);
            text.setColor(ACTION_BAR_TITLE);
            text.setTextSize(20 * density(context));
            text.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        }

        @Override
        protected void onDraw(Canvas canvas) {
            canvas.drawRect(0, 0, getWidth(), getHeight(), background);
            if (title == null || title.length() == 0) return;
            Paint.FontMetrics fm = text.getFontMetrics();
            float baseline = (getHeight() - (fm.descent - fm.ascent)) / 2f - fm.ascent;
            canvas.drawText(title.toString(), 16 * density(getContext()), baseline, text);
        }
    }
}
